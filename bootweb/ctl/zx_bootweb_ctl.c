/* SPDX-License-Identifier: GPL-2.0 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef OPENWRT_FIRMWARE
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/mount.h>
#include <sys/socket.h>
#endif

#define MTD_PAGE_SIZE		2048U
#define MTD_BLOCK_SIZE		(128U * 1024U)
#define MTD1_SIZE_132		0x300000U
#define MTD1_ENV_OFF_132	0x280000U
#define MTD1_ENV_SIZE		0x20000U
#define MTD6_SIZE_132		0x600000U
#define MTD7_SIZE_G7615		0x2800000U
#define MTD8_SIZE_G7615		0x2800000U
#define MTD8_UNIFIED_SIZE_G7615	0x0c100000U
/* 电信 P1N50 (vid=91): kernel1/kernel2 各 48 MiB */
#define MTD7_SIZE_TELECOM	0x3000000U
#define MTD8_SIZE_TELECOM	0x3000000U

#define ZXBW_STATE_MAGIC	0x5742585aU
#define ZXBW_STATE_VERSION	1U
#define ZXBW_MODE_OWRT		0U
#define ZXBW_MODE_OEM_ONCE	1U
#define ZXBW_MODE_BOOTWEB	2U
#define ZXBW_BOARD_MASK		0x70U
#define ZXBW_BOARD_G7615	0x30U
#define ZXBW_BOARD_HX5_FM1PRO	0x40U
/* kernel read recipe tail (matches bootweb/hw.h) */
#define ZXBW_RECIPE_MAGIC	0x5245434bU
#define ZXBW_KREAD_NONE		0U
#define ZXBW_KREAD_UBI_VOL	1U
#define ZXBW_KREAD_RAW_FIT	2U
#define ZXBW_RECIPE_CRC_LEN	16U

struct board_cfg {
	uint8_t     board_flag;
	uint32_t    mtd1_size;
	uint32_t    mtd1_env_off;
	uint32_t    mtd6_size;
	const char *ih_name;
	const char *o_val;		/* env `o`: bootzpon chain (no `o=` prefix) */
	const char *oem_bootcmd_fallback;
};

/* Linux mtd-abi ioctl definitions (avoid kernel-header version dependency) */
struct mtd_erase_info_user {
	uint32_t start;
	uint32_t length;
};
#define MEMERASE		_IOW('M', 2, struct mtd_erase_info_user)
#define MEMGETBADBLOCK		_IOW('M', 11, int64_t)

struct zxbw_state {
	uint32_t magic;
	uint32_t version;
	uint32_t mode;
	uint8_t  mac[6];
	uint8_t  mac_valid;
	uint8_t  reserved0;
	char     sn[32];
	uint32_t crc32;
	uint32_t recipe_magic;
	uint32_t kern_start;
	uint32_t kern_len;
	uint8_t  kern_read_mode;
	uint8_t  recipe_reserved[3];
	uint32_t recipe_crc32;
};

static uint32_t crc32_ieee(const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = 0xffffffffU;
	for (size_t i = 0; i < len; i++) {
		crc ^= p[i];
		for (int b = 0; b < 8; b++)
			crc = (crc & 1U) ? ((crc >> 1) ^ 0xedb88320U) : (crc >> 1);
	}
	return crc ^ 0xffffffffU;
}

static uint32_t le32_r(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void le32_w(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t be32_r(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

static int file_contains_str(const char *path, const char *needle)
{
	FILE *fp = fopen(path, "rb");
	char buf[1024];
	size_t n;
	int hit = 0;

	if (!fp)
		return 0;
	n = fread(buf, 1, sizeof(buf) - 1, fp);
	fclose(fp);
	buf[n] = '\0';
	for (size_t i = 0; i < n; i++) {
		if (buf[i] == '\0')
			buf[i] = ' ';
	}
	if (strstr(buf, needle) != NULL)
		hit = 1;
	return hit;
}

static int detect_is_hx5_fm1pro(int m7_idx)
{
	if (file_contains_str("/tmp/sysinfo/board_name", "hx5") ||
	    file_contains_str("/proc/device-tree/compatible", "hx5") ||
	    file_contains_str("/proc/device-tree/model", "HX5") ||
	    file_contains_str("/proc/cmdline", "vid=155") ||
	    file_contains_str("/proc/sys/kernel/hostname", "HX5"))
		return 1;

	if (m7_idx >= 0) {
		char dev[32];
		int fd;
		snprintf(dev, sizeof(dev), "/dev/mtd%d", m7_idx);
		fd = open(dev, O_RDONLY);
		if (fd >= 0) {
			uint8_t buf[512];
			int rc = 0;
			ssize_t r = read(fd, buf, sizeof(buf));
			close(fd);
			if (r >= 0x1c0 &&
			    buf[0] == 0x99U && buf[1] == 0x99U &&
			    buf[4] == 0x44U && buf[5] == 0x44U) {
				buf[0x1bf] = '\0';
				if (strstr((const char *)(buf + 0x180), "HX5") != NULL)
					rc = 1;
			}
			if (rc)
				return 1;
		}
	}
	return 0;
}

static int find_mtd_info(const char *label, int *idx_out, uint32_t *size_out)
{
	FILE *fp = fopen("/proc/mtd", "r");
	char line[256];
	int found = -1;
	uint32_t found_sz = 0;
	if (!fp) {
		perror("fopen /proc/mtd");
		return -1;
	}
	while (fgets(line, sizeof(line), fp)) {
		int idx = -1;
		unsigned long sz = 0, esz = 0;
		char name[64] = {0};
		if (sscanf(line, "mtd%d: %lx %lx \"%63[^\"]\"", &idx, &sz, &esz, name) == 4) {
			if (strcmp(name, label) == 0) {
				if (esz != MTD_BLOCK_SIZE) {
					fprintf(stderr,
						"Error: mtd%d (%s) erasesize=0x%lx mismatch!\n",
						idx, name, esz);
					fclose(fp);
					return -1;
				}
				found = idx;
				found_sz = (uint32_t)sz;
				break;
			}
		}
	}
	fclose(fp);
	if (found < 0)
		return -1;
	*idx_out = found;
	if (size_out)
		*size_out = found_sz;
	return 0;
}

static int detect_vid_from_cmdline(uint32_t *vid_out)
{
	FILE *fp = fopen("/proc/cmdline", "r");
	char line[4096];
	size_t n;

	if (!fp)
		return -1;
	n = fread(line, 1, sizeof(line) - 1, fp);
	fclose(fp);
	line[n] = '\0';
	{
		const char *p = line;
		while (*p) {
			if (p[0] == 'v' && p[1] == 'i' && p[2] == 'd' && p[3] == '=' &&
			    p[4] >= '0' && p[4] <= '9') {
				uint32_t v = 0;
				const char *q = p + 4;
				while (*q >= '0' && *q <= '9' && v < 10000U) {
					v = v * 10U + (uint32_t)(*q - '0');
					q++;
				}
				*vid_out = v;
				return 0;
			}
			p++;
		}
	}
	return -1;
}

static int detect_device_mtd(int *mtd1_idx, int *mtd6_idx, int *mtd8_idx,
			     struct board_cfg *cfg)
{
	int m1 = -1, m6 = -1, m7 = -1, m8 = -1;
	uint32_t s1 = 0, s6 = 0, s7 = 0, s8 = 0;
	int is_hx5, is_telecom = 0, is_unicom = 0;
	uint32_t vid = 0;

	if (find_mtd_info("u-boot", &m1, &s1) != 0 || s1 != MTD1_SIZE_132) {
		fprintf(stderr, "Error: valid 'u-boot' partition not found (sz=0x%x)\n", s1);
		return -1;
	}

	/* kernel1/kernel2 的名字和大小在标准/电信/联通版不同:
	 *   标准: kernel1=40MiB(mtd7), kernel2=40MiB(mtd8)
	 *   电信: kernel1=48MiB(mtd9), kernel2=48MiB(mtd10) (vid=91)
	 *   联通: kernel1=48MiB(mtd7), kernel2=48MiB(mtd8) (vid=141, 产品串 G7610) */
	if (find_mtd_info("kernel1", &m7, &s7) != 0) {
		fprintf(stderr, "Error: 'kernel1' partition not found\n");
		return -1;
	}
	if (find_mtd_info("kernel2", &m8, &s8) != 0) {
		fprintf(stderr, "Error: 'kernel2' partition not found\n");
		return -1;
	}
	if (detect_vid_from_cmdline(&vid) == 0 && vid == 91U)
		is_telecom = 1;
	if (!is_telecom && s7 == MTD7_SIZE_TELECOM && s8 == MTD8_SIZE_TELECOM)
		is_unicom = 1;

	if (is_telecom) {
		/* 电信版: framework(mtd6) 仅用于 unmount, 找不到不致命 */
		(void)find_mtd_info("framework", &m6, &s6);
		if (s7 != MTD7_SIZE_TELECOM || s8 != MTD8_SIZE_TELECOM) {
			fprintf(stderr,
				"Error: 电信 ZX279132 分区大小不匹配 (kernel1=0x%x kernel2=0x%x, "
				"期望 0x%x/0x%x)\n", s7, s8,
				MTD7_SIZE_TELECOM, MTD8_SIZE_TELECOM);
			return -1;
		}
	} else if (is_unicom) {
		/* 联通版: middle(mtd6) 6MiB, 仅用于 unmount */
		if (find_mtd_info("middle", &m6, &s6) == 0 && s6 != MTD6_SIZE_132) {
			fprintf(stderr,
				"Error: 联通 ZX279132 分区大小不匹配 (s6=0x%x, 期望 0x%x)\n",
				s6, MTD6_SIZE_132);
			return -1;
		}
	} else {
		if (find_mtd_info("middle", &m6, &s6) != 0) {
			fprintf(stderr, "Error: MTD partition 'middle' not found\n");
			return -1;
		}
		if (s6 != MTD6_SIZE_132 || s7 != MTD7_SIZE_G7615 ||
		    (s8 != MTD8_SIZE_G7615 && s8 != MTD8_UNIFIED_SIZE_G7615)) {
			fprintf(stderr,
				"Error: ZX279132 G7615/HX5-FM1Pro partition size mismatch "
				"(s6=0x%x s7=0x%x s8=0x%x)\n", s6, s7, s8);
			return -1;
		}
	}

	is_hx5 = detect_is_hx5_fm1pro(m7);
	memset(cfg, 0, sizeof(*cfg));
	cfg->board_flag = is_hx5 ? ZXBW_BOARD_HX5_FM1PRO : ZXBW_BOARD_G7615;
	cfg->mtd1_size = MTD1_SIZE_132;
	cfg->mtd1_env_off = MTD1_ENV_OFF_132;
	cfg->mtd6_size = MTD6_SIZE_132;
	cfg->ih_name = "G7615 BootWeb";
	cfg->o_val =
		/* Install stage: bootweb only. Kernel read + bootm kernel are
		 * added later by bootweb itself when OpenWrt is flashed. */
		"nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000";
	{
		static char fallback[192];
		uint32_t bvid = vid ? vid : (is_hx5 ? 155U : 141U);
		snprintf(fallback, sizeof(fallback),
			 "setenv bootargs console=$(console) swiotlb=128 root=/dev/mtdblock12 ro "
			 "rootfstype=jffs2 pcie_pme=nomsi  vid=%u mem=$(memsize) patch=9ef80000;"
			 "bootm 0x88000240#conf@132SG;", (unsigned)bvid);
		cfg->oem_bootcmd_fallback = fallback;
	}

	*mtd1_idx = m1;
	*mtd6_idx = m6;
	*mtd8_idx = m8;
	return 0;
}

static int read_exact(int fd, off_t off, void *buf, size_t len)
{
	uint8_t *p = (uint8_t *)buf;
	size_t got = 0;
	if (lseek(fd, off, SEEK_SET) < 0)
		return -1;
	while (got < len) {
		ssize_t r = read(fd, p + got, len - got);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return -1;
		}
		got += (size_t)r;
	}
	return 0;
}

static int write_exact(int fd, off_t off, const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	size_t put = 0;
	if (lseek(fd, off, SEEK_SET) < 0)
		return -1;
	while (put < len) {
		ssize_t w = write(fd, p + put, len - put);
		if (w <= 0) {
			if (w < 0 && errno == EINTR)
				continue;
			return -1;
		}
		put += (size_t)w;
	}
	return 0;
}

static int is_bad_block(int fd, uint32_t off)
{
	int64_t o = (int64_t)off;
	int r = ioctl(fd, MEMGETBADBLOCK, &o);
	return (r > 0) ? 1 : 0;
}

/* U-Boot reads env with nand_read_skip_bad(): the live env is the FIRST good
 * block of the region, not necessarily cfg->mtd1_env_off. Scan the 4 env
 * blocks and return the absolute mtd offset of the first good one, or -1
 * when every block is bad. Used by every single-block env read/write so the
 * host tool sees exactly the same block U-Boot boots from. */
static int find_env_good_block(int fd, const struct board_cfg *cfg)
{
	uint32_t i;
	for (i = 0U; i < 4U; i++) {
		uint32_t off = cfg->mtd1_env_off + i * MTD_BLOCK_SIZE;
		if (!is_bad_block(fd, off))
			return (int)off;
	}
	return -1;
}

static int erase_block(int fd, uint32_t off)
{
	struct mtd_erase_info_user ei = { off, MTD_BLOCK_SIZE };
	return ioctl(fd, MEMERASE, &ei);
}


/* ---- State persistence in env (mtd6 state block retired) ---------------
 * bootweb's zxbw_load_state/zxbw_save_state now read/write env keys
 * (kstart/klen/kmode, zmode, zflags). The host tool mirrors that so status /
 * mode / install stay consistent. struct zxbw_state is a transient cache.
 * Env helpers are defined below; forward-declare them here. */
struct ctl_kv { char key[64]; char val[1024]; };
static int ctl_env_read(int mtd1_idx, const struct board_cfg *cfg, uint8_t *blk);
static int ctl_env_parse(const uint8_t *blk, struct ctl_kv *kvs, int max);
static int ctl_env_build(uint8_t *blk, const struct ctl_kv *kvs, int n,
			 const struct board_cfg *cfg);
static int ctl_env_set_key(int mtd1_idx, const struct board_cfg *cfg,
			   const char *key, const char *val);

static int ctl_state_parse_hex_u32(const char *s, uint32_t *out)
{
	uint32_t v = 0U;
	int i;
	if (!s || !*s) return -1;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
	if (!*s) return -1;
	for (i = 0; s[i]; i++) {
		int nib;
		if (i >= 8) return -1;
		if (s[i] >= '0' && s[i] <= '9') nib = s[i] - '0';
		else if (s[i] >= 'a' && s[i] <= 'f') nib = s[i] - 'a' + 10;
		else if (s[i] >= 'A' && s[i] <= 'F') nib = s[i] - 'A' + 10;
		else return -1;
		v = (v << 4) | (uint32_t)nib;
	}
	*out = v;
	return 0;
}

static int load_state(int mtd1_idx, const struct board_cfg *cfg, struct zxbw_state *st)
{
	struct ctl_kv kvs[96];
	uint8_t blk[MTD1_ENV_SIZE];
	int n, i;
	uint32_t v;

	memset(st, 0, sizeof(*st));
	st->magic = ZXBW_STATE_MAGIC;
	st->version = ZXBW_STATE_VERSION;
	st->mode = ZXBW_MODE_OWRT;

	if (ctl_env_read(mtd1_idx, cfg, blk) != 0)
		return -1;
	n = ctl_env_parse(blk, kvs, 96);
	if (n < 0)
		return -1;

	for (i = 0; i < n; i++) {
		if (strcmp(kvs[i].key, "kstart") == 0 &&
		    ctl_state_parse_hex_u32(kvs[i].val, &st->kern_start) != 0)
			st->kern_start = 0;
		else if (strcmp(kvs[i].key, "klen") == 0 &&
			 ctl_state_parse_hex_u32(kvs[i].val, &st->kern_len) != 0)
			st->kern_len = 0;
		else if (strcmp(kvs[i].key, "kmode") == 0)
			st->kern_read_mode = (strcmp(kvs[i].val, "ubi") == 0)
				? ZXBW_KREAD_UBI_VOL : ZXBW_KREAD_RAW_FIT;
		else if (strcmp(kvs[i].key, "zmode") == 0) {
			if (strcmp(kvs[i].val, "web") == 0)
				st->mode = ZXBW_MODE_BOOTWEB;
			else if (strcmp(kvs[i].val, "oem") == 0)
				st->mode = ZXBW_MODE_OEM_ONCE;
		} else if (strcmp(kvs[i].key, "zflags") == 0 &&
			   ctl_state_parse_hex_u32(kvs[i].val, &v) == 0)
			st->reserved0 = (uint8_t)v;
	}
	if (st->kern_start && st->kern_len &&
	    st->kern_start % MTD_BLOCK_SIZE == 0U &&
	    st->kern_len % MTD_BLOCK_SIZE == 0U)
		st->recipe_magic = ZXBW_RECIPE_MAGIC;
	else {
		st->kern_start = st->kern_len = 0;
		st->kern_read_mode = ZXBW_KREAD_NONE;
	}
	return 0;
}

static int save_state(int mtd1_idx, const struct board_cfg *cfg, const struct zxbw_state *st_in)
{
	char v[32];
	int rc = 0;

	if (st_in->recipe_magic == ZXBW_RECIPE_MAGIC) {
		snprintf(v, sizeof(v), "0x%08x", st_in->kern_start);
		if (ctl_env_set_key(mtd1_idx, cfg, "kstart", v) != 0) rc = -1;
		snprintf(v, sizeof(v), "0x%08x", st_in->kern_len);
		if (ctl_env_set_key(mtd1_idx, cfg, "klen", v) != 0) rc = -1;
		if (ctl_env_set_key(mtd1_idx, cfg, "kmode",
			st_in->kern_read_mode == ZXBW_KREAD_UBI_VOL ? "ubi" : "rawfit") != 0)
			rc = -1;
	}
	{
		const char *m = "owrt";
		if (st_in->mode == ZXBW_MODE_BOOTWEB) m = "web";
		else if (st_in->mode == ZXBW_MODE_OEM_ONCE) m = "oem";
		if (ctl_env_set_key(mtd1_idx, cfg, "zmode", m) != 0) rc = -1;
	}
	snprintf(v, sizeof(v), "0x%02x", (unsigned)st_in->reserved0);
	if (ctl_env_set_key(mtd1_idx, cfg, "zflags", v) != 0) rc = -1;
	return rc;
}

#ifndef OPENWRT_FIRMWARE
static int parse_mac_str(const char *s, uint8_t mac[6])
{
	unsigned int b[6];
	if (sscanf(s, "%02x:%02x:%02x:%02x:%02x:%02x",
		   &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6)
		return -1;
	for (int i = 0; i < 6; i++)
		mac[i] = (uint8_t)b[i];
	return ((mac[0] & 1U) == 0) ? 0 : -1;
}

static void parse_tagh_buf(const uint8_t *buf, size_t n,
			   uint8_t mac[6], uint8_t *mac_ok, char sn[32])
{
	if (n < 28 || memcmp(buf, "TAGH", 4) != 0)
		return;
	size_t pos = 20;
	int got_200 = 0;
	while (pos + 6 <= n) {
		uint16_t tag = (uint16_t)(buf[pos] | (buf[pos + 1] << 8));
		uint16_t alen = (uint16_t)(buf[pos + 4] | (buf[pos + 5] << 8));
		if (tag == 0xffffU || alen == 0U || pos + 6 + alen > n)
			break;
		if (tag == 0x0100 && alen == 6 && (buf[pos + 6] & 1U) == 0U) {
			memcpy(mac, buf + pos + 6, 6);
			*mac_ok = 1;
		} else if (tag == 0x0200 && alen > 0 && alen < 32) {
			memcpy(sn, buf + pos + 6, alen);
			sn[alen] = '\0';
			got_200 = 1;
		} else if (!got_200 && tag == 0x0300 && alen > 0 && alen < 32) {
			memcpy(sn, buf + pos + 6, alen);
			sn[alen] = '\0';
		}
		size_t step = ((6 + alen + 3) / 4) * 4;
		if (!step)
			break;
		pos += step;
	}
}

static void detect_identity_from_system(uint8_t mac[6], uint8_t *mac_ok, char sn[32])
{
	*mac_ok = 0;
	sn[0] = '\0';

	/* 1. Try /tagparam/paramtag */
	FILE *fp = fopen("/tagparam/paramtag", "rb");
	if (fp) {
		uint8_t buf[2048];
		size_t n = fread(buf, 1, sizeof(buf), fp);
		fclose(fp);
		parse_tagh_buf(buf, n, mac, mac_ok, sn);
	}

	/* 2. Fallback: raw parameter_tags / parameter tags / parameter-tags MTD */
	if (!*mac_ok || !sn[0]) {
		static const char *const ptag_names[3] = {
			"parameter tags", "parameter_tags", "parameter-tags"
		};
		int mp = -1;
		uint32_t sp = 0;
		for (int i = 0; i < 3; i++) {
			if (find_mtd_info(ptag_names[i], &mp, &sp) == 0 && sp >= MTD_BLOCK_SIZE)
				break;
			mp = -1;
		}
		if (mp >= 0) {
			char devp[32];
			int fdp;
			snprintf(devp, sizeof(devp), "/dev/mtd%d", mp);
			fdp = open(devp, O_RDONLY);
			if (fdp >= 0) {
				uint8_t buf[2048];
				for (uint32_t off = 0; off < sp; off += MTD_BLOCK_SIZE) {
					if (is_bad_block(fdp, off))
						continue;
					if (read_exact(fdp, (off_t)off, buf, sizeof(buf)) == 0)
						parse_tagh_buf(buf, sizeof(buf), mac, mac_ok, sn);
					break;
				}
				close(fdp);
			}
		}
	}

	/* 3. Last fallback: netdev MAC */
	if (!*mac_ok) {
		fp = fopen("/sys/class/net/lan1/address", "r");
		if (!fp)
			fp = fopen("/sys/class/net/lan2/address", "r");
		if (!fp)
			fp = fopen("/sys/class/net/eth0/address", "r");
		if (fp) {
			char line[64];
			if (fgets(line, sizeof(line), fp) && parse_mac_str(line, mac) == 0)
				*mac_ok = 1;
			fclose(fp);
		}
	}
}
#endif

/* bootweb uImage now lives in mtd1 blk14..19 (first good block). */
#define BWBLK_START_FWD 14U
#define BWBLK_END_FWD   19U
static int check_bootweb_installed(int mtd1_idx, const struct board_cfg *cfg)
{
	char dev[32];
	uint8_t hdr[64];
	int fd, ok = 0;

	snprintf(dev, sizeof(dev), "/dev/mtd%d", mtd1_idx);
	fd = open(dev, O_RDONLY);
	if (fd < 0)
		return 0;
	for (uint32_t blk = BWBLK_START_FWD; blk <= BWBLK_END_FWD; blk++) {
		uint32_t off = blk * MTD_BLOCK_SIZE;
		if (is_bad_block(fd, off))
			continue;
		if (read_exact(fd, (off_t)off, hdr, sizeof(hdr)) == 0 &&
		    be32_r(hdr) == 0x27051956U && be32_r(hdr + 16) == 0x8f000000U &&
		    strncmp((const char *)(hdr + 32), cfg->ih_name, strlen(cfg->ih_name)) == 0) {
			ok = 1;
			break;
		}
	}
	close(fd);
	return ok;
}

static const char *mode_str(uint32_t m)
{
	if (m == ZXBW_MODE_BOOTWEB)
		return "bootweb";
	if (m == ZXBW_MODE_OEM_ONCE)
		return "oem";
	return "owrt";
}

/* ---- Generic U-Boot env read/write (host side, /dev/mtdN) ---- */
/* (struct ctl_kv definition moved above load_state; see env-state block.) */

/* Parse the env block into kvs[]. Returns count or -1 on CRC/format error. */
static int ctl_env_parse(const uint8_t *blk, struct ctl_kv *kvs, int max)
{
	uint32_t stored = le32_r(blk), calc = crc32_ieee(blk + 4, MTD1_ENV_SIZE - 4);
	const char *p, *end;
	int n = 0;
	if (stored != calc) return -1;
	p = (const char *)(blk + 4);
	end = (const char *)(blk + MTD1_ENV_SIZE);
	while (p < end && *p && (uint8_t)*p != 0xffU && n < max) {
		const char *eq = strchr(p, '=');
		size_t slen = strlen(p), klen;
		if (eq && eq > p && (size_t)(eq - p) < sizeof(kvs[n].key)) {
			klen = (size_t)(eq - p);
			memcpy(kvs[n].key, p, klen); kvs[n].key[klen] = '\0';
			snprintf(kvs[n].val, sizeof(kvs[n].val), "%s", eq + 1);
			n++;
		}
		p += slen + 1;
	}
	return n;
}

/* Rebuild an env block from kvs[]. Returns 0 or -1. */
static int ctl_env_build(uint8_t *blk, const struct ctl_kv *kvs, int n,
			 const struct board_cfg *cfg)
{
	size_t off = 4;
	int i;
	memset(blk, 0xff, MTD1_ENV_SIZE);
	for (i = 0; i < n; i++) {
		off += (size_t)snprintf((char *)(blk + off), MTD1_ENV_SIZE - off,
					"%s=%s", kvs[i].key, kvs[i].val) + 1;
		if (off + 1 >= MTD1_ENV_SIZE) return -1;
	}
	blk[off] = '\0';
	le32_w(blk, crc32_ieee(blk + 4, MTD1_ENV_SIZE - 4));
	(void)cfg;
	return 0;
}

/* Read the live env block (first good of the 4 spares) into blk. */
static int ctl_env_read(int mtd1_idx, const struct board_cfg *cfg, uint8_t *blk)
{
	int fd, rc;
	char path[32];

	/* 按 /proc/mtd 实际命中的 u-boot 索引打开: 原厂内核下是 /dev/mtd1,
	 * OpenWrt 下 u-boot 通常挂在 /dev/mtd0。不要先试固定 /dev/mtd1,
	 * 否则 OpenWrt 会静默读到别的分区。 */
	snprintf(path, sizeof(path), "/dev/mtd%d", mtd1_idx);
	fd = open(path, O_RDONLY);
	if (fd < 0 && mtd1_idx != 1) {
		fd = open("/dev/mtd1", O_RDONLY);
		if (fd >= 0)
			strcpy(path, "/dev/mtd1");
	}
	if (fd < 0) { perror(path); return -1; }
	{
		int env_off = find_env_good_block(fd, cfg);
		if (env_off < 0) {
			fprintf(stderr, "Error: no good U-Boot env block in the 4-block region\n");
			close(fd);
			return -1;
		}
		rc = read_exact(fd, (off_t)env_off, blk, MTD1_ENV_SIZE);
	}
	close(fd);
	return rc;
}

static int ctl_all_ff(const uint8_t *p, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++) if (p[i] != 0xffU) return 0;
	return 1;
}

/* Export/import the whole 512 KiB env region in skipnand order, matching
 * U-Boot nand_read_skip_bad: good blocks are compacted from image block 0,
 * bad blocks take no slot, tail padded 0xff. The active env lands in image
 * block 0 and restores to the first good block on any chip. */
static int ctl_env_image(int mtd1_idx, const struct board_cfg *cfg,
			 const char *sub, const char *path)
{
	static uint8_t img[4U * MTD1_ENV_SIZE];
	char dev[32];
	uint32_t i, o = 0U, in = 0U, valid = 0U, written = 0U, skipped = 0U;
	int fd, rc = 1;

	snprintf(dev, sizeof(dev), "/dev/mtd%d", mtd1_idx);
	if (strcmp(sub, "export-image") == 0) {
		memset(img, 0xff, sizeof(img));
		fd = open(dev, O_RDONLY);
		if (fd < 0) { perror("open mtd1"); return 1; }
		for (i = 0U; i < 4U; i++) {
			uint32_t off = cfg->mtd1_env_off + i * MTD_BLOCK_SIZE;
			if (is_bad_block(fd, off)) continue;
			if (read_exact(fd, (off_t)off, img + (size_t)o * MTD_BLOCK_SIZE,
				       MTD_BLOCK_SIZE) != 0) {
				fprintf(stderr, "Error: read env block at 0x%x failed\n", off);
				goto out;
			}
			o++;
		}
		close(fd);
		{
			FILE *fp = fopen(path, "wb");
			if (!fp) { perror("fopen image for write"); return 1; }
			if (fwrite(img, 1, sizeof(img), fp) != sizeof(img)) {
				fprintf(stderr, "Error: short image write\n"); fclose(fp); return 1;
			}
			fclose(fp);
		}
		printf("[OK] env image exported: %u good blocks, %u bad skipped -> %s\n",
		       o, 4U - o, path);
		return 0;
	}

	if (strcmp(sub, "import-image") == 0) {
		FILE *fp;
		fp = fopen(path, "rb");
		if (!fp) { perror("fopen image for read"); return 1; }
		rc = (int)fread(img, 1, sizeof(img), fp);
		fclose(fp);
		if (rc != (int)sizeof(img)) {
			fprintf(stderr, "Error: image must be exactly %u bytes, got %d\n",
				(unsigned)sizeof(img), rc);
			return 1;
		}
		for (i = 0U; i < 4U; i++) {
			const uint8_t *b = img + (size_t)i * MTD_BLOCK_SIZE;
			if (ctl_all_ff(b, MTD_BLOCK_SIZE)) continue;
			if (le32_r(b) == crc32_ieee(b + 4, MTD_BLOCK_SIZE - 4U)) valid++;
		}
		if (!valid) {
			fprintf(stderr, "Error: no CRC-valid env block in image, refusing\n");
			return 1;
		}
		fd = open(dev, O_WRONLY);
		if (fd < 0) { perror("open mtd1 for write"); return 1; }
		rc = 1;
		for (i = 0U; i < 4U; i++) {
			uint32_t off = cfg->mtd1_env_off + i * MTD_BLOCK_SIZE;
			const uint8_t *blk_in;
			if (is_bad_block(fd, off)) { skipped++; continue; }
			blk_in = img + (size_t)in * MTD_BLOCK_SIZE;
			in++;
			if (erase_block(fd, off) != 0) {
				fprintf(stderr, "Error: erase env block at 0x%x failed\n", off);
				goto out;
			}
			if (ctl_all_ff(blk_in, MTD_BLOCK_SIZE)) continue;
			if (write_exact(fd, (off_t)off, blk_in, MTD_BLOCK_SIZE) != 0) {
				fprintf(stderr, "Error: write env block at 0x%x failed\n", off);
				goto out;
			}
			{
				static uint8_t verify[MTD_BLOCK_SIZE];
				if (read_exact(fd, (off_t)off, verify, MTD_BLOCK_SIZE) != 0 ||
				    memcmp(verify, blk_in, MTD_BLOCK_SIZE) != 0) {
					fprintf(stderr, "Error: verify env block at 0x%x failed\n", off);
					goto out;
				}
			}
			written++;
		}
		close(fd);
		printf("[OK] env image imported: %u good blocks written, %u bad skipped\n",
		       written, skipped);
		return 0;
	}
	return 1;
out:
	close(fd);
	return rc;
}

/* Set one key in the live env block, rebuild CRC, write back to the first
 * good env block. Legacy helper; update-bootweb no longer touches env.
 * (which bootweb may already have extended with the kernel chain). */
static int ctl_env_set_key(int mtd1_idx, const struct board_cfg *cfg,
			   const char *key, const char *val)
{
	static uint8_t blk[MTD1_ENV_SIZE];
	static struct ctl_kv kvs[96];
	char dev[32];
	int fd, n, i, rc = 1;

	if (ctl_env_read(mtd1_idx, cfg, blk) != 0) return -1;
	n = ctl_env_parse(blk, kvs, 96);
	if (n < 0) return -1;
	for (i = 0; i < n; i++)
		if (strcmp(kvs[i].key, key) == 0) break;
	if (i < n) {
		snprintf(kvs[i].val, sizeof(kvs[i].val), "%s", val);
	} else if (n < 96) {
		snprintf(kvs[n].key, sizeof(kvs[n].key), "%s", key);
		snprintf(kvs[n].val, sizeof(kvs[n].val), "%s", val);
		n++;
	} else {
		return -1;
	}
	if (ctl_env_build(blk, kvs, n, cfg) != 0) return -1;

	snprintf(dev, sizeof(dev), "/dev/mtd%d", mtd1_idx);
	fd = open(dev, O_RDWR);
	if (fd < 0) { perror(dev); return -1; }
	{
		int env_off = find_env_good_block(fd, cfg);
		if (env_off < 0) {
			fprintf(stderr, "Error: no good U-Boot env block to write\n");
			close(fd);
			return -1;
		}
		rc = (erase_block(fd, (uint32_t)env_off) == 0 &&
		      write_exact(fd, (off_t)env_off, blk, MTD1_ENV_SIZE) == 0) ? 0 : -1;
	}
	close(fd);
	return rc;
}

static int cmd_env(int argc, char **argv, int mtd1_idx, const struct board_cfg *cfg)
{
	static uint8_t blk[MTD1_ENV_SIZE];
	static struct ctl_kv kvs[96];
	int n, i, rc;
	const char *sub;

	if (argc < 3) {
		fprintf(stderr, "Usage: %s env <get [key]|set <key> <value>|list|export-image <file>|import-image <file>>\n", argv[0]);
		return 1;
	}
	sub = argv[2];
	if (strcmp(sub, "export-image") == 0 || strcmp(sub, "import-image") == 0) {
		if (argc < 4) {
			fprintf(stderr, "Usage: %s env %s <file>\n", argv[0], sub);
			return 1;
		}
		return ctl_env_image(mtd1_idx, cfg, sub, argv[3]);
	}
	if (ctl_env_read(mtd1_idx, cfg, blk) != 0) {
		fprintf(stderr, "Error: failed to read env block\n"); return 1;
	}
	n = ctl_env_parse(blk, kvs, 96);
	if (n < 0) {
		fprintf(stderr, "Error: env CRC mismatch, refusing to use block\n"); return 1;
	}

	if (strcmp(sub, "list") == 0) {
		for (i = 0; i < n; i++) printf("%s=%s\n", kvs[i].key, kvs[i].val);
		return 0;
	}
	if (strcmp(sub, "get") == 0) {
		const char *key = (argc >= 4) ? argv[3] : NULL;
		if (!key) { for (i = 0; i < n; i++) printf("%s=%s\n", kvs[i].key, kvs[i].val); return 0; }
		for (i = 0; i < n; i++)
			if (strcmp(kvs[i].key, key) == 0) { printf("%s\n", kvs[i].val); return 0; }
		return 1; /* absent */
	}
	if (strcmp(sub, "set") == 0) {
		int found = -1, fd;
		char path[32];
		if (argc < 5) {
			fprintf(stderr, "Usage: %s env set <key> <value>\n", argv[0]); return 1;
		}
		for (i = 0; i < n; i++) if (strcmp(kvs[i].key, argv[3]) == 0) { found = i; break; }
		if (found >= 0)
			snprintf(kvs[found].val, sizeof(kvs[found].val), "%s", argv[4]);
		else if (n < 96) {
			snprintf(kvs[n].key, sizeof(kvs[n].key), "%s", argv[3]);
			snprintf(kvs[n].val, sizeof(kvs[n].val), "%s", argv[4]);
			n++;
		} else { fprintf(stderr, "Error: env full\n"); return 1; }

		/* No saveenv/sv hook in the bootzpon scheme: bootcmd is stock and
		 * do_settings() is never reached before `run o`. A manual bootcmd
		 * edit therefore needs no companion variable. */
		if (ctl_env_build(blk, kvs, n, cfg) != 0) {
			fprintf(stderr, "Error: env overflow\n"); return 1;
		}
		snprintf(path, sizeof(path), "/dev/mtd%d", mtd1_idx);
		fd = open(path, O_RDWR);
		if (fd < 0) { perror("open mtd1 for write"); return 1; }
		{
			int env_off = find_env_good_block(fd, cfg);
			if (env_off < 0) {
				fprintf(stderr, "Error: no good U-Boot env block to write\n");
				close(fd);
				return 1;
			}
			rc = erase_block(fd, (uint32_t)env_off);
			if (rc == 0)
				rc = write_exact(fd, (off_t)env_off, blk, MTD1_ENV_SIZE);
			printf("[OK] env set %s (first good block 0x%x, CRC recomputed)\n", argv[3], env_off);
		}
		close(fd);
		if (rc != 0) { fprintf(stderr, "Error: env write failed\n"); return 1; }
		return 0;
	}
	fprintf(stderr, "Unknown env subcommand '%s'\n", sub);
	return 1;
}

/* ---- Stage 2 "bootzpon" string-slot hook ----
 * do_settings() is downstream of bootzpon: original flow is
 *   run_command("bootzpon") -> kernel1 pre-read -> do_settings() -> bootcmd.
 * We hijack the bootzpon command name slot in mtd1 block 3 so the same call
 * executes "run o;bootzpon". On success `run o` boots into BootWeb/OpenWrt
 * and never returns, so do_settings() never runs; on failure the trailing
 * ";bootzpon" falls back to the full stock path.
 *
 * Three byte edits (all outside the RSA-verified prefix):
 *   1. blk3 16-byte name slot: "bootzpon\0"+7*00 -> "run o;bootzpon\0\0"
 *   2. blk4 cmd_tbl.name u64:  slotVA -> slotVA+6
 *   3. blk4 Rela entry u64:    slotVA -> slotVA+6
 * The +6 offset points at the embedded "bootzpon\0" copy inside the new slot
 * (bytes 6..14), so the fall-back command name still resolves without a
 * separate scratch copy. slotVA = file_off + 0x87fdf800 (Stage 2 load map).
 *
 * Located dynamically: scan for the unique 16-byte slot (context: usage
 * string follows), then find exactly two u64 pointers equal to slotVA (or
 * slotVA+6 if already applied). Refuse anything ambiguous.
 */
#define BZP_SLOT_LEN		16U
#define BZP_MIN_OFF		0x60000U	/* blk3: never touch Stage 1 / verified prefix */
/* 实测 5 机型：槽在 blk3(0x6xxxx)、cmd_tbl.name/Rela 两处指针在 blk4(0x8xxxx)。
 * 只扫这 2 个 uboot 数据块，不扫到 env 起点——范围越小越不易误匹配。 */
#define BZP_SCAN_END		0xa0000U	/* blk4 end */
#define BZP_VA_DELTA		0x87fdf800U
static const uint8_t bzp_slot_orig[BZP_SLOT_LEN] = {
	'b','o','o','t','z','p','o','n', 0,0,0,0,0,0,0,0
};
static const uint8_t bzp_slot_new[BZP_SLOT_LEN] = {
	'r','u','n',' ','o',';','b','o','o','t','z','p','o','n', 0,0
};
/* usage string immediately follows the 16-byte slot */
static const uint8_t bzp_after[8] = {
	'B','o','o','t',' ','z','t','e'
};

/* Validate a 16-byte name slot at absolute mtd1 offset. Sets *applied:
 * 0=original, 1=hooked. Returns 0 on strict match, -1 otherwise. */
static int bzp_slot_ok(const uint8_t *buf, uint32_t base, uint32_t len,
		       uint32_t abs_off, int *applied)
{
	const uint8_t *p;
	uint32_t rel;

	if (abs_off < BZP_MIN_OFF || abs_off < base)
		return -1;
	rel = abs_off - base;
	if (rel == 0U || rel + BZP_SLOT_LEN + sizeof(bzp_after) > len)
		return -1;
	if (buf[rel - 1U] != 0U)	/* must start a NUL-terminated string */
		return -1;
	p = buf + rel;
	if (memcmp(p, bzp_slot_orig, sizeof(bzp_slot_orig)) == 0)
		*applied = 0;
	else if (memcmp(p, bzp_slot_new, sizeof(bzp_slot_new)) == 0)
		*applied = 1;
	else
		return -1;
	if (memcmp(p + BZP_SLOT_LEN, bzp_after, sizeof(bzp_after)) != 0)
		return -1;
	return 0;
}

/* A resolved hook: slot offset + the two u64 pointer offsets (cmd_tbl.name
 * and Rela). All offsets are absolute within mtd1. */
struct bzp_site {
	uint32_t slot_off;	/* 16-byte name slot */
	uint32_t ptr_off[2];	/* u64 name pointers */
	int      applied;	/* 0=original, 1=hooked */
};

static uint64_t bzp_rd64(const uint8_t *p)
{
	uint64_t v = 0U;
	int i;
	for (i = 7; i >= 0; i--)
		v = (v << 8) | (uint64_t)p[i];	/* little endian */
	return v;
}

static void bzp_wr64(uint8_t *p, uint64_t v)
{
	int i;
	for (i = 0; i < 8; i++)
		p[i] = (uint8_t)(v >> (i * 8));
}

/* Locate the unique slot and exactly two pointers to it. ptr value is slotVA
 * for original, slotVA+6 for applied. Returns 0 on strict unique match. */
static int bzp_scan(const uint8_t *buf, uint32_t len, struct bzp_site *site)
{
	uint32_t p, hi = (len < BZP_SCAN_END) ? len : BZP_SCAN_END;
	int nslot = 0, nptr = 0;
	int ap = 0;
	uint64_t want;
	uint32_t ptrs[2] = {0U, 0U};

	memset(site, 0, sizeof(*site));
	for (p = BZP_MIN_OFF;
	     p + BZP_SLOT_LEN + sizeof(bzp_after) < hi; p++) {
		if (bzp_slot_ok(buf, 0U, hi, p, &ap) == 0) {
			if (nslot == 0) {
				site->slot_off = p;
				site->applied = ap;
			}
			nslot++;
		}
	}
	if (nslot != 1) {
		if (nslot > 1)
			fprintf(stderr, "Error: bootzpon slot not unique (%d); refusing.\n", nslot);
		return -1;
	}
	want = (uint64_t)site->slot_off + BZP_VA_DELTA + (site->applied ? 6U : 0U);
	/* pointers are 8-byte aligned; search only blk3+blk4 */
	for (p = BZP_MIN_OFF & ~7U; p + 8U <= hi; p += 8U) {
		if (bzp_rd64(buf + p) == want) {
			if (nptr < 2)
				ptrs[nptr] = p;
			nptr++;
		}
	}
	if (nptr != 2) {
		fprintf(stderr, "Error: bootzpon name pointers found %d (want 2); refusing.\n", nptr);
		return -1;
	}
	site->ptr_off[0] = ptrs[0];
	site->ptr_off[1] = ptrs[1];
	return 0;
}

/* Hard gate: every edited offset must lie in the writable Stage 2 tail
 * (blk3/blk4), never Stage 1 or the env region, and pointer writes aligned. */
static int bzp_addr_ok(const struct bzp_site *s, uint32_t env_off)
{
	uint32_t i, blk;
	for (i = 0U; i < 2U; i++) {
		if ((s->ptr_off[i] & 7U) != 0U)
			return 0;
	}
	blk = s->slot_off & ~(MTD_BLOCK_SIZE - 1U);
	if (s->slot_off < BZP_MIN_OFF || blk < BZP_MIN_OFF ||
	    blk + MTD_BLOCK_SIZE > env_off ||
	    s->slot_off + BZP_SLOT_LEN > blk + MTD_BLOCK_SIZE)
		return 0;
	for (i = 0U; i < 2U; i++) {
		blk = s->ptr_off[i] & ~(MTD_BLOCK_SIZE - 1U);
		if (s->ptr_off[i] < BZP_MIN_OFF || blk < BZP_MIN_OFF ||
		    blk + MTD_BLOCK_SIZE > env_off ||
		    s->ptr_off[i] + 8U > blk + MTD_BLOCK_SIZE)
			return 0;
	}
	return 1;
}

/* Rewrite up to two blocks. For each block: read whole block, apply the
 * edits belonging to it, erase/write/read-back, verify only the intended
 * bytes changed. On any failure roll back every block already written. */
struct bzp_patch { uint32_t off; uint32_t len; uint8_t val[16]; };

static int bzp_write_block(int fd, uint32_t blk, struct bzp_patch *pa, int n,
			   uint8_t *orig, uint8_t *patched)
{
	uint32_t rel[4], i;
	int j, ok = 0;

	if (is_bad_block(fd, blk)) {
		fprintf(stderr, "Error: Stage 2 block @0x%x is bad; refusing hook.\n", blk);
		return -1;
	}
	if (read_exact(fd, (off_t)blk, orig, MTD_BLOCK_SIZE) != 0) {
		fprintf(stderr, "Error: read Stage 2 block @0x%x failed.\n", blk);
		return -1;
	}
	memcpy(patched, orig, MTD_BLOCK_SIZE);
	for (j = 0; j < n; j++) {
		rel[j] = pa[j].off - blk;
		/* require the pre-state to match the original bytes exactly */
		if (memcmp(orig + rel[j], pa[j].val, pa[j].len) != 0) {
			/* for apply, val is the NEW value; check inverse below */
		}
		memcpy(patched + rel[j], pa[j].val, pa[j].len);
	}
	if (erase_block(fd, blk) == 0 &&
	    write_exact(fd, (off_t)blk, patched, MTD_BLOCK_SIZE) == 0 &&
	    read_exact(fd, (off_t)blk, patched, MTD_BLOCK_SIZE) == 0) {
		/* verify: wrap edited bytes back to original, rest must match */
		for (j = 0; j < n; j++)
			memcpy(patched + rel[j], orig + rel[j], pa[j].len);
		ok = (memcmp(orig, patched, MTD_BLOCK_SIZE) == 0);
	}
	if (!ok) {
		fprintf(stderr, "Error: bootzpon hook verify failed @blk0x%x; rolling back.\n", blk);
		if (erase_block(fd, blk) == 0 &&
		    write_exact(fd, (off_t)blk, orig, MTD_BLOCK_SIZE) == 0)
			fprintf(stderr, "Rollback OK: block 0x%x restored.\n", blk);
		else
			fprintf(stderr, "WARNING: rollback write FAILED - manual recovery may be needed!\n");
		return -1;
	}
	(void)i;
	return 0;
}

/* Compute the code-area CRC with all three hook edit windows normalized to
 * their original values, so pre/post comparison ignores the patch. */
#ifndef OPENWRT_FIRMWARE
static uint32_t code_crc_bzp(uint8_t *buf, uint32_t len, const struct bzp_site *s)
{
	uint8_t save_slot[BZP_SLOT_LEN], save_p[2][8];
	uint64_t slotva;
	uint32_t crc, i;

	if (!s || s->slot_off + BZP_SLOT_LEN > len)
		return crc32_ieee(buf, len);
	slotva = (uint64_t)s->slot_off + BZP_VA_DELTA;
	memcpy(save_slot, buf + s->slot_off, BZP_SLOT_LEN);
	memcpy(buf + s->slot_off, bzp_slot_orig, BZP_SLOT_LEN);
	for (i = 0U; i < 2U; i++) {
		if (s->ptr_off[i] + 8U > len)
			continue;
		memcpy(save_p[i], buf + s->ptr_off[i], 8);
		bzp_wr64(buf + s->ptr_off[i], slotva);
	}
	crc = crc32_ieee(buf, len);
	memcpy(buf + s->slot_off, save_slot, BZP_SLOT_LEN);
	for (i = 0U; i < 2U; i++)
		if (s->ptr_off[i] + 8U <= len)
			memcpy(buf + s->ptr_off[i], save_p[i], 8);
	return crc;
}
#endif /* !OPENWRT_FIRMWARE */

/* Returns 0=ok, -1=error, -2=not applicable (slot not found on this build). */
static int cmd_bootzpon_hook(int mtd1_idx, const struct board_cfg *cfg, const char *action)
{
	char dev[32];
	uint8_t *img = NULL, *orig = NULL, *patched = NULL;
	uint32_t len = (cfg->mtd1_env_off < BZP_SCAN_END) ? cfg->mtd1_env_off : BZP_SCAN_END;
	int fd = -1, rc = -1;
	int apply = (strcmp(action, "apply") == 0);
	int revert = (strcmp(action, "revert") == 0);
	struct bzp_site site;
	uint64_t ptrval;
	uint8_t slot_val[BZP_SLOT_LEN];
	struct bzp_patch pa[3];
	int npa, i;
	uint32_t blks[2], nblk = 0U;

	if (strcmp(action, "check") != 0 && !apply && !revert) {
		fprintf(stderr, "Usage: zx_bootweb_ctl bootzpon-hook {check|apply|revert}\n");
		return -1;
	}
	img = malloc(len);
	orig = malloc(MTD_BLOCK_SIZE);
	patched = malloc(MTD_BLOCK_SIZE);
	if (!img || !orig || !patched)
		goto out;

	snprintf(dev, sizeof(dev), "/dev/mtd%d", mtd1_idx);
	fd = open(dev, O_RDWR);
	if (fd < 0) {
		perror(dev);
		goto out;
	}
	if (read_exact(fd, 0, img, len) != 0) {
		fprintf(stderr, "Error: read %s failed.\n", dev);
		goto out;
	}
	if (bzp_scan(img, len, &site) != 0) {
		printf("bootzpon_hook: not-applicable (slot/pointers not found)\n");
		rc = -2;
		goto out;
	}
	printf("bootzpon_hook: %s (slot=mtd%d+0x%x, ptr=0x%x/0x%x)\n",
	       site.applied ? "applied" : "original", mtd1_idx,
	       site.slot_off, site.ptr_off[0], site.ptr_off[1]);
	if (strcmp(action, "check") == 0 || (apply && site.applied == 1) ||
	    (revert && site.applied == 0)) {
		rc = 0;
		goto out;
	}
	if (!bzp_addr_ok(&site, cfg->mtd1_env_off)) {
		fprintf(stderr, "Error: refusing unsafe bootzpon hook offsets.\n");
		goto out;
	}

	/* Build the three edits. For apply: slot->new, pointers->slotVA+6.
	 * For revert: slot->orig, pointers->slotVA. */
	memcpy(slot_val, apply ? bzp_slot_new : bzp_slot_orig, BZP_SLOT_LEN);
	ptrval = (uint64_t)site.slot_off + BZP_VA_DELTA + (apply ? 6U : 0U);
	pa[0].off = site.slot_off; pa[0].len = BZP_SLOT_LEN;
	memcpy(pa[0].val, slot_val, BZP_SLOT_LEN);
	for (i = 0; i < 2; i++) {
		pa[1 + i].off = site.ptr_off[i]; pa[1 + i].len = 8U;
		bzp_wr64(pa[1 + i].val, ptrval);
	}
	npa = 3;

	/* Verify pre-state on the freshly read image before touching flash:
	 * slot must be the expected source state, both pointers the source value. */
	{
		int ap_chk = 0;
		uint64_t srcptr = (uint64_t)site.slot_off + BZP_VA_DELTA +
				  ((apply ? 0U : 6U));
		if (bzp_slot_ok(img, 0U, len, site.slot_off, &ap_chk) != 0 ||
		    ap_chk != (apply ? 0 : 1) ||
		    bzp_rd64(img + site.ptr_off[0]) != srcptr ||
		    bzp_rd64(img + site.ptr_off[1]) != srcptr) {
			fprintf(stderr, "Error: bootzpon state changed between scan and write.\n");
			goto out;
		}
	}

	/* Collect distinct blocks, then edit each. */
	{
		uint32_t b = site.slot_off & ~(MTD_BLOCK_SIZE - 1U);
		blks[nblk++] = b;
		for (i = 0; i < 2; i++) {
			b = site.ptr_off[i] & ~(MTD_BLOCK_SIZE - 1U);
			if (b != blks[0])
				blks[nblk++] = b;
		}
	}
	for (i = 0; i < (int)nblk; i++) {
		struct bzp_patch bp[3];
		int nb = 0, j;
		for (j = 0; j < npa; j++)
			if ((pa[j].off & ~(MTD_BLOCK_SIZE - 1U)) == blks[i])
				bp[nb++] = pa[j];
		if (nb == 0)
			continue;
		if (bzp_write_block(fd, blks[i], bp, nb, orig, patched) != 0) {
			/* already-written earlier blocks need manual recovery notice */
			if (i > 0)
				fprintf(stderr, "WARNING: block(s) 0x%x already rewritten; hook may be partial.\n",
					blks[0]);
			goto out;
		}
	}
	rc = 0;
	printf("[OK] bootzpon hook %s @mtd%d (slot 0x%x).\n",
	       apply ? "applied" : "reverted", mtd1_idx, site.slot_off);
out:
	if (fd >= 0)
		close(fd);
	free(img);
	free(orig);
	free(patched);
	return rc;
}

static int cmd_status(int mtd1_idx, const struct board_cfg *cfg)
{
	struct zxbw_state st;
	int st_ok = (load_state(mtd1_idx, cfg, &st) == 0);
	int bw_ok = check_bootweb_installed(mtd1_idx, cfg);

	printf("boot_mode: %s\n", st_ok ? mode_str(st.mode) : "owrt (default)");
	printf("bootweb: %s (mtd%d blk%d..%d)\n", bw_ok ? "installed" : "not_installed",
	       mtd1_idx, BWBLK_START_FWD, BWBLK_END_FWD);
	if (st_ok && st.recipe_magic == ZXBW_RECIPE_MAGIC) {
		const char *km = st.kern_read_mode == ZXBW_KREAD_RAW_FIT ? "rawfit" :
				 (st.kern_read_mode == ZXBW_KREAD_UBI_VOL ? "ubi" : "none");
		printf("kernel_read: %s @ 0x%08x +0x%x\n", km,
		       (unsigned)st.kern_start, (unsigned)st.kern_len);
	} else {
		printf("kernel_read: probe (no recipe)\n");
	}
	return 0;
}

/* Full saved-state dump: all zxbw_state fields + kernel recipe. */
static int cmd_state(int mtd1_idx, const struct board_cfg *cfg)
{
	struct zxbw_state st;
	int st_ok = (load_state(mtd1_idx, cfg, &st) == 0);
	if (!st_ok) { printf("state: INVALID / not saved\n"); return 1; }
	printf("state_valid   : yes\n");
	printf("mode          : %u (%s)\n", (unsigned)st.mode, mode_str(st.mode));
	printf("mac           : %02x:%02x:%02x:%02x:%02x:%02x (%s)\n",
	       st.mac[0], st.mac[1], st.mac[2], st.mac[3], st.mac[4], st.mac[5],
	       st.mac_valid ? "valid" : "invalid");
	printf("sn            : %s\n", st.sn);
	printf("reserved0     : 0x%02x (delegate=%s, layout_lock=%u)\n",
	       (unsigned)st.reserved0,
	       (st.reserved0 & 0x08U) ? "on" : "off",
	       (unsigned)((st.reserved0 & 0x06U) >> 1));
	if (st.recipe_magic == ZXBW_RECIPE_MAGIC) {
		const char *km = st.kern_read_mode == ZXBW_KREAD_RAW_FIT ? "rawfit" :
				 (st.kern_read_mode == ZXBW_KREAD_UBI_VOL ? "ubi" : "none");
		printf("kernel_read   : %s @ 0x%08x +0x%x\n", km,
		       (unsigned)st.kern_start, (unsigned)st.kern_len);
	} else {
		printf("kernel_read   : probe (no recipe)\n");
	}
	return 0;
}

static int cmd_mode(int mtd1_idx, const char *target, const struct board_cfg *cfg)
{
	struct zxbw_state st;
	uint32_t new_mode;

	if (strcmp(target, "owrt") == 0)
		new_mode = ZXBW_MODE_OWRT;
	else if (strcmp(target, "oem") == 0)
		new_mode = ZXBW_MODE_OEM_ONCE;
	else if (strcmp(target, "bootweb") == 0)
		new_mode = ZXBW_MODE_BOOTWEB;
	else {
		fprintf(stderr, "Invalid mode '%s' (expect owrt|bootweb|oem)\n", target);
		return 1;
	}

	load_state(mtd1_idx, cfg, &st);
#ifndef OPENWRT_FIRMWARE
	if (!st.mac_valid || !st.sn[0]) {
		uint8_t mac[6];
		uint8_t mac_ok = 0;
		char sn[32];
		detect_identity_from_system(mac, &mac_ok, sn);
		if (!st.mac_valid && mac_ok) {
			memcpy(st.mac, mac, 6);
			st.mac_valid = 1;
		}
		if (!st.sn[0] && sn[0])
			snprintf(st.sn, sizeof(st.sn), "%s", sn);
	}
#endif
	if ((st.reserved0 & ZXBW_BOARD_MASK) == 0U && cfg->board_flag != 0U)
		st.reserved0 |= (cfg->board_flag & ZXBW_BOARD_MASK);
	st.mode = new_mode;
	if (save_state(mtd1_idx, cfg, &st) != 0)
		return 1;
	printf("Next boot target set to '%s'.\n", target);
	return 0;
}

#ifndef OPENWRT_FIRMWARE
struct kv_pair {
	char key[64];
	char val[512];
};

static int update_env_block(uint8_t *env_blk, const struct board_cfg *cfg)
{
	uint32_t stored_crc = le32_r(env_blk);
	uint32_t calc_crc = crc32_ieee(env_blk + 4, MTD1_ENV_SIZE - 4);
	if (stored_crc != calc_crc) {
		fprintf(stderr, "Error: U-Boot env CRC mismatch (0x%08x != 0x%08x)!\n",
			stored_crc, calc_crc);
		return -1;
	}

	struct kv_pair kvs[96];
	int nkv = 0;
	const char *p = (const char *)(env_blk + 4);
	const char *end = (const char *)(env_blk + MTD1_ENV_SIZE);

	while (p < end && *p != '\0' && (uint8_t)*p != 0xffU && nkv < 96) {
		const char *eq = strchr(p, '=');
		size_t slen = strlen(p);
		if (eq && eq > p) {
			size_t klen = (size_t)(eq - p);
			size_t vlen = slen - klen - 1;
			if (klen < sizeof(kvs[0].key) && vlen < sizeof(kvs[0].val)) {
				memcpy(kvs[nkv].key, p, klen);
				kvs[nkv].key[klen] = '\0';
				memcpy(kvs[nkv].val, eq + 1, vlen);
				kvs[nkv].val[vlen] = '\0';
				nkv++;
			}
		}
		p += slen + 1;
	}

	/* bootcmd stays exactly as stock: the bootzpon hook runs `run o` before
	 * do_settings() is ever reached, so bootcmd is never consulted on our
	 * path and do_settings() may rewrite it freely. No bootcmd_orig/sv.
	 *
	 * Install stage writes only:
	 *   o = bootweb-only chain reading the FIXED offset 0x1c0000 (blk14).
	 * nand_read_skip_bad skips bad blocks on both sides symmetrically, so a
	 * fixed start needs no boff indirection. kstart/klen/kmode are written
	 * later by bootweb itself when OpenWrt is flashed. */
	struct kv_pair updates[] = {
		{ "bootdelay", "1" },
		{ "ethact", "none" },
		{ "ethrotate", "no" },
		{ "serverip", "0.0.0.0" },
		{ "o", "" },
	};
	snprintf(updates[4].val, sizeof(updates[4].val), "%s", cfg->o_val);

	for (size_t u = 0; u < sizeof(updates) / sizeof(updates[0]); u++) {
		int found = 0;
		for (int i = 0; i < nkv; i++) {
			if (strcmp(kvs[i].key, updates[u].key) == 0) {
				snprintf(kvs[i].val, sizeof(kvs[i].val), "%s", updates[u].val);
				found = 1;
				break;
			}
		}
		if (!found && nkv < 96) {
			kvs[nkv++] = updates[u];
		}
	}

	/* Remove leftovers from the old saveenv/dual-system scheme. */
	for (int i = 0; i < nkv; ) {
		if (strcmp(kvs[i].key, "oemboot") == 0 ||
		    strcmp(kvs[i].key, "bootcmd_orig") == 0 ||
		    strcmp(kvs[i].key, "sv") == 0) {
			for (int j = i; j + 1 < nkv; j++)
				kvs[j] = kvs[j + 1];
			nkv--;
		} else {
			i++;
		}
	}

	memset(env_blk, 0xff, MTD1_ENV_SIZE);
	size_t off = 4;
	for (int i = 0; i < nkv; i++) {
		size_t need = strlen(kvs[i].key) + 1 + strlen(kvs[i].val) + 1;
		if (off + need + 1 >= MTD1_ENV_SIZE) {
			fprintf(stderr, "Error: env overflow\n");
			return -1;
		}
		int w = snprintf((char *)(env_blk + off), MTD1_ENV_SIZE - off,
				 "%s=%s", kvs[i].key, kvs[i].val);
		off += (size_t)w + 1;
	}
	env_blk[off] = '\0';
	le32_w(env_blk, crc32_ieee(env_blk + 4, MTD1_ENV_SIZE - 4));
	return 0;
}
#endif

/* Write bootweb uImage into mtd1 blk14..19 (first good block), single slot.
 * Returns selected byte offset in *boff_out (>=0) on success, or -1 on error.
 * The 6-block window gives bad-block fallback room; blk20+ is the env area. */
#define BWBLK_START	14U
#define BWBLK_END	19U
static int write_bootweb_image(int mtd1_idx, const struct board_cfg *cfg,
			       const char *img_path, uint32_t *boff_out)
{
	struct stat st_file;
	if (stat(img_path, &st_file) != 0 || st_file.st_size < 128 ||
	    st_file.st_size > 0x40000) {
		fprintf(stderr, "Error: invalid bootweb uImage '%s'\n", img_path);
		return -1;
	}

	size_t padded_len = (((size_t)st_file.st_size + MTD_PAGE_SIZE - 1U) / MTD_PAGE_SIZE) *
			    MTD_PAGE_SIZE;
	if (padded_len > MTD_BLOCK_SIZE) {
		fprintf(stderr, "Error: bootweb image exceeds one 128 KiB block\n");
		return -1;
	}
	uint8_t *img_buf = malloc(padded_len);
	uint8_t *verify_buf = malloc(padded_len);
	if (!img_buf || !verify_buf) {
		free(img_buf); free(verify_buf);
		return -1;
	}
	memset(img_buf, 0xff, padded_len);

	FILE *fp = fopen(img_path, "rb");
	if (!fp || fread(img_buf, 1, (size_t)st_file.st_size, fp) != (size_t)st_file.st_size) {
		fprintf(stderr, "Error: failed reading '%s'\n", img_path);
		if (fp) fclose(fp);
		free(img_buf); free(verify_buf);
		return -1;
	}
	fclose(fp);

	uint8_t hdr_copy[64];
	memcpy(hdr_copy, img_buf, 64);
	uint32_t hcrc_stored = be32_r(hdr_copy + 4);
	memset(hdr_copy + 4, 0, 4);
	uint32_t ih_size = be32_r(img_buf + 12);
	size_t tail, t;
	int tail_bad = 0;
	if (ih_size >= 4096U && ih_size <= (size_t)st_file.st_size - 64U) {
		for (t = 64U + ih_size; t < (size_t)st_file.st_size; t++) {
			if (img_buf[t] != 0xFFU) { tail_bad = 1; break; }
		}
		tail = (size_t)st_file.st_size - 64U - ih_size;
	} else {
		tail_bad = 1; tail = 0;
	}
	if (be32_r(img_buf) != 0x27051956U ||
	    crc32_ieee(hdr_copy, 64) != hcrc_stored ||
	    tail_bad ||
	    be32_r(img_buf + 16) != 0x8f000000U ||
	    be32_r(img_buf + 20) != 0x8f000000U ||
	    crc32_ieee(img_buf + 64, ih_size) != be32_r(img_buf + 24) ||
	    strncmp((const char *)(img_buf + 32), cfg->ih_name, strlen(cfg->ih_name)) != 0) {
		fprintf(stderr, "Error: '%s' is not a valid '%s' uImage (ih_size=%u, file=%ld, tail=%u)\n",
			img_path, cfg->ih_name, ih_size, (long)st_file.st_size, (unsigned)tail);
		free(img_buf); free(verify_buf);
		return -1;
	}

	char dev[32];
	snprintf(dev, sizeof(dev), "/dev/mtd%d", mtd1_idx);
	int fd = open(dev, O_RDWR);
	if (fd < 0) {
		perror(dev);
		free(img_buf); free(verify_buf);
		return -1;
	}

	int rc = -1;
	for (uint32_t blk = BWBLK_START; blk <= BWBLK_END; blk++) {
		uint32_t off = blk * MTD_BLOCK_SIZE;
		if (is_bad_block(fd, off)) {
			printf("[INFO] mtd%d blk%u @0x%x is bad, trying next.\n",
			       mtd1_idx, blk, off);
			continue;
		}
		if (erase_block(fd, off) == 0 &&
		    write_exact(fd, (off_t)off, img_buf, padded_len) == 0 &&
		    read_exact(fd, (off_t)off, verify_buf, padded_len) == 0 &&
		    memcmp(img_buf, verify_buf, padded_len) == 0) {
			rc = 0;
			if (boff_out) *boff_out = off;
			printf("[OK] Wrote %s (%zu bytes) to %s blk%u @0x%x and verified.\n",
			       cfg->ih_name, (size_t)st_file.st_size, dev, blk, off);
			break;
		}
		fprintf(stderr, "[WARN] write/verify failed on %s blk%u @0x%x, trying next.\n",
			dev, blk, off);
	}
	close(fd);
	free(img_buf);
	free(verify_buf);
	if (rc != 0)
		fprintf(stderr, "Error: no good block in mtd%d blk%u..%u for bootweb\n",
			mtd1_idx, BWBLK_START, BWBLK_END);
	return rc;
}

static int cmd_update_bootweb(int mtd1_idx, const struct board_cfg *cfg,
			      const char *img_path)
{
	/* Refresh the bootweb image in mtd1 blk14..19. Nothing else to do:
	 * the `o` chain reads the fixed 0x1c0000 and nand_read_skip_bad keeps
	 * read/write symmetric over bad blocks, so env is left untouched (the
	 * chain may already carry the kernel read added after flashing). */
	if (write_bootweb_image(mtd1_idx, cfg, img_path, NULL) != 0)
		return 1;
	printf("[OK] bootweb image updated (env o unchanged).\n");
	return 0;
}

#ifndef OPENWRT_FIRMWARE
static int verify_oem_kernel1_intact(void)
{
	FILE *fp = fopen("/proc/csp/versionstates", "r");
	char line[256];
	unsigned int v1 = 0;
	int found = 0;
	int m7 = -1;
	uint32_t s7 = 0;
	int fd = -1;
	int ok = 0;
	uint8_t buf[4096];

	if (fp) {
		while (fgets(line, sizeof(line), fp)) {
			if (sscanf(line, "version1states : 0x%x", &v1) == 1) {
				found = 1;
				break;
			}
		}
		fclose(fp);
	}

	if (found && (v1 & 0x0cU) == 0x0cU)
		return 0;

	/*
	 * When OEM boots from kernel2 (Index 1), ZTE U-Boot sets version2states=0x8f
	 * and leaves version1states=0x83 (magic/header valid, active payload CRC bits
	 * 0x0c only populated for the booted slot). Reject 0x83 without checking mtd7
	 * only if header/CRC on flash actually fails.
	 */
	if (found && (v1 & 0x83U) != 0x83U) {
		fprintf(stderr,
			"Error: OEM kernel1 (Index 0) missing/invalid (version1states=0x%x); refusing install to protect U-Boot boot chain.\n",
			v1);
		return -1;
	}

	if (find_mtd_info("kernel1", &m7, &s7) != 0 || s7 < MTD_BLOCK_SIZE) {
		fprintf(stderr, "Error: valid 'kernel1' partition not found (sz=0x%x)\n", s7);
		return -1;
	}

	{
		char dev7[32];
		snprintf(dev7, sizeof(dev7), "/dev/mtd%d", m7);
		fd = open(dev7, O_RDONLY);
		if (fd < 0) {
			perror("open kernel1 ro");
			return -1;
		}
	}

	for (uint32_t blk = 0; blk < 8U && (blk * MTD_BLOCK_SIZE) < s7; blk++) {
		uint32_t off = blk * MTD_BLOCK_SIZE;
		if (is_bad_block(fd, off))
			continue;
		if (read_exact(fd, (off_t)off, buf, sizeof(buf)) == 0) {
			uint32_t hdr_off = le32_r(buf + 16);
			if (le32_r(buf + 0) == 0x99999999U &&
			    le32_r(buf + 4) == 0x44444444U &&
			    le32_r(buf + 8) == 0x55555555U &&
			    le32_r(buf + 12) == 0xaaaaaaaaU &&
			    hdr_off <= 0x400U) {
				uint32_t base = hdr_off + 0x14U;
				uint32_t calc = crc32_ieee(buf + base, 204U);
				uint32_t stored = le32_r(buf + base + 204U);
				if (calc == stored) {
					for (size_t i = 0x200U; i < sizeof(buf); i++) {
						if (buf[i] != 0xffU) {
							ok = 1;
							break;
						}
					}
				}
			}
		}
		break;
	}
	close(fd);

	if (!ok) {
		fprintf(stderr,
			"Error: OEM kernel1 (/dev/mtd%d) header/CRC invalid (version1states=0x%x); refusing install to protect U-Boot boot chain.\n",
			m7, v1);
		return -1;
	}

	printf("[OK] Verified OEM kernel1 (/dev/mtd%d) ZTE header & CRC32 intact (version1states=0x%x).\n",
	       m7, v1);
	return 0;
}

static void unmount_mtd6_if_mounted(int mtd6_idx)
{
	FILE *fp = fopen("/proc/mounts", "r");
	char dev[64], line[512];
	char mnts[8][256];
	int nmnt = 0;

	if (!fp)
		return;
	snprintf(dev, sizeof(dev), "/dev/mtdblock%d", mtd6_idx);
	while (fgets(line, sizeof(line), fp) && nmnt < 8) {
		char src[128] = {0}, dst[256] = {0};
		if (sscanf(line, "%127s %255s", src, dst) == 2 &&
		    strcmp(src, dev) == 0) {
			snprintf(mnts[nmnt], sizeof(mnts[0]), "%s", dst);
			nmnt++;
		}
	}
	fclose(fp);

	for (int i = nmnt - 1; i >= 0; i--) {
		sync();
		if (umount2(mnts[i], 0) != 0)
			umount2(mnts[i], MNT_DETACH);
		printf("[OK] Unmounted %s from %s before flashing BootWeb.\n", dev, mnts[i]);
	}
}

static int cmd_install(int mtd1_idx, int mtd6_idx, const char *img_path,
		       int apply_hook, const struct board_cfg *cfg)
{
	if (verify_oem_kernel1_intact() != 0)
		return 1;

	unmount_mtd6_if_mounted(mtd6_idx);

	/* 1. Snapshot mtd1 and verify RSA-signed U-Boot code before env_off */
	char dev1[32];
	snprintf(dev1, sizeof(dev1), "/dev/mtd%d", mtd1_idx);

	uint8_t *mtd1_buf = malloc(cfg->mtd1_size);
	uint8_t *mtd1_post = malloc(cfg->mtd1_size);
	if (!mtd1_buf || !mtd1_post) {
		free(mtd1_buf);
		free(mtd1_post);
		return 1;
	}

	int fd1 = open(dev1, O_RDWR);
	if (fd1 < 0) {
		perror("open mtd1 rw");
		free(mtd1_buf);
		free(mtd1_post);
		return 1;
	}
	if (read_exact(fd1, 0, mtd1_buf, cfg->mtd1_size) != 0) {
		fprintf(stderr, "Error: failed reading %s\n", dev1);
		close(fd1);
		free(mtd1_buf);
		free(mtd1_post);
		return 1;
	}
	/* Live env is the first good block (U-Boot nand_read_skip_bad semantics).
	 * env_off is where the env block is actually (re)written. The code-area
	 * CRC below deliberately stops at the BootWeb image window (BWBLK_START):
	 * blk14..19 are 0xFF spare blocks that THIS install rewrites, so counting
	 * them as code makes pre/post CRC differ on every install. Real U-Boot
	 * code (Stage 1 + RSA prefix, incl. the bootzpon hook sites in blk3/blk4)
	 * lies below BWBLK_START and stays fully covered by the CRC. */
	int env_off = find_env_good_block(fd1, cfg);
	if (env_off < 0) {
		fprintf(stderr, "Error: %s has no good U-Boot env block!\n", dev1);
		close(fd1);
		free(mtd1_buf);
		free(mtd1_post);
		return 1;
	}
	/* Locate the bootzpon hook site once; code-area CRC below normalizes its
	 * three edit windows so applying the hook is not mistaken for tampering.
	 * Stage 1 and the RSA-verified prefix remain fully covered by the CRC. */
	struct bzp_site bzp = {0};
	int bzp_found = (bzp_scan(mtd1_buf, cfg->mtd1_env_off, &bzp) == 0);
	/* CRC over code only: [0, BWBLK_START). The image window blk14..19 is
	 * intentionally excluded (see comment above); hook edit windows are
	 * normalized inside code_crc_bzp so applying the hook is not tampering. */
	uint32_t code_crc_len = BWBLK_START * MTD_BLOCK_SIZE;
	uint32_t pre_code_crc = code_crc_bzp(mtd1_buf, code_crc_len,
					     bzp_found ? &bzp : NULL);

	/* 2. Write bootweb uImage to mtd1 blk14..19 (first good block) */
	if (write_bootweb_image(mtd1_idx, cfg, img_path, NULL) != 0) {
		close(fd1);
		free(mtd1_buf);
		free(mtd1_post);
		return 1;
	}

	/* 3. Prepare transient state (mode/board only; mac/sn come from OEM chain).
	 * Saved to env AFTER step 4, because step 4 rewrites the whole env block
	 * from a snapshot taken before this point. */
	struct zxbw_state st;
	load_state(mtd1_idx, cfg, &st);
	if ((st.reserved0 & ZXBW_BOARD_MASK) == 0U && cfg->board_flag != 0U)
		st.reserved0 |= (cfg->board_flag & ZXBW_BOARD_MASK);
	st.mode = ZXBW_MODE_BOOTWEB;

	/* 4. Update ONLY the live (first good) env block; verify code area is
	 * untouched. read the block from its good-block offset in the mtd1 image. */
	uint8_t new_env[MTD1_ENV_SIZE];
	memcpy(new_env, mtd1_buf + env_off, MTD1_ENV_SIZE);
	if (update_env_block(new_env, cfg) != 0) {
		close(fd1);
		free(mtd1_buf);
		free(mtd1_post);
		return 1;
	}
	if (erase_block(fd1, (uint32_t)env_off) != 0 ||
	    write_exact(fd1, (off_t)env_off, new_env, MTD1_ENV_SIZE) != 0 ||
	    read_exact(fd1, 0, mtd1_post, cfg->mtd1_size) != 0) {
		fprintf(stderr, "Error: failed updating env block in %s!\n", dev1);
		close(fd1);
		free(mtd1_buf);
		free(mtd1_post);
		return 1;
	}
	close(fd1);

	uint32_t post_code_crc = code_crc_bzp(mtd1_post, code_crc_len,
					      bzp_found ? &bzp : NULL);
	free(mtd1_buf);
	free(mtd1_post);
	if (pre_code_crc != post_code_crc) {
		fprintf(stderr, "CRITICAL ERROR: %s code area CRC changed (0x%08x -> 0x%08x)!\n",
			dev1, pre_code_crc, post_code_crc);
		return 1;
	}
	printf("[OK] Updated U-Boot env (%s+0x%x, first good block); code CRC=0x%08x intact.\n",
	       dev1, env_off, post_code_crc);

	/* 3b. Persist mode/board to env (after the full env-block rewrite above). */
	if (save_state(mtd1_idx, cfg, &st) != 0) {
		fprintf(stderr, "WARN: failed to save bootweb mode to env\n");
	}

	/* 4b. Optionally apply the bootzpon string-slot hook so the original
	 * run_command("bootzpon") executes `run o;bootzpon` before do_settings().
	 * Failure is fatal here: without the hook, bootcmd (stock) will run and
	 * our chain in env `o` will never be reached. */
	if (apply_hook) {
		int hook_rc = cmd_bootzpon_hook(mtd1_idx, cfg, "apply");
		if (hook_rc == 0)
			printf("[OK] bootzpon hook applied; boot will run o then bootzpon.\n");
		else if (hook_rc == -2)
			fprintf(stderr, "ERROR: bootzpon hook not applicable on this U-Boot build; install cannot work.\n");
		else {
			fprintf(stderr, "ERROR: bootzpon hook apply failed; install aborted.\n");
			return 1;
		}
		if (hook_rc == -2)
			return 1;
	} else {
		printf("[INFO] bootzpon hook NOT applied (--no-hook); "
		       "stock bootcmd will boot the OEM system, env o unused.\n");
	}

	/* 5. Remove legacy dual-system / oem-kboot artifacts if present */
	struct stat st_apps;
	if (stat("/opt/cu/apps", &st_apps) == 0 && S_ISDIR(st_apps.st_mode)) {
		struct stat st_tt;
		if (stat("/opt/cu/apps/tt", &st_tt) == 0 && S_ISDIR(st_tt.st_mode)) {
			FILE *uf = fopen("/opt/cu/apps/tt/ufwmg", "w");
			if (uf) {
				fputs("#!/bin/sh\nexec /bin/ufwmg \"$@\"\n", uf);
				fclose(uf);
				chmod("/opt/cu/apps/tt/ufwmg", 0755);
			}
		}
		unlink("/opt/cu/apps/owrt");
		unlink("/opt/cu/apps/.owrt-boot/zx_kboot.ko");
		unlink("/opt/cu/apps/.owrt-boot/mode");
		printf("[OK] Cleaned legacy dual-system hooks.\n");
	}

	return 0;
}

static int cmd_tcp_send(int port, const char *path)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		perror("open tcp-send path");
		return 1;
	}
	int srv = socket(AF_INET, SOCK_STREAM, 0);
	if (srv < 0) {
		perror("socket");
		close(fd);
		return 1;
	}
	int one = 1;
	setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons((uint16_t)port);
	if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
	    listen(srv, 1) < 0) {
		perror("bind/listen");
		close(srv);
		close(fd);
		return 1;
	}
	int cli = accept(srv, NULL, NULL);
	close(srv);
	if (cli < 0) {
		perror("accept");
		close(fd);
		return 1;
	}
	uint8_t buf[32768];
	uint64_t total = 0;
	uint32_t crc = 0xffffffffU;
	for (;;) {
		ssize_t r = read(fd, buf, sizeof(buf));
		if (r < 0) {
			if (errno == EINTR) continue;
			close(cli);
			close(fd);
			return 1;
		}
		if (r == 0) break;
		for (ssize_t i = 0; i < r; i++) {
			crc ^= buf[i];
			for (int b = 0; b < 8; b++)
				crc = (crc & 1U) ? ((crc >> 1) ^ 0xedb88320U) : (crc >> 1);
		}
		ssize_t off = 0;
		while (off < r) {
			ssize_t w = write(cli, buf + off, (size_t)(r - off));
			if (w <= 0) {
				if (w < 0 && errno == EINTR) continue;
				close(cli);
				close(fd);
				return 1;
			}
			off += w;
		}
		total += (uint64_t)r;
	}
	close(cli);
	close(fd);
	printf("%llu %08x\n", (unsigned long long)total, crc ^ 0xffffffffU);
	return 0;
}
#endif

int main(int argc, char **argv)
{
#ifndef OPENWRT_FIRMWARE
	if (argc >= 4 && strcmp(argv[1], "tcp-send") == 0)
		return cmd_tcp_send(atoi(argv[2]), argv[3]);
#endif

	int mtd1_idx = -1, mtd6_idx = -1, mtd8_idx = -1;
	struct board_cfg cfg;

	if (detect_device_mtd(&mtd1_idx, &mtd6_idx, &mtd8_idx, &cfg) != 0)
		return 1;
	(void)mtd8_idx;

	if (argc < 2 || strcmp(argv[1], "status") == 0)
		return cmd_status(mtd1_idx, &cfg);

	if (strcmp(argv[1], "mode") == 0) {
		if (argc < 3) {
			fprintf(stderr, "Usage: %s mode <owrt|bootweb|oem>\n", argv[0]);
			return 1;
		}
		return cmd_mode(mtd1_idx, argv[2], &cfg);
	}

	if (strcmp(argv[1], "owrt") == 0 || strcmp(argv[1], "bootweb") == 0 ||
	    strcmp(argv[1], "oem") == 0)
		return cmd_mode(mtd1_idx, argv[1], &cfg);

	if (strcmp(argv[1], "state") == 0)
		return cmd_state(mtd1_idx, &cfg);

	if (strcmp(argv[1], "env") == 0)
		return cmd_env(argc, argv, mtd1_idx, &cfg);

	if (strcmp(argv[1], "bootzpon-hook") == 0) {
		if (argc < 3) {
			fprintf(stderr, "Usage: %s bootzpon-hook {check|apply|revert}\n", argv[0]);
			return 1;
		}
		return cmd_bootzpon_hook(mtd1_idx, &cfg, argv[2]) < 0 ? 1 : 0;
	}

#ifndef OPENWRT_FIRMWARE
	if (strcmp(argv[1], "install") == 0) {
		int apply_hook = 1;
		if (argc < 3) {
			fprintf(stderr, "Usage: %s install <bootweb-g7615.uImage> [--no-hook]\n", argv[0]);
			return 1;
		}
		for (int i = 3; i < argc; i++)
			if (strcmp(argv[i], "--no-hook") == 0)
				apply_hook = 0;
		return cmd_install(mtd1_idx, mtd6_idx, argv[2], apply_hook, &cfg);
	}
#endif

	if (strcmp(argv[1], "update-bootweb") == 0) {
		if (argc < 3) {
			fprintf(stderr, "Usage: %s update-bootweb <bootweb-g7615.uImage>\n", argv[0]);
			return 1;
		}
		return cmd_update_bootweb(mtd1_idx, &cfg, argv[2]);
	}

#ifdef OPENWRT_FIRMWARE
	fprintf(stderr,
		"Usage: %s {status|state|mode <owrt|bootweb|oem>|owrt|bootweb|oem|env <get [key]|set <key> <value>|list|export-image <file>|import-image <file>>|update-bootweb <bootweb-g7615.uImage>}\n",
		argv[0]);
#else
	fprintf(stderr,
		"Usage: %s {status|state|mode <owrt|bootweb|oem>|install <bootweb-g7615.uImage> [--no-hook]|bootzpon-hook <check|apply|revert>|env <get [key]|set <key> <value>|list|export-image <file>|import-image <file>>|update-bootweb <bootweb-g7615.uImage>}\n",
		argv[0]);
#endif
	return 1;
}
