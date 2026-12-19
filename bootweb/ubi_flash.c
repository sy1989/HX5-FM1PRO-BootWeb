/* SPDX-License-Identifier: GPL-2.0 */
#include "hw.h"

#define UBI_EC_MAGIC		0x55424923U /* "UBI#" */
#define UBI_VID_MAGIC		0x55424921U /* "UBI!" */
#define UBI_LAYOUT_VOL_ID	0x7fffefffU
#define UBI_LEB_SIZE		(NAND_BLOCK_SIZE - 2U * NAND_PAGE_SIZE) /* 126976 */
#define UBI_VTBL_RECS		128U
#define UBI_VTBL_REC_SZ		172U
#define UBI_VID_DYNAMIC		1U
#define UBI_VTBL_AUTORESIZE	0x01U

#define FDT_MAGIC		0xd00dfeedU
#define FDT_BEGIN_NODE		1U
#define FDT_END_NODE		2U
#define FDT_PROP		3U
#define FDT_NOP			4U
#define FDT_END			9U

/* 好块分布启发式的前/后分界: 按当前布局对半分 */
#define UBI_PART_FRONT_BLKS	(g_ubi_nr_blks / 2U)

/* ---- State persistence now lives entirely in the U-Boot env -------------
 * The mtd6 "state" block is retired. struct zxbw_state remains a transient
 * in-memory cache so the many existing call sites are unaffected; its fields
 * are (de)serialized to env keys:
 *   kstart/klen/kmode  kernel read recipe (byte address/length + mode)
 *   zmode              one-shot boot mode: owrt|oem|web
 *   zflags             hex bitmask (layout/ochain/UBI_REBUILT/board)
 * mac/sn are NOT persisted: zxbw_get_identity() reads them from the OEM
 * paramtag / ethaddr chain. Env already carries a whole-block CRC32, so no
 * separate state CRC/magic is needed. A missing env var is treated as "not
 * recorded" (probe fallback), which also cleanly migrates old installations
 * that still have a state block on mtd6.
 * NOTE: zxbw_env_get/set are declared in hw.h and defined later in this file.
 */
static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int parse_hex_u32(const char *s, uint32_t *out)
{
	uint32_t v = 0U;
	int i, nib;

	if (!s || s[0] == '\0')
		return -1;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		s += 2;
	if (*s == '\0')
		return -1;
	for (i = 0; s[i]; i++) {
		if (i >= 8)
			return -1;
		nib = hex_nibble(s[i]);
		if (nib < 0)
			return -1;
		v = (v << 4) | (uint32_t)nib;
	}
	*out = v;
	return 0;
}

/* Refresh the kernel-recipe fields of an in-memory state from env.
 * Values are accepted only when block-aligned and inside the flash range;
 * otherwise the recipe is left "not recorded" so boot falls back to probing. */
static void zxbw_state_load_recipe(struct zxbw_state *st)
{
	char val[ZXBW_ENV_VALUE_MAX];
	uint32_t start = 0U, len = 0U;

	st->recipe_magic = 0;
	st->kern_start = 0;
	st->kern_len = 0;
	st->kern_read_mode = ZXBW_KREAD_NONE;
	st->recipe_crc32 = 0;

	if (zxbw_env_get("kstart", val, sizeof(val)) != 0 ||
	    parse_hex_u32(val, &start) != 0)
		return;
	if (zxbw_env_get("klen", val, sizeof(val)) != 0 ||
	    parse_hex_u32(val, &len) != 0)
		return;
	/* kstart 下限与写保护一致: 只禁 mtd1 U-Boot 段, 允许从 0xd00000
	 * (Syzygy prod-single-104 布局, 块104)等分区加载内核。 */
	if (start % NAND_BLOCK_SIZE != 0U || len == 0U ||
	    len % NAND_BLOCK_SIZE != 0U ||
	    start < FLASH_WRITE_FLOOR_OFF ||
	    (uint64_t)start + (uint64_t)len >
	        (uint64_t)NAND_TOTAL_BLOCKS * NAND_BLOCK_SIZE)
		return;

	st->kern_start = start;
	st->kern_len = len;
	if (zxbw_env_get("kmode", val, sizeof(val)) == 0 &&
	    bw_strcmp(val, "ubi") == 0)
		st->kern_read_mode = ZXBW_KREAD_UBI_VOL;
	else
		st->kern_read_mode = ZXBW_KREAD_RAW_FIT;
	st->recipe_magic = ZXBW_RECIPE_MAGIC;
}

int zxbw_load_state(struct zxbw_state *st)
{
	char val[ZXBW_ENV_VALUE_MAX];
	uint32_t flags = 0U;

	bw_memset(st, 0, sizeof(*st));
	st->magic = ZXBW_STATE_MAGIC;
	st->version = ZXBW_STATE_VERSION;
	st->mode = ZXBW_MODE_OWRT;

	zxbw_state_load_recipe(st);

	if (zxbw_env_get("zmode", val, sizeof(val)) == 0) {
		if (bw_strcmp(val, "web") == 0)
			st->mode = ZXBW_MODE_BOOTWEB;
		else if (bw_strcmp(val, "oem") == 0)
			st->mode = ZXBW_MODE_OEM_ONCE;
	}
	if (zxbw_env_get("zflags", val, sizeof(val)) == 0 &&
	    parse_hex_u32(val, &flags) == 0)
		st->reserved0 = (uint8_t)flags;
	return 0;
}

int zxbw_save_state(const struct zxbw_state *st_in)
{
	char val[32];
	int rc = 0;

	/* Kernel read recipe -> env (the authoritative persistent copy). */
	if (st_in->recipe_magic == ZXBW_RECIPE_MAGIC) {
		bsnprintf(val, sizeof(val), "0x%08x", (unsigned)st_in->kern_start);
		if (zxbw_env_set("kstart", val, NULL, 0U) != 0) rc = -1;
		bsnprintf(val, sizeof(val), "0x%08x", (unsigned)st_in->kern_len);
		if (zxbw_env_set("klen", val, NULL, 0U) != 0) rc = -1;
		zxbw_env_set("kmode",
			st_in->kern_read_mode == ZXBW_KREAD_UBI_VOL ? "ubi" : "rawfit",
			NULL, 0U);
	}
	/* One-shot boot mode. */
	{
		const char *m = "owrt";
		if (st_in->mode == ZXBW_MODE_BOOTWEB) m = "web";
		else if (st_in->mode == ZXBW_MODE_OEM_ONCE) m = "oem";
		zxbw_env_set("zmode", m, NULL, 0U);
	}
	bsnprintf(val, sizeof(val), "0x%02x", (unsigned)st_in->reserved0);
	if (zxbw_env_set("zflags", val, NULL, 0U) != 0) rc = -1;
	return rc;
}

/* 自定义 o 链模板 (env `o`; bootzpon 劫持 `run o;bootzpon` 最先执行它):
 * 读取方式 read_mode:
 *   READ_PRE  启动 BootWeb 前 `mw.l 0x88000000 0; nand read 0x88000000
 *             $(kstart) $(klen)` 预读内核分区 (仅独立 kernel 分区裸 FIT);
 *   READ_POST BootWeb 交回后 `nand read 0x88000000 $(kstart) $(klen);
 *             setenv bootargs; bootm 0x88000000` 读内核并引导 (仅独立分区 FIT,
 *             此时 web_bootm 只能 0);
 *   READ_WEB  不预读, BootWeb 启动后按 recipe 从内核分区或 UBI 卷读内核。
 * 随后固定读入 256KiB BootWeb 到 0x8e000000 并 bootm 启动。
 * web_bootm=0: 链末尾补 `setenv bootargs; bootm 0x88000000`, BootWeb 交回后
 *   由 o 链引导已装入 0x88000000 的内核;
 * web_bootm=1: 链不含内核 bootm, 由 BootWeb 读入后直接 bootm; 此时 BootWeb
 *   直接调用 do_bootm 不走命令解析, 所以链首必须 `setenv bootargs;` 先清掉
 *   旧内核命令行 (与 web_bootm=0 链里的 setenv bootargs 等效)。
 * bootcmd 始终不动(保持原厂值)。 */
static int build_ochain(char *buf, size_t sz, int read_mode, int web_bootm)
{
	int n;

	if (read_mode == ZXBW_READ_POST) {
		if (web_bootm)
			return -1;
		n = bsnprintf(buf, sz,
			"nand read 0x8e000000 0x1c0000 0x40000; "
			"bootm 0x8e000000; "
			"nand read 0x88000000 $(kstart) $(klen); "
			"setenv bootargs; bootm 0x88000000");
	} else if (read_mode == ZXBW_READ_PRE) {
		if (!web_bootm) {
			n = bsnprintf(buf, sz,
				"mw.l 0x88000000 0; "
				"nand read 0x88000000 $(kstart) $(klen); "
				"nand read 0x8e000000 0x1c0000 0x40000; "
				"bootm 0x8e000000; setenv bootargs; bootm 0x88000000");
		} else {
			n = bsnprintf(buf, sz,
				"setenv bootargs; mw.l 0x88000000 0; "
				"nand read 0x88000000 $(kstart) $(klen); "
				"nand read 0x8e000000 0x1c0000 0x40000; "
				"bootm 0x8e000000");
		}
	} else if (!web_bootm) {
		n = bsnprintf(buf, sz,
			"nand read 0x8e000000 0x1c0000 0x40000; "
			"bootm 0x8e000000; setenv bootargs; bootm 0x88000000");
	} else {
		n = bsnprintf(buf, sz,
			"setenv bootargs; "
			"nand read 0x8e000000 0x1c0000 0x40000; "
			"bootm 0x8e000000");
	}
	if (n < 0 || (size_t)n >= sz)
		return -1;
	return 0;
}

/* apply_dts_layout 后置位: 当前固件 DTB 布局为 UBI 内核卷(kernel 槽只读) */
static int s_dtb_kern_ro;
static char s_dtb_kern_label[16];
static char s_dtb_ubi_label[24];
/* apply_dts_layout 后置位: rootfs 为单卷 linux,ubi + 独立 rootfs_data 分区 */
static int s_dtb_rdata_ded;
static uint32_t s_dtb_rdata_start_blk, s_dtb_rdata_nr_blks;
static char s_dtb_rdata_note[96];
static int rdata_part_ensure(int do_format, int reuse, char *msg_buf, size_t msg_sz);

/* 刷写成功后: 把内核读法写进 env (kstart/klen/kmode), 并按内核类型更新 env o 链。
 *
 * 这里先写默认引导链 (read=web + o 链 bootm, 适用 FIT/UBI); 具体的
 * read / bootm 位置选项由刷写入口的 uboot_env_apply_boot_mode() 随后覆盖。
 * 两条链末尾都是 `setenv bootargs; bootm 0x88000000`: BootWeb 交回后引导已装 OpenWrt。
 * 安装阶段 o 链不含读内核/bootm 内核(由 zx_bootweb_ctl 写入); 刷机成功后
 * 才由这里按实际情况补全 —— 这正是「后续刷写时 bootweb 更新读和 kernel 的 env」。
 * 失败仅告警, 不阻断刷写。 */
static void zxbw_record_kernel_recipe(uint8_t mode, uint32_t start, uint32_t len)
{
	struct zxbw_state st;
	char o_val[320];
	char val[32];
	uint32_t ustart = (uint32_t)(g_ubi_start_blk * NAND_BLOCK_SIZE);
	uint32_t ulen = (uint32_t)(g_ubi_nr_blks * NAND_BLOCK_SIZE);
	uint32_t rsize = g_rdata_nr_blks
		? (uint32_t)(g_rootfs_nr_blks * NAND_BLOCK_SIZE) : 0U;
	int rc;

	if (start % NAND_BLOCK_SIZE != 0U || len == 0U ||
	    len % NAND_BLOCK_SIZE != 0U ||
	    (ulen % NAND_BLOCK_SIZE) != 0U || ulen == 0U)
		return;

	/* 1. 内核读法 -> env (经由 state 缓存的 env 后端) */
	zxbw_load_state(&st);
	st.recipe_magic = ZXBW_RECIPE_MAGIC;
	st.kern_start = start;
	st.kern_len = len;
	st.kern_read_mode = mode;
	st.recipe_reserved[0] = st.recipe_reserved[1] = st.recipe_reserved[2] = 0U;
	rc = zxbw_save_state(&st);

	/* 1b. 完整分区布局 -> env: ustart/ulen = 统一 UBI 写区(rootfs +
	 * rootfs_data); rsize = rootfs 分区大小(用于分列显示). */
	bsnprintf(val, sizeof(val), "0x%08x", (unsigned)ustart);
	if (zxbw_env_set("ustart", val, NULL, 0U) != 0) rc = -1;
	bsnprintf(val, sizeof(val), "0x%08x", (unsigned)ulen);
	if (zxbw_env_set("ulen", val, NULL, 0U) != 0) rc = -1;
	bsnprintf(val, sizeof(val), "0x%08x", (unsigned)rsize);
	if (zxbw_env_set("rsize", val, NULL, 0U) != 0) rc = -1;
	/* 独立 rootfs_data UBI 分区(双 UBI 布局): 记录字节偏移/长度,
	 * 供重启后 clear overlay 按 env 找对分区; 非该布局写 0 清掉旧值. */
	{
		uint32_t ds = (s_dtb_rdata_ded && s_dtb_rdata_nr_blks)
			? (uint32_t)(s_dtb_rdata_start_blk * NAND_BLOCK_SIZE) : 0U;
		uint32_t dl = (s_dtb_rdata_ded && s_dtb_rdata_nr_blks)
			? (uint32_t)(s_dtb_rdata_nr_blks * NAND_BLOCK_SIZE) : 0U;

		bsnprintf(val, sizeof(val), "0x%08x", (unsigned)ds);
		if (zxbw_env_set("dstart", val, NULL, 0U) != 0) rc = -1;
		bsnprintf(val, sizeof(val), "0x%08x", (unsigned)dl);
		if (zxbw_env_set("dlen", val, NULL, 0U) != 0) rc = -1;
	}

	/* 2. 重建默认自定义 o 链 (read=web + o 链 bootm; 不碰 bootcmd 原厂值) */
	if (build_ochain(o_val, sizeof(o_val), 0, 0) != 0 ||
	    zxbw_env_set("o", o_val, NULL, 0U) != 0)
		rc = -1;

	if (rc == 0)
		bprintf("[BootWeb] kernel recipe + env o saved: %s @ 0x%08x +0x%x\n",
			mode == ZXBW_KREAD_RAW_FIT ? "rawfit" : "ubi",
			(unsigned)start, (unsigned)len);
	else
		bprintf("[BootWeb] WARN: failed to save kernel recipe / env o\n");
}

static int parse_hex_byte(const char *s, uint8_t *out)
{
	int i;
	uint8_t v = 0;
	for (i = 0; i < 2; i++) {
		char c = s[i];
		v <<= 4;
		if (c >= '0' && c <= '9')
			v |= (uint8_t)(c - '0');
		else if (c >= 'a' && c <= 'f')
			v |= (uint8_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			v |= (uint8_t)(c - 'A' + 10);
		else
			return -1;
	}
	*out = v;
	return 0;
}

static int read_ptag_identity(uint8_t mac[6], int *mac_ok, char sn[32])
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t b, pos;

	*mac_ok = 0;
	sn[0] = '\0';

	for (b = 0; b < MTD3_PTAG_NR_BLKS; b++) {
		uint32_t blk = MTD3_PTAG_START_BLK + b;
		if (nand_block_is_bad(blk))
			continue;
		if (nand_read_page(blk, 0, pg) != 0)
			continue;
		if (bw_memcmp(pg, "TAGH", 4) != 0)
			continue;
		pos = 20U;
		{
			int got_200 = 0;
			while (pos + 6U <= NAND_PAGE_SIZE) {
				uint16_t tag = le16_r(pg + pos);
				uint16_t alen = le16_r(pg + pos + 4U);
				uint32_t step = (6U + alen + 3U) & ~3U;
				if (tag == 0xffffU || alen == 0U || pos + 6U + alen > NAND_PAGE_SIZE)
					break;
				if (tag == 0x0100U && alen == 6U && (pg[pos + 6U] & 1U) == 0U) {
					bw_memcpy(mac, pg + pos + 6U, 6U);
					*mac_ok = 1;
				} else if (tag == 0x0200U && alen > 0U && alen < 32U) {
					bw_memcpy(sn, pg + pos + 6U, alen);
					sn[alen] = '\0';
					got_200 = 1;
				} else if (!got_200 && tag == 0x0300U && alen > 0U && alen < 32U) {
					bw_memcpy(sn, pg + pos + 6U, alen);
					sn[alen] = '\0';
				}
				if (!step)
					break;
				pos += step;
			}
		}
		return (*mac_ok || sn[0]) ? 0 : -1;
	}
	return -1;
}

static int read_uboot_ethaddr(uint8_t mac[6])
{
	static uint8_t env_pg[NAND_PAGE_SIZE];
	uint32_t env_blk;
	uint32_t pg;
	int i;

	/* U-Boot reads env via nand_read_skip_bad(): the live block is the first
	 * good one in the env region, not necessarily the fixed start block. */
	for (env_blk = MTD1_ENV_START_BLK;
	     env_blk < MTD1_ENV_START_BLK + MTD1_ENV_NR_BLKS; env_blk++)
		if (!nand_block_is_bad(env_blk))
			break;
	if (env_blk >= MTD1_ENV_START_BLK + MTD1_ENV_NR_BLKS)
		return -1;

	/* Scan first 4 pages of U-Boot env block for "ethaddr=xx:xx:xx:xx:xx:xx" */
	for (pg = 0; pg < 4; pg++) {
		if (nand_read_page(env_blk, pg, env_pg) != 0)
			break;
		for (i = 0; i + 25 < (int)NAND_PAGE_SIZE; i++) {
			if ((i == 0 || env_pg[i - 1] == 0) &&
			    bw_memcmp(&env_pg[i], "ethaddr=", 8) == 0) {
				const char *m = (const char *)&env_pg[i + 8];
				int k, ok = 1;
				for (k = 0; k < 6; k++) {
					if (parse_hex_byte(m + k * 3, &mac[k]) != 0) {
						ok = 0;
						break;
					}
					if (k < 5 && m[k * 3 + 2] != ':') {
						ok = 0;
						break;
					}
				}
				if (ok && (mac[0] & 1U) == 0)
					return 0;
			}
		}
	}
	return -1;
}

void zxbw_get_identity(uint8_t mac[6], char sn[32])
{
	struct zxbw_state st;
	uint8_t ptag_mac[6];
	char ptag_sn[32];
	int ptag_mac_ok = 0;

	ptag_sn[0] = '\0';
	if (zxbw_load_state(&st) == 0 && st.mac_valid) {
		bw_memcpy(mac, st.mac, 6);
	} else {
		read_ptag_identity(ptag_mac, &ptag_mac_ok, ptag_sn);
		if (ptag_mac_ok) {
			bw_memcpy(mac, ptag_mac, 6);
		} else if (read_uboot_ethaddr(mac) != 0) {
			mac[0] = 0x02; mac[1] = 0x76;
			mac[2] = 0x15;
			mac[3] = 0x00; mac[4] = 0x00; mac[5] = 0x01;
		}
	}

	if (st.sn[0]) {
		bw_strlcpy(sn, st.sn, 32);
	} else {
		if (!ptag_sn[0]) {
			uint8_t dummy[6];
			int dummy_ok = 0;
			read_ptag_identity(dummy, &dummy_ok, ptag_sn);
		}
		if (ptag_sn[0]) {
			bw_strlcpy(sn, ptag_sn, 32);
		} else {
			bw_strlcpy(sn, hw_is_hx5_fm1pro() ? "ZTE-HX5-FM1Pro" : "ZTE-G7615", 32);
		}
	}
}

static int parse_ec_hdr(const uint8_t *ec, uint64_t *ec_out, uint32_t *seq_out)
{
	uint32_t magic = be32_r(ec + 0);
	uint8_t ver = ec[4];
	uint32_t vid_off = be32_r(ec + 16);
	uint32_t data_off = be32_r(ec + 20);
	uint32_t crc = be32_r(ec + 60);

	if (magic != UBI_EC_MAGIC || ver != 1)
		return -1;
	if (vid_off != NAND_PAGE_SIZE || data_off != 2U * NAND_PAGE_SIZE)
		return -1;
	if (crc32_ubi_raw(0xffffffffU, ec, 60) != crc)
		return -1;

	if (ec_out)
		*ec_out = ((uint64_t)be32_r(ec + 8) << 32) | be32_r(ec + 12);
	if (seq_out)
		*seq_out = be32_r(ec + 24);
	return 0;
}

static int parse_vid_hdr(const uint8_t *vid, uint32_t *vol_id, uint32_t *lnum,
			 uint8_t *vol_type, uint8_t *copy_flag,
			 uint32_t *data_size, uint32_t *data_crc, uint64_t *sqnum)
{
	uint32_t magic = be32_r(vid + 0);
	uint8_t ver = vid[4];
	uint32_t crc = be32_r(vid + 60);

	if (magic != UBI_VID_MAGIC || ver != 1)
		return -1;
	if (crc32_ubi_raw(0xffffffffU, vid, 60) != crc)
		return -1;

	*vol_type = vid[5];
	*copy_flag = vid[6];
	*vol_id = be32_r(vid + 8);
	*lnum = be32_r(vid + 12);
	*data_size = be32_r(vid + 20);
	*data_crc = be32_r(vid + 32);
	*sqnum = ((uint64_t)be32_r(vid + 48) << 32) | be32_r(vid + 52);
	return 0;
}

static int find_kernel_vol_from_vtbl(const uint8_t *vtbl, uint32_t *vol_id_out)
{
	uint32_t i;
	for (i = 0; i < UBI_VTBL_RECS; i++) {
		const uint8_t *rec = vtbl + i * UBI_VTBL_REC_SZ;
		uint32_t crc = be32_r(rec + 168);
		uint32_t res_pebs = be32_r(rec + 0);
		uint16_t nlen = be16_r(rec + 14);
		if (crc32_ubi_raw(0xffffffffU, rec, 168) != crc)
			continue;
		if (res_pebs == 0 || nlen == 0 || nlen > 127)
			continue;
		if (nlen == 6 && bw_memcmp(rec + 16, "kernel", 6) == 0) {
			*vol_id_out = i;
			return 0;
		}
	}
	return -1;
}

/* ---------- Bad-block cache & 1612-block UBI scanner ---------- */
static uint8_t s_bad_inited;
static uint8_t s_bad_blk[UBI_PART_MAX_BLKS];

static uint16_t g_k_peb[UBI_PART_MAX_BLKS];
static uint64_t g_k_sq[UBI_PART_MAX_BLKS];

static uint32_t g_vid_vol[UBI_PART_MAX_BLKS];
static uint32_t g_vid_lnum[UBI_PART_MAX_BLKS];
static uint64_t g_vid_sq[UBI_PART_MAX_BLKS];

struct ubi_status_cache {
	int valid;
	int ubi_ready;
	int fw_ok;
	uint32_t bad_cnt;
	uint32_t kernel_bytes;
	uint32_t avg_ec;
	uint32_t active_seq;
};
static struct ubi_status_cache s_ubi_cache;

static int is_part_block_bad(uint32_t idx)
{
	if (!s_bad_inited) {
		uint32_t i;
		for (i = 0; i < g_ubi_nr_blks; i++)
			s_bad_blk[i] = nand_block_is_bad(g_ubi_start_blk + i) ? 1U : 0U;
		s_bad_inited = 1;
	}
	return s_bad_blk[idx] ? 1 : 0;
}

void ubi_invalidate_cache(void)
{
	s_ubi_cache.valid = 0;
	s_bad_inited = 0;	/* 布局变化后按新 g_ubi_* 重读坏块表 */
}

static int scan_ubi_kernel_fast(uint32_t *k_vol_out, uint32_t *k_lebs_out)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t i;
	uint16_t vtbl_peb[2] = { 0xffff, 0xffff };
	uint64_t vtbl_sq[2] = { 0, 0 };
	uint32_t k_vol = 0;
	int have_vtbl = 0;

	for (i = 0; i < g_ubi_nr_blks; i++) {
		g_k_peb[i] = 0xffff;
		g_k_sq[i] = 0;
		g_vid_vol[i] = 0xffffffffU;
	}

	/* Single-pass scan: read VID header (page 1) across all good blocks */
	for (i = 0; i < g_ubi_nr_blks; i++) {
		uint32_t blk = g_ubi_start_blk + i;
		uint32_t vid_vol = 0, lnum = 0, dsz = 0, dcrc = 0;
		uint8_t vtype = 0, cflag = 0;
		uint64_t sq = 0;

		if (is_part_block_bad(i))
			continue;
		if (nand_read_page(blk, 1, pg) != 0)
			continue;
		if (parse_vid_hdr(pg, &vid_vol, &lnum, &vtype, &cflag,
				  &dsz, &dcrc, &sq) != 0)
			continue;

		g_vid_vol[i] = vid_vol;
		g_vid_lnum[i] = lnum;
		g_vid_sq[i] = sq;

		if (vid_vol == UBI_LAYOUT_VOL_ID && lnum < 2) {
			if (vtbl_peb[lnum] == 0xffff || sq >= vtbl_sq[lnum]) {
				vtbl_peb[lnum] = (uint16_t)blk;
				vtbl_sq[lnum] = sq;
				have_vtbl = 1;
			}
		}
	}

	if (!have_vtbl)
		return -1;

	/* Read vtbl from LEB 0 or LEB 1 (fits in 11 pages: 128*172 = 22016 B) */
	{
		static uint8_t vtbl_buf[11 * NAND_PAGE_SIZE];
		int v_ok = 0;
		for (i = 0; i < 2; i++) {
			uint32_t p;
			if (vtbl_peb[i] == 0xffff)
				continue;
			v_ok = 1;
			for (p = 0; p < 11; p++) {
				if (nand_read_page(vtbl_peb[i], 2 + p,
						   vtbl_buf + p * NAND_PAGE_SIZE) != 0) {
					v_ok = 0;
					break;
				}
			}
			if (v_ok && find_kernel_vol_from_vtbl(vtbl_buf, &k_vol) == 0)
				break;
			v_ok = 0;
		}
		if (!v_ok)
			return -1;
	}

	/* Resolve k_vol PEB map entirely in memory from single-pass cache */
	{
		uint32_t max_lnum = 0;
		int any = 0;
		for (i = 0; i < g_ubi_nr_blks; i++) {
			uint32_t lnum;
			uint64_t sq;
			if (g_vid_vol[i] != k_vol)
				continue;
			lnum = g_vid_lnum[i];
			sq = g_vid_sq[i];
			if (lnum >= g_ubi_nr_blks)
				continue;
			if (g_k_peb[lnum] == 0xffff || sq >= g_k_sq[lnum]) {
				g_k_peb[lnum] = (uint16_t)(g_ubi_start_blk + i);
				g_k_sq[lnum] = sq;
				if (!any || lnum + 1 > max_lnum)
					max_lnum = lnum + 1;
				any = 1;
			}
		}
		if (!any)
			return -1;
		if (k_vol_out)
			*k_vol_out = k_vol;
		if (k_lebs_out)
			*k_lebs_out = max_lnum;
	}
	return 0;
}

static int verify_kernel_fit_header(uint32_t *kernel_bytes_out)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t k_vol = 0, k_lebs = 0, total_sz;

	if (kernel_bytes_out)
		*kernel_bytes_out = 0;
	if (scan_ubi_kernel_fast(&k_vol, &k_lebs) != 0)
		return -1;
	if (g_k_peb[0] == 0xffff)
		return -1;
	if (nand_read_page(g_k_peb[0], 2, pg) != 0)
		return -1;
	if (be32_r(pg) != FDT_MAGIC)
		return -1;
	total_sz = be32_r(pg + 4);
	if (total_sz < 64 || total_sz > FIT_MAX_SIZE)
		return -1;
	if ((total_sz + UBI_LEB_SIZE - 1U) / UBI_LEB_SIZE > k_lebs)
		return -1;
	if (kernel_bytes_out)
		*kernel_bytes_out = total_sz;
	return 0;
}

void ubi_get_status(int *ubi_ready, int *fw_ok, uint32_t *bad_cnt,
		    uint32_t *kernel_bytes, uint32_t *avg_ec)
{
	if (!s_ubi_cache.valid) {
		static uint8_t pg[NAND_PAGE_SIZE];
		static uint32_t ec_seq[UBI_PART_MAX_BLKS];
		static uint8_t ec_ok[UBI_PART_MAX_BLKS];
		uint32_t i, bad = 0, good = 0, front_good = 0, rear_good = 0;
		uint32_t ec_valid = 0;
		uint64_t ec_sum = 0;
		uint32_t cands[8];
		uint32_t cand_cnt[8];
		uint32_t ncand = 0, best_seq = 0, best_hits = 0;
		uint32_t front_match = 0, rear_match = 0;
		int ready = 0, f_ok = 0;
		uint32_t kbytes = 0;

		bw_memset(ec_ok, 0, sizeof(ec_ok));
		bw_memset(cands, 0, sizeof(cands));
		bw_memset(cand_cnt, 0, sizeof(cand_cnt));

		for (i = 0; i < g_ubi_nr_blks; i++) {
			uint32_t blk = g_ubi_start_blk + i;
			uint64_t ec_val = 0;
			uint32_t seq = 0;

			if (is_part_block_bad(i)) {
				bad++;
				continue;
			}
			good++;
			if (i < UBI_PART_FRONT_BLKS)
				front_good++;
			else
				rear_good++;

			if (nand_read_page(blk, 0, pg) != 0)
				continue;
			if (parse_ec_hdr(pg, &ec_val, &seq) != 0)
				continue;

			ec_ok[i] = 1U;
			ec_seq[i] = seq;
			ec_sum += ec_val;
			ec_valid++;

			{
				uint32_t c;
				int found = 0;
				for (c = 0; c < ncand; c++) {
					if (cands[c] == seq) {
						cand_cnt[c]++;
						found = 1;
						break;
					}
				}
				if (!found && ncand < 8U) {
					cands[ncand] = seq;
					cand_cnt[ncand] = 1U;
					ncand++;
				}
			}
		}

		for (i = 0; i < ncand; i++) {
			if (cand_cnt[i] > best_hits) {
				best_hits = cand_cnt[i];
				best_seq = cands[i];
			}
		}

		if (best_hits > 0 && best_seq != 0) {
			for (i = 0; i < g_ubi_nr_blks; i++) {
				if (!ec_ok[i] || ec_seq[i] != best_seq)
					continue;
				if (i < UBI_PART_FRONT_BLKS)
					front_match++;
				else
					rear_match++;
			}
			if (good >= g_ubi_min_good &&
			    front_good > 0 && rear_good > 0 &&
			    front_match + 1U >= front_good &&
			    rear_match + 1U >= rear_good &&
			    front_match + rear_match + 2U >= good) {
				ready = 1;
			}
		}

		if (ready && verify_kernel_fit_header(&kbytes) == 0)
			f_ok = 1;

		s_ubi_cache.ubi_ready = ready;
		s_ubi_cache.fw_ok = f_ok;
		s_ubi_cache.bad_cnt = bad;
		s_ubi_cache.kernel_bytes = kbytes;
		s_ubi_cache.avg_ec = ec_valid ? (uint32_t)(ec_sum / ec_valid) : 1U;
		s_ubi_cache.active_seq = ready ? best_seq : 0U;
		s_ubi_cache.valid = 1;
	}

	if (ubi_ready)
		*ubi_ready = s_ubi_cache.ubi_ready;
	if (fw_ok)
		*fw_ok = s_ubi_cache.fw_ok;
	if (bad_cnt)
		*bad_cnt = s_ubi_cache.bad_cnt;
	if (kernel_bytes)
		*kernel_bytes = s_ubi_cache.kernel_bytes;
	if (avg_ec)
		*avg_ec = s_ubi_cache.avg_ec;
}

int mtd8_check_ubi(uint32_t *bad_cnt, uint32_t *kernel_bytes, uint32_t *avg_ec)
{
	int ready = 0, f_ok = 0;
	ubi_get_status(&ready, &f_ok, bad_cnt, kernel_bytes, avg_ec);
	return (ready && f_ok) ? 0 : -1;
}

/* ---------- Runtime FIT & inner DTB patcher (for legacy 48M -> 201.5M) ---------- */
static inline uint32_t align4_u32(uint32_t v)
{
	return (v + 3U) & ~3U;
}

static int fdt_next_token(const uint8_t *dtb, uint32_t struct_end, uint32_t strings_off,
			  uint32_t strings_sz, uint32_t *pos_io, uint32_t *tok_out,
			  const char **str_out, uint32_t *prop_len_out, uint32_t *prop_val_off)
{
	uint32_t pos = *pos_io;
	uint32_t tok;

	if (pos + 4U > struct_end)
		return -1;
	tok = be32_r(dtb + pos);
	pos += 4U;
	*tok_out = tok;

	if (tok == FDT_BEGIN_NODE) {
		const char *name = (const char *)(dtb + pos);
		uint32_t max_len = struct_end - pos;
		uint32_t n = 0;
		while (n < max_len && name[n] != '\0')
			n++;
		if (n >= max_len)
			return -1;
		pos += align4_u32(n + 1U);
		if (pos > struct_end)
			return -1;
		*str_out = name;
	} else if (tok == FDT_PROP) {
		uint32_t plen, nameoff;
		if (pos + 8U > struct_end)
			return -1;
		plen = be32_r(dtb + pos);
		nameoff = be32_r(dtb + pos + 4U);
		pos += 8U;
		if (plen > struct_end - pos || align4_u32(plen) > struct_end - pos)
			return -1;
		if (nameoff >= strings_sz)
			return -1;
		*str_out = (const char *)(dtb + strings_off + nameoff);
		*prop_len_out = plen;
		*prop_val_off = pos;
		pos += align4_u32(plen);
	} else if (tok == FDT_END_NODE || tok == FDT_NOP || tok == FDT_END) {
		*str_out = NULL;
	} else {
		return -1;
	}

	*pos_io = pos;
	return 0;
}

static int is_legacy_merged_part(const char *name)
{
	return (bw_strcmp(name, "partition@6700000") == 0 ||
		bw_strcmp(name, "partition@9900000") == 0 ||
		bw_strcmp(name, "partition@cb00000") == 0);
}

static int patch_inner_dtb_large_ubi(uint8_t *dtb, uint32_t dtb_len)
{
	uint32_t totalsize, struct_off, strings_off, strings_sz, struct_sz, struct_end;
	uint32_t pos;
	int depth = 0, in_k2 = 0, k2_depth = -1;
	int in_del = 0, del_depth = -1;
	int modified = 0;

	if (dtb_len < 40U || be32_r(dtb) != FDT_MAGIC)
		return 0;
	totalsize = be32_r(dtb + 4U);
	struct_off = be32_r(dtb + 8U);
	strings_off = be32_r(dtb + 12U);
	strings_sz = be32_r(dtb + 32U);
	struct_sz = be32_r(dtb + 36U);

	if (totalsize > dtb_len || struct_off < 40U || struct_off > totalsize ||
	    struct_sz > totalsize - struct_off || strings_off > totalsize ||
	    strings_sz > totalsize - strings_off)
		return 0;

	struct_end = struct_off + struct_sz;
	pos = struct_off;

	while (pos < struct_end) {
		uint32_t tok_start = pos;
		uint32_t tok = 0, plen = 0, pval_off = 0;
		const char *sname = NULL;

		if (fdt_next_token(dtb, struct_end, strings_off, strings_sz,
				   &pos, &tok, &sname, &plen, &pval_off) != 0)
			break;
		if (tok == FDT_END)
			break;

		if (tok == FDT_BEGIN_NODE) {
			depth++;
			if (!in_del) {
				if (bw_strcmp(sname, "partition@3f00000") == 0) {
					in_k2 = 1;
					k2_depth = depth;
				} else if (is_legacy_merged_part(sname)) {
					in_del = 1;
					del_depth = depth;
				}
			}
		} else if (tok == FDT_PROP) {
			if (!in_del && in_k2 && depth == k2_depth &&
			    bw_strcmp(sname, "reg") == 0 && plen == 8U) {
				uint32_t p_addr = be32_r(dtb + pval_off);
				uint32_t p_size = be32_r(dtb + pval_off + 4U);
				if (p_addr == 0x03f00000U && p_size != 0x0c100000U) {
					be32_w(dtb + pval_off + 4U, 0x0c100000U);
					modified = 1;
				}
			}
		} else if (tok == FDT_END_NODE) {
			if (in_del && depth == del_depth) {
				uint32_t w;
				for (w = tok_start; w < pos; w += 4U)
					be32_w(dtb + w, FDT_NOP);
				in_del = 0;
				del_depth = -1;
				modified = 1;
				depth--;
				continue;
			}
			if (in_k2 && depth == k2_depth) {
				in_k2 = 0;
				k2_depth = -1;
			}
			if (depth > 0)
				depth--;
		}

		if (in_del) {
			uint32_t w;
			for (w = tok_start; w < pos; w += 4U)
				be32_w(dtb + w, FDT_NOP);
			modified = 1;
		}
	}

	return modified;
}

int patch_fit_fdt_large_ubi(uint8_t *fit, uint32_t fit_len)
{
	uint32_t totalsize, struct_off, strings_off, strings_sz, struct_sz, struct_end;
	uint32_t pos;
	int depth = 0, in_images = 0, in_img = 0, is_fdt = 0, in_hash = 0;
	uint32_t fdt_data_off = 0, fdt_data_len = 0;
	uint32_t crc_val_off = 0, sha1_val_off = 0;
	uint32_t cur_hash_val_off = 0, cur_hash_val_len = 0;
	int cur_hash_algo = 0; /* 1=crc32, 2=sha1 */
	int any_patched = 0;

	if (fit_len < 40U || be32_r(fit) != FDT_MAGIC)
		return 0;
	totalsize = be32_r(fit + 4U);
	struct_off = be32_r(fit + 8U);
	strings_off = be32_r(fit + 12U);
	strings_sz = be32_r(fit + 32U);
	struct_sz = be32_r(fit + 36U);

	if (totalsize > fit_len || struct_off < 40U || struct_off > totalsize ||
	    struct_sz > totalsize - struct_off || strings_off > totalsize ||
	    strings_sz > totalsize - strings_off)
		return 0;

	struct_end = struct_off + struct_sz;
	pos = struct_off;

	while (pos < struct_end) {
		uint32_t tok = 0, plen = 0, pval_off = 0;
		const char *sname = NULL;

		if (fdt_next_token(fit, struct_end, strings_off, strings_sz,
				   &pos, &tok, &sname, &plen, &pval_off) != 0)
			break;
		if (tok == FDT_END)
			break;

		if (tok == FDT_BEGIN_NODE) {
			depth++;
			if (depth == 2 && bw_strcmp(sname, "images") == 0) {
				in_images = 1;
			} else if (in_images && depth == 3) {
				in_img = 1;
				is_fdt = (bw_strncmp(sname, "fdt", 3) == 0) ? 1 : 0;
				fdt_data_off = 0;
				fdt_data_len = 0;
				crc_val_off = 0;
				sha1_val_off = 0;
			} else if (in_img && depth == 4 && bw_strncmp(sname, "hash", 4) == 0) {
				in_hash = 1;
				cur_hash_algo = 0;
				cur_hash_val_off = 0;
				cur_hash_val_len = 0;
			}
		} else if (tok == FDT_PROP) {
			if (in_img && depth == 3) {
				if (bw_strcmp(sname, "type") == 0 &&
				    plen >= 7U && bw_strcmp((const char *)(fit + pval_off), "flat_dt") == 0) {
					is_fdt = 1;
				} else if (bw_strcmp(sname, "data") == 0 && plen >= 40U) {
					fdt_data_off = pval_off;
					fdt_data_len = plen;
				}
			} else if (in_hash && depth == 4) {
				if (bw_strcmp(sname, "algo") == 0) {
					const char *a = (const char *)(fit + pval_off);
					if (plen >= 5U && bw_strcmp(a, "crc32") == 0)
						cur_hash_algo = 1;
					else if (plen >= 4U && bw_strcmp(a, "sha1") == 0)
						cur_hash_algo = 2;
				} else if (bw_strcmp(sname, "value") == 0) {
					cur_hash_val_off = pval_off;
					cur_hash_val_len = plen;
				}
			}
		} else if (tok == FDT_END_NODE) {
			if (in_hash && depth == 4) {
				if (cur_hash_algo == 1 && cur_hash_val_len == 4U)
					crc_val_off = cur_hash_val_off;
				else if (cur_hash_algo == 2 && cur_hash_val_len == 20U)
					sha1_val_off = cur_hash_val_off;
				in_hash = 0;
			} else if (in_img && depth == 3) {
				if (is_fdt && fdt_data_off != 0U && fdt_data_len >= 40U) {
					uint8_t *inner = fit + fdt_data_off;
					if (patch_inner_dtb_large_ubi(inner, fdt_data_len)) {
						if (crc_val_off) {
							uint32_t c = crc32_ieee(inner, fdt_data_len);
							be32_w(fit + crc_val_off, c);
						}
						if (sha1_val_off) {
							uint8_t digest[20];
							sha1_sum(inner, fdt_data_len, digest);
							bw_memcpy(fit + sha1_val_off, digest, 20U);
						}
						any_patched = 1;
					}
				}
				in_img = 0;
				is_fdt = 0;
			} else if (in_images && depth == 2) {
				in_images = 0;
			}
			if (depth > 0)
				depth--;
		}
	}

	return any_patched;
}

/* ---------- One-shot RAM boot (ZTE U-Boot 2016.01-rc3) -------------------
 * Static audit of the original mtd1 dumps. All builds share link base
 * 0x87fdf800 (file offset + base = link address) and the legacy 48-byte
 * cmd_tbl layout (+0 name, +8 maxargs/repeat, +0x10 cmd/do_bootm, +0x18 usage),
 * but the bootm table/handler addresses DIFFER per carrier build:
 *   file                              cmd_tbl     name        usage       do_bootm
 *   hx5-fm1pro原厂备份/mtd1_skip.bin    0x8806f500  0x8804e578  0x8804e580  0x88011ec0
 *   G7615_V2.0.6P2T3/mtd1.bin (移动)   0x8806ec00  0x8804e4a8  0x8804e4b0  0x88011e08
 *   G7615dianxin/mtd1.bin (电信)       0x8806a8e8  0x8804e5e0  0x8804e5e8  0x88011f48
 *   TELECOM2/mtd1_u-boot.bin          0x8806c008  0x8804e698  0x8804e6a0  0x88011ff0
 *   G7615联通/mtd1.bin (联通)          0x8806b880  0x8804e530  0x8804e538  0x88011e40
 * (TELECOM/mtd1.bin is byte-identical to the 电信 entry.)
 * HX5-FM1Pro is a rebadged G7615, so HX5 / 移动 / 电信 /
 * TELECOM2 all share bootweb-g7615.uImage --
 * the carrier cannot be told apart at build time. The runtime probe below
 * therefore tries every candidate: relocation offset is recovered from a
 * window around gd by requiring all three pointer fields plus both strings
 * to match one table entry. No address is trusted bare; an unknown U-Boot
 * build fails the gate and no jump happens (fail closed). */
struct ub_bootm_fp {
	uint32_t rec;		/* bootm cmd_tbl link address */
	uint32_t name;		/* "bootm" string link address */
	uint32_t usage;		/* usage string link address */
	uint32_t handler;	/* do_bootm link address */
	const char *label;
};
static const struct ub_bootm_fp ub_bootm_fp[] = {
	{ 0x8806f500UL, 0x8804e578UL, 0x8804e580UL, 0x88011ec0UL, "HX5-FM1Pro" },
	{ 0x8806ec00UL, 0x8804e4a8UL, 0x8804e4b0UL, 0x88011e08UL, "移动G7615" },
	{ 0x8806a8e8UL, 0x8804e5e0UL, 0x8804e5e8UL, 0x88011f48UL, "电信G7615" },
	{ 0x8806c008UL, 0x8804e698UL, 0x8804e6a0UL, 0x88011ff0UL, "TELECOM2" },
	{ 0x8806b880UL, 0x8804e530UL, 0x8804e538UL, 0x88011e40UL, "联通G7615" },
};
#define UB_FP_COUNT	(sizeof(ub_bootm_fp) / sizeof(ub_bootm_fp[0]))
#define UB_LINK_BASE		0x87fdf800UL
#define UB_NAME_TEXT		"bootm"
#define UB_USAGE_TEXT		"boot application image from memory"

#define FIT_MAX_IMAGES		12U

struct fit_img {
	char name[48];
	unsigned char type;	/* bit0 kernel, bit1 flat_dt, bit2 ramdisk */
	unsigned char data;
};

struct fit_audit {
	struct fit_img img[FIT_MAX_IMAGES];
	int nimg;
	char cfg_kernel[48], cfg_fdt[48], cfg_rd[48];
	int cur_cfg;
	int cfg_ok;		/* configs resolving kernel+fdt+ramdisk */
	int cfg_kf;		/* configs resolving kernel+fdt */
	int in_images, in_configs, cur_img;
};

static void fit_copy_name(char *dst, size_t cap, const uint8_t *src, uint32_t len)
{
	uint32_t i;
	if (len >= cap)
		len = (uint32_t)cap - 1U;
	for (i = 0U; i < len && src[i] != 0U; i++)
		dst[i] = (char)src[i];
	dst[i] = '\0';
}

static int fit_img_index(const struct fit_audit *a, const char *name)
{
	int i;
	if (!name || name[0] == '\0')
		return -1;
	for (i = 0; i < a->nimg; i++)
		if (bw_strcmp(a->img[i].name, name) == 0)
			return i;
	return -1;
}

static void fit_cfg_commit(struct fit_audit *a)
{
	int k, f, r;
	if (!a->cur_cfg)
		return;
	k = fit_img_index(a, a->cfg_kernel);
	f = fit_img_index(a, a->cfg_fdt);
	r = fit_img_index(a, a->cfg_rd);
	if (k >= 0 && f >= 0 &&
	    (a->img[k].type & 1U) && a->img[k].data &&
	    (a->img[f].type & 2U) && a->img[f].data) {
		a->cfg_kf++;
		if (r >= 0 && (a->img[r].type & 4U) && a->img[r].data)
			a->cfg_ok++;
	}
	a->cur_cfg = 0;
	a->cfg_kernel[0] = a->cfg_fdt[0] = a->cfg_rd[0] = '\0';
}

/* Fail-closed structural check: a bare FIT handed to do_bootm must carry a
 * kernel, a device tree and a usable configuration. Hashes/signatures are
 * NOT verified here (same policy as the existing FIT loader). */
int fit_validate_initramfs(const uint8_t *fit, size_t len, char *msg, size_t msg_sz)
{
	struct fit_audit a;
	uint32_t totalsize, struct_off, strings_off, strings_sz, struct_sz, struct_end, pos;
	int depth = 0, have_k = 0, have_f = 0, have_r = 0, i;

	bw_memset(&a, 0, sizeof(a));
	a.cur_img = -1;

	if (len < 40U || be32_r(fit) != FDT_MAGIC) {
		bsnprintf(msg, msg_sz, "不是 FIT 镜像（文件头不是 d0 0d fe ed）");
		return -1;
	}
	totalsize = be32_r(fit + 4U);
	struct_off = be32_r(fit + 8U);
	strings_off = be32_r(fit + 12U);
	strings_sz = be32_r(fit + 32U);
	struct_sz = be32_r(fit + 36U);
	if (totalsize < 40U || totalsize > len || struct_off < 40U ||
	    struct_off > totalsize || struct_sz > totalsize - struct_off ||
	    strings_off > totalsize || strings_sz > totalsize - strings_off) {
		bsnprintf(msg, msg_sz, "FIT 头部字段不合法");
		return -1;
	}

	struct_end = struct_off + struct_sz;
	pos = struct_off;
	while (pos < struct_end) {
		uint32_t tok = 0, plen = 0, pv = 0;
		const char *sname = NULL;

		if (fdt_next_token(fit, struct_end, strings_off, strings_sz,
				   &pos, &tok, &sname, &plen, &pv) != 0)
			break;
		if (tok == FDT_END)
			break;

		if (tok == FDT_BEGIN_NODE) {
			depth++;
			if (depth == 2 && bw_strcmp(sname, "images") == 0) {
				a.in_images = 1;
			} else if (depth == 2 && bw_strcmp(sname, "configurations") == 0) {
				a.in_configs = 1;
			} else if (depth == 3 && a.in_images) {
				struct fit_img *im;
				if (a.nimg >= (int)FIT_MAX_IMAGES - 1)
					break;
				im = &a.img[a.nimg++];
				fit_copy_name(im->name, sizeof(im->name),
					      (const uint8_t *)sname, (uint32_t)bw_strlen(sname));
				im->type = 0;
				im->data = 0;
				/* Some FITs omit the "type" property; infer from node name. */
				if (bw_strncmp(im->name, "kernel", 6) == 0)
					im->type |= 1U;
				else if (bw_strncmp(im->name, "fdt", 3) == 0)
					im->type |= 2U;
				else if (bw_strncmp(im->name, "ramdisk", 7) == 0 ||
					 bw_strncmp(im->name, "initrd", 6) == 0)
					im->type |= 4U;
				a.cur_img = a.nimg - 1;
			} else if (depth == 3 && a.in_configs) {
				a.cur_cfg = 1;
				a.cfg_kernel[0] = a.cfg_fdt[0] = a.cfg_rd[0] = '\0';
			}
		} else if (tok == FDT_PROP) {
			if (depth == 3 && a.in_images && a.cur_img >= 0) {
				struct fit_img *im = &a.img[a.cur_img];
				if (bw_strcmp(sname, "type") == 0) {
					const char *t = (const char *)(fit + pv);
					if (bw_strcmp(t, "kernel") == 0)
						im->type |= 1U;
					else if (bw_strcmp(t, "flat_dt") == 0)
						im->type |= 2U;
					else if (bw_strcmp(t, "ramdisk") == 0 ||
						 bw_strcmp(t, "initrd") == 0)
						im->type |= 4U;
				} else if (bw_strcmp(sname, "data") == 0 && plen > 0U) {
					im->data = 1;
				}
			} else if (depth == 3 && a.in_configs && a.cur_cfg) {
				if (bw_strcmp(sname, "kernel") == 0)
					fit_copy_name(a.cfg_kernel, sizeof(a.cfg_kernel), fit + pv, plen);
				else if (bw_strcmp(sname, "fdt") == 0)
					fit_copy_name(a.cfg_fdt, sizeof(a.cfg_fdt), fit + pv, plen);
				else if (bw_strcmp(sname, "ramdisk") == 0 ||
					 bw_strcmp(sname, "initrd") == 0)
					fit_copy_name(a.cfg_rd, sizeof(a.cfg_rd), fit + pv, plen);
			}
		} else if (tok == FDT_END_NODE) {
			if (depth == 3 && a.in_configs)
				fit_cfg_commit(&a);
			if (depth == 3 && a.in_images)
				a.cur_img = -1;
			if (depth == 2 && a.in_images)
				a.in_images = 0;
			if (depth == 2 && a.in_configs)
				a.in_configs = 0;
			if (depth > 0)
				depth--;
		}
	}

	for (i = 0; i < a.nimg; i++) {
		if ((a.img[i].type & 1U) && a.img[i].data)
			have_k = 1;
		if ((a.img[i].type & 2U) && a.img[i].data)
			have_f = 1;
		if ((a.img[i].type & 4U) && a.img[i].data)
			have_r = 1;
	}
	if (!have_k) {
		bsnprintf(msg, msg_sz, "FIT 内没有带数据的 kernel 镜像");
		return -1;
	}
	if (!have_f) {
		bsnprintf(msg, msg_sz, "FIT 内没有带数据的 device tree 镜像");
		return -1;
	}
	if (a.cfg_ok == 0 && !(a.cfg_kf > 0 && have_r)) {
		bsnprintf(msg, msg_sz, "FIT 配置未同时指定 kernel / fdt / ramdisk（不是可直接引导的 initramfs）");
		return -1;
	}
	return 0;
}

/* x18 holds U-Boot's gd throughout BootWeb: start.S saved it on entry and
 * the whole image is built with -ffixed-x18, so nothing here clobbers it. */
static uintptr_t bw_read_gd(void)
{
	uintptr_t gd;
	__asm__ volatile("mov %0, x18" : "=r"(gd));
	return gd;
}

static int bw_same_cstr(uintptr_t p, const char *text)
{
	uint32_t i;
	if (!p || p < 0x80000000UL)
		return 0;
	for (i = 0U; text[i] != '\0'; i++)
		if ((unsigned char)*(volatile uint8_t *)(p + i) != (unsigned char)text[i])
			return 0;
	return *(volatile uint8_t *)(p + i) == 0U;
}

/* Recover gd->reloc_off without assuming its struct offset: test every
 * aligned qword in a window around gd against each known bootm record.
 * All three pointer fields plus both strings must match ONE table entry;
 * the matching entry is returned so the caller uses its handler address. */
static int bw_find_uboot_reloc(uintptr_t gd, uint64_t *reloc_out,
			       const struct ub_bootm_fp **fp_out)
{
	uintptr_t p, start, end;
	uint32_t i;

	/* U-Boot may run at its link base (reloc_off=0) or relocated high in
	 * DRAM; accept both, the record fingerprint below is the real gate. */
	if (gd < 0x87000000UL || gd >= 0xa0000000UL)
		return -1;
	start = (gd - 0x200UL) & ~(uintptr_t)7UL;
	end = gd + 0x400UL;

	for (p = start; p <= end; p += 8U) {
		uint64_t v = *(volatile uint64_t *)p;
		uintptr_t rec;

		/* reloc_off can exceed 256 MiB (other ZTE boards measure ~0x17f00000),
		 * so allow up to 1 GiB; the pointer/string checks are the real gate. */
		if ((v & 3UL) != 0UL || v > 0x3fffffffUL)
			continue;
		for (i = 0U; i < UB_FP_COUNT; i++) {
			const struct ub_bootm_fp *fp = &ub_bootm_fp[i];
			rec = (uintptr_t)(fp->rec + v);
			if (rec < 0x87000000UL || rec >= 0xa0000000UL)
				continue;
			if (*(volatile uint64_t *)(rec + 0x00U) != (uint64_t)(uintptr_t)(fp->name + v))
				continue;
			if (*(volatile uint64_t *)(rec + 0x18U) != (uint64_t)(uintptr_t)(fp->usage + v))
				continue;
			if (*(volatile uint64_t *)(rec + 0x10U) != (uint64_t)(uintptr_t)(fp->handler + v))
				continue;
			if (!bw_same_cstr((uintptr_t)(fp->name + v), UB_NAME_TEXT))
				continue;
			if (!bw_same_cstr((uintptr_t)(fp->usage + v), UB_USAGE_TEXT))
				continue;
			*reloc_out = v;
			*fp_out = fp;
			return 0;
		}
	}
	return -1;
}

/* Generic fallback behind the fingerprint table: locate the "bootm" cmd_tbl
 * entry directly by scanning the U-Boot image window with the fixed 48-byte
 * legacy cmd_tbl layout (+0 name, +8 maxargs/repeatable, +0x10 cmd,
 * +0x18 usage). Works for any U-Boot 2016.01-rc3 build (new carrier builds
 * need no table entry); still fail-closed: only an entry whose name string
 * is exactly "bootm", whose usage string matches, and whose cmd pointer
 * lands inside the same image window (4-byte aligned) is accepted. */
static int bw_scan_bootm_entry(uintptr_t gd, uint64_t *reloc_out,
			       uintptr_t *rec_out, uintptr_t *handler_out)
{
	uintptr_t p, start, end;

	if (gd < 0x87000000UL || gd >= 0xa0000000UL)
		return -1;
	start = (gd - 0x200UL) & ~(uintptr_t)7UL;
	end = gd + 0x400UL;

	for (p = start; p <= end; p += 8U) {
		uint64_t v = *(volatile uint64_t *)p;
		uint32_t r;
		uintptr_t code_lo, code_hi, q;

		if ((v & 3UL) != 0UL || v > 0x3fffffffUL)
			continue;
		r = (uint32_t)v;
		code_lo = (uintptr_t)(UB_LINK_BASE + r);
		code_hi = code_lo + 0x400000UL;
		/* keep the scan inside DRAM and clear of the low kernel/BootWeb
		 * data zones; reading is harmless, this just avoids garbage hits */
		if (code_lo < 0x87000000UL || code_hi > 0xa0000000UL)
			continue;
		for (q = code_lo; q + 0x20UL <= code_hi; q += 8U) {
			uintptr_t nm = (uintptr_t)*(volatile uint64_t *)q;
			uintptr_t us, cmd;
			uint32_t maxargs, repeat;

			if (nm < code_lo || nm >= code_hi)
				continue;
			if (!bw_same_cstr(nm, UB_NAME_TEXT))
				continue;
			us = (uintptr_t)*(volatile uint64_t *)(q + 0x18U);
			if (us < code_lo || us >= code_hi)
				continue;
			if (!bw_same_cstr(us, UB_USAGE_TEXT))
				continue;
			maxargs = *(volatile uint32_t *)(q + 0x08U);
			repeat = *(volatile uint32_t *)(q + 0x0cU);
			if (maxargs == 0U || maxargs > 65535U || repeat > 1U)
				continue;
			cmd = (uintptr_t)*(volatile uint64_t *)(q + 0x10U);
			if (cmd < code_lo || cmd >= code_hi ||
			    (cmd & (uintptr_t)3UL) != 0UL)
				continue;
			*reloc_out = v;
			*rec_out = q;
			*handler_out = cmd;
			return 0;
		}
	}
	return -1;
}

static int uboot_bootm_fit_common(const uint8_t *fit, size_t fit_len,
				  char *msg, size_t msg_sz)
{
	uintptr_t gd, rec, handler;
	uint64_t reloc;
	const struct ub_bootm_fp *fp = NULL;
	const char *label;
	char addr_buf[24];
	char *argv[3];
	uint32_t code_lo, code_hi;

	gd = bw_read_gd();
	if (bw_find_uboot_reloc(gd, &reloc, &fp) == 0) {
		rec = (uintptr_t)(fp->rec + reloc);
		handler = (uintptr_t)*(volatile uint64_t *)(rec + 0x10U);
		label = fp->label;
	} else if (bw_scan_bootm_entry(gd, &reloc, &rec, &handler) == 0) {
		/* 未知构建（如新运营商版）: 直接按命令表结构扫描定位 bootm */
		label = "cmd_tbl-scan";
	} else {
		bsnprintf(msg, msg_sz, "U-Boot 指纹校验失败（非已知 2016.01-rc3 构建），已拒绝内存引导");
		return -1;
	}
	code_lo = (uint32_t)(UB_LINK_BASE + reloc);
	code_hi = code_lo + 0x400000U;
	if (handler < code_lo || handler >= code_hi || (handler & 3UL) != 0UL) {
		bsnprintf(msg, msg_sz, "do_bootm 入口不在已校验的 U-Boot 代码窗口内");
		return -1;
	}

	bsnprintf(addr_buf, sizeof(addr_buf), "%x", (unsigned)(uintptr_t)fit);
	argv[0] = (char *)UB_NAME_TEXT;
	argv[1] = addr_buf;
	argv[2] = (char *)0;

	bprintf("[BootWeb] RAM boot: %s bootm %s (gd=0x%x reloc=0x%x handler=0x%x)\n",
		label, addr_buf, (unsigned)gd, (unsigned)reloc, (unsigned)handler);
	dcache_clean_range(fit, (fit_len + 4095U) & ~4095U);
	__asm__ volatile("dsb sy; isb" ::: "memory");

	/* int do_bootm(cmd_tbl *cmdtp, int flag, int argc, char *const argv[]).
	 * The trampoline reloads x18=gd and does not return on a successful jump. */
	bw_call_uboot(handler, rec, 0U, 2U, (uintptr_t)argv, gd);

	bsnprintf(msg, msg_sz, "bootm 已返回，镜像未被接受；请用串口查看原因");
	return -1;
}

int bootweb_boot_ram_fit(const uint8_t *fit, size_t fit_len, char *msg, size_t msg_sz)
{
	char err[160];

	if (fit_validate_initramfs(fit, fit_len, err, sizeof(err)) != 0) {
		bsnprintf(msg, msg_sz, "%s", err);
		return -1;
	}
	return uboot_bootm_fit_common(fit, fit_len, msg, msg_sz);
}

int bootweb_boot_installed_fit(const uint8_t *fit, size_t fit_len,
			       char *msg, size_t msg_sz)
{
	uint32_t total;

	if (!fit || fit_len < 64U || be32_r(fit) != FDT_MAGIC ||
	    fit_len > FIT_MAX_SIZE) {
		bsnprintf(msg, msg_sz, "已安装内核镜像头无效，无法 bootm");
		return -1;
	}
	total = be32_r(fit + 4);
	if (total < 64U || total > fit_len || total > FIT_MAX_SIZE) {
		bsnprintf(msg, msg_sz, "已安装内核 FIT 大小无效（%u）", total);
		return -1;
	}
	return uboot_bootm_fit_common(fit, total, msg, msg_sz);
}

int mtd8_load_fit_to_ram(uintptr_t dst_addr, uint32_t *out_size)
{
	uint8_t *dst = (uint8_t *)dst_addr;
	uint32_t k_vol = 0, k_lebs = 0, need_lebs, lnum;
	uint32_t total_sz = 0, copied = 0;

	if (scan_ubi_kernel_fast(&k_vol, &k_lebs) != 0) {
		bprintf("[BootWeb] No valid UBI kernel found\n");
		return -1;
	}
	if (g_k_peb[0] == 0xffff)
		return -1;

	/* Read first LEB page 2 to inspect FIT header */
	if (nand_read_page(g_k_peb[0], 2, dst) != 0)
		return -1;
	if (be32_r(dst) != FDT_MAGIC) {
		bprintf("[BootWeb] Invalid FIT magic in kernel vol: 0x%08x\n",
			be32_r(dst));
		return -1;
	}
	total_sz = be32_r(dst + 4);
	if (total_sz < 64 || total_sz > FIT_MAX_SIZE) {
		bprintf("[BootWeb] Invalid FIT size: %u\n", total_sz);
		return -1;
	}
	need_lebs = (total_sz + UBI_LEB_SIZE - 1U) / UBI_LEB_SIZE;
	if (need_lebs > k_lebs) {
		bprintf("[BootWeb] Truncated kernel vol (%u < %u LEBs)\n",
			k_lebs, need_lebs);
		return -1;
	}

	for (lnum = 0; lnum < need_lebs; lnum++) {
		uint32_t blk = g_k_peb[lnum];
		uint32_t p;
		if (blk == 0xffff) {
			bprintf("[BootWeb] Missing LEB %u in kernel vol\n", lnum);
			return -1;
		}
		for (p = 2; p < NAND_PAGES_PER_BLK && copied < total_sz; p++) {
			if (nand_read_page(blk, p, dst + copied) != 0)
				return -1;
			copied += NAND_PAGE_SIZE;
		}
	}

	if (patch_fit_fdt_large_ubi(dst, total_sz)) {
		bprintf("[BootWeb] Patched legacy kernel FIT FDT for unified 193 MiB UBI\n");
	}

	dcache_clean_range(dst, (total_sz + 4095U) & ~4095U);
	if (out_size)
		*out_size = total_sz;
	return 0;
}

/* Boot fallback: a kernel+UBI combo package leaves a bare FIT at the very
 * start of kernel1 (mtd7), written skipnand-style (page 0 of first good block,
 * sequential good blocks). Load it to dst the same way it was written.
 * Only trusted after a strict FIT header check: magic + sane totalsize. */
int kernel1_load_fit_to_ram(uintptr_t dst_addr, uint32_t *out_size)
{
	uint8_t *dst = (uint8_t *)dst_addr;
	uint32_t end = g_kern_start_blk + g_kern_nr_blks;
	uint32_t blk = g_kern_start_blk;
	uint32_t total_sz, copied = 0, cur_page = 1;

	while (blk < end && nand_block_is_bad(blk))
		blk++;
	if (blk >= end)
		return -1;
	if (nand_read_page(blk, 0, dst) != 0)
		return -1;
	if (be32_r(dst) != FDT_MAGIC)
		return -1;
	total_sz = be32_r(dst + 4);
	if (total_sz < 64 || total_sz > FIT_MAX_SIZE)
		return -1;

	copied = NAND_PAGE_SIZE;
	while (copied < total_sz) {
		if (cur_page >= NAND_PAGES_PER_BLK) {
			cur_page = 0;
			do {
				blk++;
			} while (blk < end && nand_block_is_bad(blk));
			if (blk >= end)
				return -1;
		}
		if (nand_read_page(blk, cur_page, dst + copied) != 0)
			return -1;
		copied += NAND_PAGE_SIZE;
		cur_page++;
	}

	if (patch_fit_fdt_large_ubi(dst, total_sz)) {
		bprintf("[BootWeb] Patched kernel1 FIT FDT for unified UBI layout\n");
	}

	dcache_clean_range(dst, (total_sz + 4095U) & ~4095U);
	if (out_size)
		*out_size = total_sz;
	return 0;
}

/* ---------- Flashing engine (rebuild UBI, factory-ubi.bin & sysupgrade.bin) ---------- */
static void build_clean_ec_page(uint8_t *pg, uint64_t ec, uint32_t img_seq)
{
	uint32_t crc;
	bw_memset(pg, 0xff, NAND_PAGE_SIZE);
	bw_memset(pg, 0, 64);
	be32_w(pg + 0, UBI_EC_MAGIC);
	pg[4] = 1;
	be32_w(pg + 8, (uint32_t)(ec >> 32));
	be32_w(pg + 12, (uint32_t)ec);
	be32_w(pg + 16, NAND_PAGE_SIZE);
	be32_w(pg + 20, 2U * NAND_PAGE_SIZE);
	be32_w(pg + 24, img_seq);
	crc = crc32_ubi_raw(0xffffffffU, pg, 60);
	be32_w(pg + 60, crc);
}

static void build_vid_page(uint8_t *pg, uint32_t vol_id, uint32_t lnum)
{
	uint32_t crc;
	bw_memset(pg, 0xff, NAND_PAGE_SIZE);
	bw_memset(pg, 0, 64);
	be32_w(pg + 0, UBI_VID_MAGIC);
	pg[4] = 1;
	pg[5] = UBI_VID_DYNAMIC;
	pg[7] = (vol_id == UBI_LAYOUT_VOL_ID) ? 5U : 0U;
	be32_w(pg + 8, vol_id);
	be32_w(pg + 12, lnum);
	crc = crc32_ubi_raw(0xffffffffU, pg, 60);
	be32_w(pg + 60, crc);
}

static void build_vtbl_rec(uint8_t *rec, uint32_t res_pebs, const char *name, uint8_t flags)
{
	uint32_t nlen = name ? (uint32_t)bw_strlen(name) : 0;
	uint32_t crc;
	bw_memset(rec, 0, UBI_VTBL_REC_SZ);
	if (nlen > 0) {
		be32_w(rec + 0, res_pebs);
		be32_w(rec + 4, 1);
		rec[12] = UBI_VID_DYNAMIC;
		rec[14] = (uint8_t)(nlen >> 8);
		rec[15] = (uint8_t)nlen;
		bw_memcpy(rec + 16, name, nlen);
		rec[144] = flags;
	}
	crc = crc32_ubi_raw(0xffffffffU, rec, 168);
	be32_w(rec + 168, crc);
}

static int parse_octal(const uint8_t *p, size_t n, uint64_t *val_out)
{
	size_t i = 0;
	uint64_t v = 0;
	while (i < n && (p[i] == ' ' || p[i] == '\0'))
		i++;
	while (i < n && p[i] >= '0' && p[i] <= '7') {
		v = (v << 3) | (uint64_t)(p[i] - '0');
		i++;
	}
	*val_out = v;
	return 0;
}

/* sysupgrade tar members are identified by CONTENT magic, not by file name
 * (real packages use names like openwrt-xxx-itb / root.ubi / root):
 *   d00dfeed      -> kernel FIT
 *   "hsqs"        -> SquashFS rootfs
 *   UBI#          -> prebuilt UBI rootfs image
 *   0x27051956    -> uImage kernel (rejected later: boot chain is FIT-only) */
struct sysupgrade_parts {
	const uint8_t *kern;		size_t kern_len;	/* FIT */
	const uint8_t *root_squash;	size_t squash_len;
	const uint8_t *root_ubi;	size_t ubi_len;
	int uimage_seen;
};

static int sysupgrade_scan(const uint8_t *tar, size_t tar_len,
			   struct sysupgrade_parts *pt,
			   char *msg_buf, size_t msg_sz)
{
	size_t pos = 0;
	uint32_t i;

	bw_memset(pt, 0, sizeof(*pt));
	while (pos + 512 <= tar_len) {
		const uint8_t *hdr = tar + pos;
		uint64_t fsz = 0;
		const uint8_t *data;
		size_t adv;
		int all_zero = 1;

		for (i = 0; i < 512; i++) {
			if (hdr[i] != 0) {
				all_zero = 0;
				break;
			}
		}
		if (all_zero)
			break;
		if (bw_memcmp(hdr + 257, "ustar", 5) != 0) {
			bsnprintf(msg_buf, msg_sz, "sysupgrade 固件格式无效");
			return -1;
		}
		parse_octal(hdr + 124, 12, &fsz);
		pos += 512;
		if (fsz > tar_len - pos) {
			bsnprintf(msg_buf, msg_sz, "sysupgrade 固件包不完整");
			return -1;
		}
		if (hdr[156] == '0' || hdr[156] == '\0') {
			data = tar + pos;
			if (fsz >= 40 && be32_r(data) == FDT_MAGIC) {
				if (pt->kern) {
					bsnprintf(msg_buf, msg_sz, "固件包里有多个内核成员");
					return -1;
				}
				pt->kern = data;
				pt->kern_len = (size_t)fsz;
			} else if (fsz >= 4096 && be32_r(data) == UBI_EC_MAGIC &&
				   (fsz % NAND_BLOCK_SIZE) == 0) {
				if (pt->root_ubi) {
					bsnprintf(msg_buf, msg_sz, "固件包里有多个 UBI 成员");
					return -1;
				}
				pt->root_ubi = data;
				pt->ubi_len = (size_t)fsz;
			} else if (fsz >= 4096 && bw_memcmp(data, "hsqs", 4) == 0) {
				if (pt->root_squash) {
					bsnprintf(msg_buf, msg_sz, "固件包里有多个 rootfs 成员");
					return -1;
				}
				pt->root_squash = data;
				pt->squash_len = (size_t)fsz;
			} else if (fsz >= 4096 && be32_r(data) == 0x27051956U) {
				pt->uimage_seen = 1;
			}
			/* other members (e.g. sysupgrade meta) are ignored */
		}
		adv = ((size_t)fsz + 511U) & ~511U;
		pos += adv;
	}
	return 0;
}

/* Synthesize a UBI image from sysupgrade members.
 * with_kernel=1 (legacy kernel-in-UBI): layout + kernel + rootfs LEBs and
 *   vtbl volumes kernel(0)/rootfs(1)/rootfs_data(2).
 * with_kernel=0 (FIT+UBI, kernel written raw to its own partition): layout
 *   + rootfs LEBs only; vtbl rootfs(0)/rootfs_data(1, autoresize). */
static int build_ubi_from_parts(const uint8_t *kern_ptr, size_t kern_len,
				const uint8_t *root_ptr, size_t root_len,
				int with_kernel, int with_rdata,
				uint8_t *out_ubi, size_t *out_len,
				char *msg_buf, size_t msg_sz)
{
	uint32_t k_pebs, r_pebs, total_pebs, peb_idx = 0, i;
	uint32_t img_seq = UBI_DEFAULT_SEQ;
	uint32_t root_id = with_kernel ? 1U : 0U;
	uint32_t data_id = with_kernel ? 2U : 1U;

	if (with_kernel)
		with_rdata = 1;

	k_pebs = with_kernel
		? (uint32_t)((kern_len + UBI_LEB_SIZE - 1U) / UBI_LEB_SIZE) : 0U;
	r_pebs = (uint32_t)((root_len + UBI_LEB_SIZE - 1U) / UBI_LEB_SIZE);
	total_pebs = 2U + k_pebs + r_pebs;
	if ((size_t)total_pebs * NAND_BLOCK_SIZE > SYNTH_UBI_MAX_SIZE) {
		bsnprintf(msg_buf, msg_sz, "合成 UBI 体积超出内存缓存限制");
		return -1;
	}

	/* Build vtbl payload once */
	static uint8_t vtbl_data[UBI_VTBL_RECS * UBI_VTBL_REC_SZ];
	for (i = 0; i < UBI_VTBL_RECS; i++)
		build_vtbl_rec(vtbl_data + i * UBI_VTBL_REC_SZ, 0, NULL, 0);
	if (with_kernel)
		build_vtbl_rec(vtbl_data + 0 * UBI_VTBL_REC_SZ, k_pebs, "kernel", 0x00);
	build_vtbl_rec(vtbl_data + root_id * UBI_VTBL_REC_SZ, r_pebs, "rootfs", 0x00);
	if (with_rdata)
		build_vtbl_rec(vtbl_data + data_id * UBI_VTBL_REC_SZ, 9U,
			       "rootfs_data", UBI_VTBL_AUTORESIZE);

	/* PEB 0..1: layout volume */
	for (i = 0; i < 2; i++) {
		uint8_t *peb = out_ubi + (size_t)peb_idx * NAND_BLOCK_SIZE;
		bw_memset(peb, 0xff, NAND_BLOCK_SIZE);
		build_clean_ec_page(peb, 0, img_seq);
		build_vid_page(peb + NAND_PAGE_SIZE, UBI_LAYOUT_VOL_ID, i);
		bw_memcpy(peb + 2U * NAND_PAGE_SIZE, vtbl_data, sizeof(vtbl_data));
		peb_idx++;
	}

	/* kernel LEBs (legacy kernel-in-UBI form only) */
	if (with_kernel) {
		for (i = 0; i < k_pebs; i++) {
			uint8_t *peb = out_ubi + (size_t)peb_idx * NAND_BLOCK_SIZE;
			size_t off = (size_t)i * UBI_LEB_SIZE;
			size_t cp = kern_len - off;
			if (cp > UBI_LEB_SIZE)
				cp = UBI_LEB_SIZE;
			bw_memset(peb, 0xff, NAND_BLOCK_SIZE);
			build_clean_ec_page(peb, 0, img_seq);
			build_vid_page(peb + NAND_PAGE_SIZE, 0U, i);
			bw_memcpy(peb + 2U * NAND_PAGE_SIZE, kern_ptr + off, cp);
			peb_idx++;
		}
	}

	/* rootfs LEBs */
	for (i = 0; i < r_pebs; i++) {
		uint8_t *peb = out_ubi + (size_t)peb_idx * NAND_BLOCK_SIZE;
		size_t off = (size_t)i * UBI_LEB_SIZE;
		size_t cp = root_len - off;
		if (cp > UBI_LEB_SIZE)
			cp = UBI_LEB_SIZE;
		bw_memset(peb, 0xff, NAND_BLOCK_SIZE);
		build_clean_ec_page(peb, 0, img_seq);
		build_vid_page(peb + NAND_PAGE_SIZE, root_id, i);
		bw_memcpy(peb + 2U * NAND_PAGE_SIZE, root_ptr + off, cp);
		peb_idx++;
	}

	*out_len = (size_t)total_pebs * NAND_BLOCK_SIZE;
	bprintf("[BootWeb] Synthesized UBI from sysupgrade: kernel=%uB(%u), rootfs=%uB(%u), total=%u PEBs (rawFIT=%d, rdata_vol=%d)\n",
		(unsigned)kern_len, k_pebs, (unsigned)root_len, r_pebs, total_pebs,
		with_kernel ? 0 : 1, with_rdata);
	return 0;
}

static int is_page_all_ff(const uint8_t *pg)
{
	uint32_t i;
	for (i = 0; i < NAND_PAGE_SIZE; i += 4) {
		if (le32_r(pg + i) != 0xffffffffU)
			return 0;
	}
	return 1;
}


/* ---- 独立 rootfs_data 分区 (rootfs 单卷 linux,ubi 双 UBI 布局) ----
 * 仅用于 rootfs 与 rootfs_data 分属两个 MTD 分区的情况; 两者在同一个
 * UBI 分区内(单分区或连续两分区合并)时由 ubi_fit_squash_reuse_write
 * (reuse=1: 重写 rootfs 卷 + 仅清空 rootfs_data 已映射 PEB) 或整区重建
 * (reuse=0: 合成含空 rootfs_data 卷的新 UBI) 处理, 本函数直接返回.
 * rootfs 只含单卷 SquashFS(只读 ubiblock), overlay 在独立 rootfs_data
 * 分区自己的 UBI (ubi1:rootfs_data). do_format=0 只检查是否已有有效 UBI
 * 卷表+rootfs_data 卷.
 * do_format=1 (reuse 即界面“利用之前 UBI 卷”勾选):
 *  - reuse=1 且已有有效 UBI+rootfs_data 卷: 参考 350h clear_overlay 语义,
 *    只把 rootfs_data 卷已映射的 PEB 擦除并写回干净 EC 头(沿 image_seq、
 *    EC+1、不带 VID) 交回 UBI 空闲池; layout 卷/卷表/其它卷/空闲块不动,
 *    卷表 reserved_pebs 不变, 内核下次开机发现空动态卷会重建空 UBIFS;
 *  - reuse=0 或分区无有效 UBI: 整区擦除重建, 前两个好块写 layout 卷
 *    (卷表含 rootfs_data autoresize 动态卷), 其余好块擦成 0xFF.
 * 返回 0 成功 / -1 失败; 探测模式返回 1(有有效 UBI) 或 0. */
static uint8_t s_rdata_blk[NAND_BLOCK_SIZE];

/* 在 [start, start+n) 的 UBI 分区内扫描 layout 卷卷表, 找 CRC 合法且
 * 类型为动态的 rootfs_data 卷: 返回 vol_id / layout image_seq.
 * 1=找到 0=无有效 UBI 卷表或无 rootfs_data 卷. */
static int rdata_scan_vol(uint32_t start, uint32_t n,
			  uint32_t *data_id, uint32_t *img_seq)
{
	uint8_t *blk = s_rdata_blk;
	uint32_t lay_peb[2] = { 0xffffffffU, 0xffffffffU };
	uint64_t lay_sq[2] = { 0, 0 };
	uint32_t i, p, r;

	for (i = 0; i < n; i++) {
		uint32_t b = start + i, vvol = 0, lnum = 0, dsz = 0, dcrc = 0;
		uint8_t vtype = 0, cflag = 0;
		uint64_t sq = 0;

		if (nand_block_is_bad(b))
			continue;
		if (nand_read_page(b, 1, blk) != 0)
			continue;
		if (parse_vid_hdr(blk, &vvol, &lnum, &vtype, &cflag,
				  &dsz, &dcrc, &sq) != 0)
			continue;
		if (vvol == UBI_LAYOUT_VOL_ID && lnum < 2U &&
		    (lay_peb[lnum] == 0xffffffffU || sq >= lay_sq[lnum])) {
			lay_peb[lnum] = b;
			lay_sq[lnum] = sq;
		}
	}
	for (i = 0; i < 2U; i++) {
		uint32_t b = lay_peb[i];
		uint64_t ec;

		if (b == 0xffffffffU)
			continue;
		for (p = 0; p < 13U; p++) {
			if (nand_read_page(b, p, blk + p * NAND_PAGE_SIZE) != 0)
				break;
		}
		if (p < 13U || be32_r(blk) != UBI_EC_MAGIC ||
		    be32_r(blk + NAND_PAGE_SIZE) != UBI_VID_MAGIC)
			continue;
		for (r = 0; r < UBI_VTBL_RECS; r++) {
			const uint8_t *rec = blk + 2U * NAND_PAGE_SIZE + r * UBI_VTBL_REC_SZ;

			if (be32_r(rec) != 0U && be16_r(rec + 14) == 11U &&
			    crc32_ubi_raw(0xffffffffU, rec, 168) == be32_r(rec + 168) &&
			    bw_memcmp(rec + 16, "rootfs_data", 11) == 0 &&
			    rec[12] == UBI_VID_DYNAMIC &&
			    parse_ec_hdr(blk, &ec, img_seq) == 0) {
				*data_id = r;
				return 1;
			}
		}
	}
	return 0;
}

/* 只清 rootfs_data 卷已映射 PEB: 按 VID vol_id 匹配, 擦除后写回干净 EC
 * 头(沿 image_seq、EC+1、不带 VID) 交回 UBI 空闲池; layout/卷表/其它卷/
 * 空闲块不动. 返回 0 成功(释放块数写 *freed_out) / -1 出错. */
static int rdata_wipe_mapped(uint32_t start, uint32_t n, uint32_t data_id,
			     uint32_t img_seq, uint32_t *freed_out,
			     char *msg_buf, size_t msg_sz)
{
	uint8_t *blk = s_rdata_blk;
	uint32_t i, freed = 0;

	for (i = 0; i < n; i++) {
		uint32_t b = start + i, vvol = 0, lnum = 0, dsz = 0, dcrc = 0;
		uint8_t vtype = 0, cflag = 0;
		uint64_t sq = 0, ec = 1ULL;

		if (nand_block_is_bad(b))
			continue;
		if (nand_read_page(b, 1, blk) != 0)
			continue;
		if (parse_vid_hdr(blk, &vvol, &lnum, &vtype, &cflag,
				  &dsz, &dcrc, &sq) != 0 || vvol != data_id)
			continue;
		if (nand_read_page(b, 0, blk) == 0 &&
		    parse_ec_hdr(blk, &ec, NULL) == 0)
			ec += 1ULL;
		if (nand_erase_block(b) != 0) {
			bsnprintf(msg_buf, msg_sz,
				  "清空 overlay 失败：擦除块 %u 出错", b);
			return -1;
		}
		build_clean_ec_page(blk, ec, img_seq);
		if (nand_write_page(b, 0, blk) != 0) {
			bsnprintf(msg_buf, msg_sz,
				  "清空 overlay 失败：写 EC 块 %u 出错", b);
			return -1;
		}
		freed++;
	}
	if (freed_out)
		*freed_out = freed;
	return 0;
}

static int rdata_part_ensure(int do_format, int reuse, char *msg_buf, size_t msg_sz)
{
	uint8_t *blk = s_rdata_blk;
	uint32_t start = s_dtb_rdata_start_blk, n = s_dtb_rdata_nr_blks;
	uint32_t i, p, lay = 0, data_id = 0, img_seq = UBI_DEFAULT_SEQ;
	uint32_t freed = 0;
	uint8_t *vt = blk + 2U * NAND_PAGE_SIZE;

	s_dtb_rdata_note[0] = '\0';
	if (!s_dtb_rdata_ded)
		return 1;
	if (start >= NAND_TOTAL_BLOCKS || n < 2U || n > NAND_TOTAL_BLOCKS - start)
		goto bad;

	if (rdata_scan_vol(start, n, &data_id, &img_seq)) {
		if (!do_format)
			return 1;
		if (reuse) {
			if (rdata_wipe_mapped(start, n, data_id, img_seq,
					      &freed, msg_buf, msg_sz) != 0)
				return -1;
			bsnprintf(s_dtb_rdata_note, sizeof(s_dtb_rdata_note),
				  "；rootfs_data 独立分区已清空 overlay（释放 %u 块，保留 UBI 卷）",
				  freed);
			return 0;
		}
	} else if (!do_format) {
		return 0;
	}

	if (n < 16U)
		goto bad;
	for (i = 0; i < UBI_VTBL_RECS; i++)
		build_vtbl_rec(vt + i * UBI_VTBL_REC_SZ, 0, NULL, 0);
	build_vtbl_rec(vt, 9U, "rootfs_data", UBI_VTBL_AUTORESIZE);
	for (i = 0; i < n; i++) {
		uint32_t b = start + i;

		if (nand_block_is_bad(b))
			continue;
		if (nand_erase_block(b) != 0)
			goto bad;
		if (lay < 2U) {
			bw_memset(blk, 0xff, 2U * NAND_PAGE_SIZE);
			build_clean_ec_page(blk, 1, UBI_DEFAULT_SEQ);
			build_vid_page(blk + NAND_PAGE_SIZE, UBI_LAYOUT_VOL_ID, lay);
			for (p = 0; p < 13U; p++) {
				if (nand_write_page(b, p, blk + p * NAND_PAGE_SIZE) != 0)
					goto bad;
			}
			lay++;
		}
	}
	if (lay < 2U)
		goto bad;
	bw_memcpy(s_dtb_rdata_note, "；rootfs_data 独立分区已整区擦除并新建空 rootfs_data 卷",
		  sizeof("；rootfs_data 独立分区已整区擦除并新建空 rootfs_data 卷"));
	return 0;
bad:
	if (!do_format)
		return 0;
	if (msg_buf && msg_sz)
		bsnprintf(msg_buf, msg_sz, "建立 rootfs_data UBI 失败");
	return -1;
}

int ubi_rebuild_partition(char *msg_buf, size_t msg_sz)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t i, good = 0, formatted = 0;

	bprintf("[BootWeb] Rebuilding unified UBI (%u blocks)...\n", g_ubi_nr_blks);

	for (i = 0; i < g_ubi_nr_blks; i++) {
		uint32_t blk = g_ubi_start_blk + i;
		uint64_t old_ec = 0, new_ec = 1ULL;

		if (is_part_block_bad(i))
			continue;
		good++;

		if (nand_read_page(blk, 0, pg) == 0 && parse_ec_hdr(pg, &old_ec, NULL) == 0)
			new_ec = old_ec + 1ULL;

		if (nand_erase_block(blk) != 0) {
			ubi_invalidate_cache();
			bsnprintf(msg_buf, msg_sz, "重建 UBI 失败：擦除物理块 %u 出错", blk);
			return -1;
		}
		build_clean_ec_page(pg, new_ec, UBI_DEFAULT_SEQ);
		if (nand_write_page(blk, 0, pg) != 0) {
			ubi_invalidate_cache();
			bsnprintf(msg_buf, msg_sz, "重建 UBI 失败：写入头部 %u 出错", blk);
			return -1;
		}
		if (nand_read_page(blk, 0, pg) != 0 || be32_r(pg) != UBI_EC_MAGIC) {
			ubi_invalidate_cache();
			bsnprintf(msg_buf, msg_sz, "重建 UBI 失败：回读校验 %u 出错", blk);
			return -1;
		}
		formatted++;
		if ((formatted % 32U) == 0U)
			led_set(GPIO_LED_WAN, (formatted >> 5) & 1U);
		if ((formatted % 128U) == 0U || i + 1U == g_ubi_nr_blks)
			bprintf("[BootWeb] UBI rebuild progress: %u / %u blocks\n",
				i + 1U, g_ubi_nr_blks);
	}
	led_set(GPIO_LED_WAN, 1);

	if (good < g_ubi_min_good) {
		ubi_invalidate_cache();
		bsnprintf(msg_buf, msg_sz, "可用闪存好块不足 (%u < %u)", good, g_ubi_min_good);
		return -1;
	}

	{
		struct zxbw_state st;

		zxbw_load_state(&st);
		st.mode = ZXBW_MODE_OWRT;
		st.reserved0 |= ZXBW_FLAG_UBI_REBUILT;
		zxbw_save_state(&st);
	}

	ubi_invalidate_cache();
	bsnprintf(msg_buf, msg_sz, "重建 UBI 完成，请继续选择固件上传刷机");
	return 0;
}

/* ---------- 利用已有 UBI 卷：FIT+SquashFS 两卷布局就地更新 ----------
 * 新固件（FIT 内核裸写独立 kernel 分区 + SquashFS 合成 UBI）的卷表恒为
 *   rootfs(0, reserved = root_lebs) + rootfs_data(1, autoresize)
 * （内核 attach 时 autoresize 会把 rootfs_data 的 reserved_pebs 改写为
 *  剩余空间，所以只校验它仍是 autoresize 卷，不锁定其预留块数。）
 * 勾选“利用之前 UBI 卷”时扫描现有 UBI 区：卷表符合（仅上述两卷，现有
 * rootfs 卷映射块数 >= 新 rootfs LEB 数）才就地更新——只擦写旧 rootfs /
 * rootfs_data 映射过的 PEB：重写 rootfs 卷全部 LEB、rootfs_data 映射块
 * 擦成干净空闲块；layout 卷、空闲块、坏块、未知卷块都不动。
 * 任何检查不过返回 1，由调用方回退 flash_raw_ubi_to_part 全量重建。 */
struct ubi_fit_reuse_ctx {
	uint32_t root_pebs;	/* 现有 rootfs(0) 卷映射 PEB 数 */
	uint32_t data_pebs;	/* 现有 rootfs_data(1) 卷映射 PEB 数 */
	uint32_t root_res;	/* 卷表 rootfs(0) reserved_pebs */
	uint32_t data_res;	/* 卷表 rootfs_data(1) reserved_pebs */
	uint64_t max_sq;	/* 声明 UBI 区间内最大 VID sqnum */
	uint32_t image_seq;	/* layout 卷 PEB 的 image_seq */
	uint32_t ubi_start;	/* 被核对的 UBI 区起点块 (DTS 声明) */
	uint32_t ubi_blks;	/* 被核对的 UBI 区块数 (DTS 声明) */
};

static uint16_t s_reuse_root_blks[UBI_PART_MAX_BLKS];
static uint16_t s_reuse_data_blks[UBI_PART_MAX_BLKS];

/* 复用判定：以固件 DTS 声明的 UBI 区间 [ubi_start_blk, ubi_start_blk+
 * ubi_blks) 为准，直接读取 NAND 核对现存 UBI 是否与之相符：
 *   - 区间首个好块页 0 必须是有效 UBI EC 头（现存 UBI 起点 == DTS 声明起点）；
 *   - 卷表恰为 rootfs(0)+rootfs_data(1, autoresize)，且 rootfs reserved
 *     与固件 rootfs 所需 LEB 数完全相等（卷表与 DTS/新固件布局相符）；
 *   - 卷表预留与现有映射不超出 DTS 声明区间，rootfs 映射完整；
 *   - DTS 区间之后不得仍接着现存 UBI 块（现存 UBI 范围不得大于声明区间）。
 * 返回 1=相符可复用；0=不符(why 给原因)。只读不写 flash。 */
static int ubi_fit_reuse_check(struct ubi_fit_reuse_ctx *cx,
			       uint32_t ubi_start_blk, uint32_t ubi_blks,
			       uint32_t root_lebs, char *why, size_t why_sz)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	static uint8_t vtbl_buf[11 * NAND_PAGE_SIZE];
	static uint8_t exp0[UBI_VTBL_REC_SZ], exp1[UBI_VTBL_REC_SZ];
	uint16_t lay_peb[2] = { 0xffff, 0xffff };
	uint64_t lay_sq[2] = { 0, 0 };
	int vtbl_read = 0, ok0 = 0, ok1 = 0, used = 0, first_ok = 0;
	uint32_t i, good = 0, res0 = 0, res1 = 0;

	bw_memset(cx, 0, sizeof(*cx));
	cx->ubi_start = ubi_start_blk;
	cx->ubi_blks = ubi_blks;
	why[0] = 0;
	if (root_lebs == 0) {
		bsnprintf(why, why_sz, "新 rootfs 为空");
		return 0;
	}
	if (ubi_blks == 0 || ubi_blks > UBI_PART_MAX_BLKS ||
	    ubi_start_blk >= NAND_TOTAL_BLOCKS ||
	    ubi_blks > NAND_TOTAL_BLOCKS - ubi_start_blk) {
		bsnprintf(why, why_sz, "固件 DTS 声明的 UBI 区无效（@%u+%u 块）",
			  ubi_start_blk, ubi_blks);
		return 0;
	}
	if ((uint64_t)root_lebs + 2U > ubi_blks) {
		bsnprintf(why, why_sz, "固件 rootfs %u 块超出 DTS 声明 UBI 区 %u 块",
			  root_lebs, ubi_blks);
		return 0;
	}

	for (i = 0; i < ubi_blks; i++) {
		uint32_t blk = ubi_start_blk + i;
		uint32_t vid_vol = 0, lnum = 0, dsz = 0, dcrc = 0;
		uint8_t vtype = 0, cflag = 0;
		uint64_t sq = 0;

		if (nand_block_is_bad(blk))
			continue;
		good++;
		if (!first_ok) {
			uint64_t ec0 = 0;
			uint32_t seq0 = 0;

			first_ok = 1;
			if (nand_read_page(blk, 0, pg) != 0 ||
			    parse_ec_hdr(pg, &ec0, &seq0) != 0) {
				bsnprintf(why, why_sz,
					  "NAND 上块 %u 起不是有效 UBI 镜像（现存 UBI 起点与固件 DTS 声明位置不符）",
					  ubi_start_blk);
				return 0;
			}
		}
		if (nand_read_page(blk, 1, pg) != 0)
			continue;
		if (parse_vid_hdr(pg, &vid_vol, &lnum, &vtype, &cflag,
				  &dsz, &dcrc, &sq) != 0)
			continue;	/* 无有效 VID：空闲/未映射块，不动 */
		if (sq > cx->max_sq)
			cx->max_sq = sq;
		if (vid_vol == UBI_LAYOUT_VOL_ID && lnum < 2) {
			if (lay_peb[lnum] == 0xffff || sq >= lay_sq[lnum]) {
				lay_peb[lnum] = (uint16_t)blk;
				lay_sq[lnum] = sq;
			}
		} else if (vid_vol == 0U) {
			if (cx->root_pebs < UBI_PART_MAX_BLKS)
				s_reuse_root_blks[cx->root_pebs] = (uint16_t)blk;
			cx->root_pebs++;
		} else if (vid_vol == 1U) {
			if (cx->data_pebs < UBI_PART_MAX_BLKS)
				s_reuse_data_blks[cx->data_pebs] = (uint16_t)blk;
			cx->data_pebs++;
		}
		/* 其它卷块（fastmap 等）：保留不动 */
	}
	if (!first_ok) {
		bsnprintf(why, why_sz, "固件 DTS 声明的 UBI 区 %u 块全为坏块",
			  ubi_blks);
		return 0;
	}
	if (good < root_lebs + 2U) {
		bsnprintf(why, why_sz,
			  "DTS 声明 UBI 区内好块不足（%u < rootfs %u + 布局 2 块）",
			  good, root_lebs);
		return 0;
	}

	if (lay_peb[0] == 0xffff && lay_peb[1] == 0xffff) {
		bsnprintf(why, why_sz, "未找到 UBI 布局卷（未格式化或卷表丢失）");
		return 0;
	}
	{
		uint16_t tryb[2];
		uint32_t nt = 0;

		/* 与 UBI attach 一致：两个布局副本优先取 sqnum 较新的 */
		if (lay_peb[0] != 0xffff && lay_peb[1] != 0xffff &&
		    lay_sq[1] > lay_sq[0]) {
			tryb[nt++] = lay_peb[1];
			tryb[nt++] = lay_peb[0];
		} else {
			if (lay_peb[0] != 0xffff)
				tryb[nt++] = lay_peb[0];
			if (lay_peb[1] != 0xffff)
				tryb[nt++] = lay_peb[1];
		}
		for (i = 0; i < nt && !vtbl_read; i++) {
			uint32_t p;
			int ok = 1;

			for (p = 0; p < 11; p++) {
				if (nand_read_page(tryb[i], 2 + p,
						   vtbl_buf + p * NAND_PAGE_SIZE) != 0) {
					ok = 0;
					break;
				}
			}
			if (ok)
				vtbl_read = 1;
		}
	}
	if (!vtbl_read) {
		bsnprintf(why, why_sz, "UBI 卷表读取失败");
		return 0;
	}

	build_vtbl_rec(exp0, root_lebs, "rootfs", 0x00);
	build_vtbl_rec(exp1, 1U, "rootfs_data", UBI_VTBL_AUTORESIZE);
	for (i = 0; i < UBI_VTBL_RECS; i++) {
		const uint8_t *rec = vtbl_buf + i * UBI_VTBL_REC_SZ;
		uint32_t res = be32_r(rec);
		uint16_t nlen = be16_r(rec + 14);
		int crc_ok = (crc32_ubi_raw(0xffffffffU, rec, 168) ==
			      be32_r(rec + 168));

		if (crc_ok && res == 0 && nlen == 0)
			continue;	/* 空记录 */
		if (!crc_ok) {
			if (res != 0 || nlen != 0) {
				bsnprintf(why, why_sz,
					  "卷表记录 %u 损坏，无法确认卷结构", i);
				return 0;
			}
			continue;
		}
		used++;
		if (i == 0) {
			/* 卷 0 全部字段（含 reserved_pebs）必须与新 rootfs
			 * 卷记录一致：卷表即固件 DTS/新布局的卷表。 */
			if (bw_memcmp(rec + 4, exp0 + 4, 164) == 0) {
				res0 = res;
				if (res == root_lebs)
					ok0 = 1;
				else
					bsnprintf(why, why_sz,
						  "现有 rootfs 卷预留 %u 块 ≠ 固件 rootfs 需要 %u 块（卷表不符）",
						  res, root_lebs);
			} else {
				bsnprintf(why, why_sz,
					  "卷 0 不是 rootfs 卷记录");
			}
		} else if (i == 1) {
			/* 忽略 reserved_pebs(0..3)、flags(144，autoresize 位
			 * 可能已被内核清除) 与 crc(168..171)：其余字段必须
			 * 为 rootfs_data 卷，且 flags 只允许 autoresize 位。 */
			if (bw_memcmp(rec + 4, exp1 + 4, 140) == 0 &&
			    (rec[144] & (uint8_t)~UBI_VTBL_AUTORESIZE) == 0) {
				ok1 = 1;
				res1 = res;
			} else {
				bsnprintf(why, why_sz, "卷 1 不是 rootfs_data");
			}
		} else {
			bsnprintf(why, why_sz, "卷表含额外卷 %u（不是两卷布局）", i);
			return 0;
		}
	}
	if (used != 2 || !ok0 || !ok1) {
		if (!why[0])
			bsnprintf(why, why_sz,
				  "现有卷表不是 rootfs+rootfs_data 两卷布局");
		return 0;
	}
	if ((uint64_t)res0 + res1 + 2U > ubi_blks) {
		bsnprintf(why, why_sz,
			  "现有卷表预留 %u+%u 块超出 DTS 声明 UBI 区 %u 块（现存 UBI 范围不符）",
			  res0, res1, ubi_blks);
		return 0;
	}
	if (cx->root_pebs != root_lebs) {
		bsnprintf(why, why_sz,
			  "现有 rootfs 卷映射块 %u ≠ 卷表预留 %u（UBI 不完整）",
			  cx->root_pebs, root_lebs);
		return 0;
	}
	if (cx->data_pebs > UBI_PART_MAX_BLKS) {
		bsnprintf(why, why_sz, "现有 rootfs_data 映射块数异常");
		return 0;
	}
	/* 现存 UBI 不得延伸出 DTS 声明区间 */
	if (ubi_start_blk + ubi_blks < NAND_TOTAL_BLOCKS) {
		uint32_t nb = ubi_start_blk + ubi_blks;
		uint64_t ec = 0;
		uint32_t seq = 0;

		if (!nand_block_is_bad(nb) && nand_read_page(nb, 0, pg) == 0 &&
		    parse_ec_hdr(pg, &ec, &seq) == 0) {
			bsnprintf(why, why_sz,
				  "NAND 上 UBI 跨出 DTS 声明区间（块 %u 之后仍有 UBI 块）",
				  nb);
			return 0;
		}
	}
	{
		uint32_t b = (lay_peb[0] != 0xffff &&
			      (lay_peb[1] == 0xffff || lay_sq[0] >= lay_sq[1]))
			     ? lay_peb[0] : lay_peb[1];
		uint64_t ec = 0;
		uint32_t seq = 0;

		if (nand_read_page(b, 0, pg) != 0 ||
		    parse_ec_hdr(pg, &ec, &seq) != 0) {
			bsnprintf(why, why_sz, "布局卷 EC 头无效");
			return 0;
		}
		cx->image_seq = seq;
	}
	return 1;
}

/* 只读探测：按固件 DTS 声明的 UBI 区间核对 NAND 上现存 UBI 是否符合新
 * 合成两卷布局（供上传检测/前端勾选）。返回 1=符合可复用，0=不符合
 * （why_buf 给原因）。 */
int ubi_fit_squash_reuse_probe(uint32_t root_lebs, uint32_t ubi_start_blk,
			       uint32_t ubi_blks, uint32_t *rootfs_res,
			       char *why_buf, size_t why_sz)
{
	struct ubi_fit_reuse_ctx cx;
	char why[128];

	why[0] = 0;
	if (why_buf && why_sz)
		why_buf[0] = 0;
	if (ubi_fit_reuse_check(&cx, ubi_start_blk, ubi_blks, root_lebs,
				why, sizeof(why)) != 1) {
		if (why_buf && why_sz)
			bsnprintf(why_buf, why_sz, "%s",
				  why[0] ? why : "未知原因");
		return 0;
	}
	if (rootfs_res)
		*rootfs_res = root_lebs;
	return 1;
}

static int reuse_wipe_block(uint32_t blk, uint32_t image_seq,
			    char *msg_buf, size_t msg_sz)
{
	static uint8_t pg[NAND_PAGE_SIZE], pg0[NAND_PAGE_SIZE];
	uint64_t ec = 1;

	if (nand_read_page(blk, 0, pg0) == 0 &&
	    parse_ec_hdr(pg0, &ec, NULL) == 0)
		ec += 1ULL;
	if (nand_erase_block(blk) != 0) {
		ubi_invalidate_cache();
		bsnprintf(msg_buf, msg_sz, "就地更新失败：擦除块 %u 出错", blk);
		return -1;
	}
	build_clean_ec_page(pg, ec, image_seq);
	if (nand_write_page(blk, 0, pg) != 0) {
		ubi_invalidate_cache();
		bsnprintf(msg_buf, msg_sz, "就地更新失败：写空闲 EC 块 %u 出错", blk);
		return -1;
	}
	return 0;
}

/* 就地更新：按固件 DTS 声明的 UBI 区间核对 NAND 上现存 UBI 相符时，
 * 重写 rootfs 卷并清空 rootfs_data 映射块。
 * 返回 0=完成；1=现存 UBI 与 DTS 声明不符(调用方回退全量重建)；-1=写入出错 */
int ubi_fit_squash_reuse_write(const uint8_t *root, size_t root_len,
			       uint32_t ubi_start_blk, uint32_t ubi_blks,
			       char *msg_buf, size_t msg_sz)
{
	static uint8_t pg[NAND_PAGE_SIZE], pg0[NAND_PAGE_SIZE];
	struct ubi_fit_reuse_ctx cx;
	char why[128];
	uint32_t root_lebs, i;
	uint64_t next_sq;

	if (root_len == 0) {
		bsnprintf(msg_buf, msg_sz, "新 rootfs 为空");
		return 1;
	}
	root_lebs = (uint32_t)((root_len + UBI_LEB_SIZE - 1U) / UBI_LEB_SIZE);
	if (ubi_fit_reuse_check(&cx, ubi_start_blk, ubi_blks, root_lebs,
				why, sizeof(why)) != 1) {
		bsnprintf(msg_buf, msg_sz, "现有 UBI 与固件 DTS 布局不符：%s",
			  why[0] ? why : "未知原因");
		return 1;
	}

	next_sq = cx.max_sq ? cx.max_sq + 1ULL : 1ULL;
	bprintf("[BootWeb] In-place UBI update: rootfs %u LEBs on %u mapped PEBs, "
		"clear rootfs_data %u PEBs, seq=0x%08x, sq from %llu (of %u PEBs)\n",
		root_lebs, cx.root_pebs, cx.data_pebs, cx.image_seq,
		(unsigned long long)next_sq, ubi_blks);

	/* 1) 在现有 rootfs 映射块上重写新 rootfs 卷 (vol 0) 各 LEB */
	for (i = 0; i < root_lebs; i++) {
		uint32_t blk = s_reuse_root_blks[i];
		size_t off = (size_t)i * UBI_LEB_SIZE;
		size_t cp = root_len - off;
		uint32_t np, dp;
		uint64_t ec = 1;

		if (cp > UBI_LEB_SIZE)
			cp = UBI_LEB_SIZE;
		np = (uint32_t)((cp + NAND_PAGE_SIZE - 1U) / NAND_PAGE_SIZE);

		if (nand_read_page(blk, 0, pg0) == 0 &&
		    parse_ec_hdr(pg0, &ec, NULL) == 0)
			ec += 1ULL;
		if (nand_erase_block(blk) != 0) {
			ubi_invalidate_cache();
			bsnprintf(msg_buf, msg_sz, "就地更新失败：擦除 rootfs 块 %u 出错", blk);
			return -1;
		}
		build_clean_ec_page(pg, ec, cx.image_seq);
		if (nand_write_page(blk, 0, pg) != 0) {
			ubi_invalidate_cache();
			bsnprintf(msg_buf, msg_sz, "就地更新失败：写 rootfs EC 块 %u 出错", blk);
			return -1;
		}
		build_vid_page(pg, 0U, i);
		be32_w(pg + 48, (uint32_t)(next_sq >> 32));
		be32_w(pg + 52, (uint32_t)(next_sq & 0xffffffffU));
		next_sq++;
		/* VID 头 CRC 覆盖 sqnum(48..55)，改写 sqnum 后必须重算 */
		be32_w(pg + 60, crc32_ubi_raw(0xffffffffU, pg, 60));
		if (nand_write_page(blk, 1, pg) != 0) {
			ubi_invalidate_cache();
			bsnprintf(msg_buf, msg_sz, "就地更新失败：写 rootfs VID 块 %u 出错", blk);
			return -1;
		}
		for (dp = 0; dp < np; dp++) {
			if (nand_write_page(blk, 2 + dp,
					    root + off + (size_t)dp * NAND_PAGE_SIZE) != 0) {
				ubi_invalidate_cache();
				bsnprintf(msg_buf, msg_sz, "就地更新失败：写 rootfs 数据块 %u 出错", blk);
				return -1;
			}
		}
		if ((i & 15U) == 15U)
			led_set(GPIO_LED_WAN, (i >> 4) & 1U);
	}
	/* 2) 多余的旧 rootfs 映射块（重复副本）擦成空闲块 */
	for (i = root_lebs; i < cx.root_pebs; i++) {
		if (reuse_wipe_block(s_reuse_root_blks[i], cx.image_seq,
				     msg_buf, msg_sz) != 0)
			return -1;
	}
	/* 3) rootfs_data(vol 1) 映射块清空成空闲块，内核下次挂载重建空 overlay */
	for (i = 0; i < cx.data_pebs; i++) {
		if (reuse_wipe_block(s_reuse_data_blks[i], cx.image_seq,
				     msg_buf, msg_sz) != 0)
			return -1;
	}
	led_set(GPIO_LED_WAN, 1);

	{
		struct zxbw_state st;

		zxbw_load_state(&st);
		st.mode = ZXBW_MODE_OWRT;
		st.reserved0 |= ZXBW_FLAG_UBI_REBUILT;
		zxbw_save_state(&st);
	}
	ubi_invalidate_cache();
	bsnprintf(msg_buf, msg_sz,
		  "已利用已有 UBI 卷就地更新：重写 rootfs %u 块（%u KiB），rootfs_data 仅清空 overlay %u 块（保留 UBI 卷表，整区 %u 块未重建）",
		  root_lebs, (unsigned)(root_len / 1024U),
		  cx.data_pebs, ubi_blks);
	return 0;
}

/* ---------- 清空配置（clear overlay / factoryreset 等价） ----------
 * 只把 rootfs_data 卷已映射的 LEB 擦成空闲块：擦除后写一个干净 EC 头
 * （沿用 image_seq、EC 计数 +1，不带 VID），交回 UBI 空闲池。kernel、
 * rootfs、layout 卷表、fastmap 与本就空闲的 PEB 一个都不碰，卷表也不重写。
 * 卷记录 reserved_pebs 保持不变，内核下次读写挂载发现空动态卷会重建 UBIFS，
 * 等价于系统里的 factoryreset —— 只擦 overlay 实际用过的几十块，不重建
 * 整个 UBI 区。与 350 的 bw_sg350h_clear_overlay 同一套语义。
 * 目标分区: 若 env 记录了独立 rootfs_data UBI 分区 (dstart/dlen, 刷入
 * 双 UBI 布局时由 zxbw_record_kernel_recipe 写入) 则清该分区; 否则清
 * 统一 UBI 写区 (g_ubi_start_blk/+g_ubi_nr_blks) 内的 rootfs_data 卷. */
static int rdata_env_part(uint32_t *start, uint32_t *n)
{
	char val[24];
	uint32_t s = 0, l = 0;
	uint64_t ks, ke, us, ue;

	if (zxbw_env_get("dstart", val, sizeof(val)) != 0 ||
	    parse_hex_u32(val, &s) != 0 ||
	    zxbw_env_get("dlen", val, sizeof(val)) != 0 ||
	    parse_hex_u32(val, &l) != 0 ||
	    s == 0U || l == 0U ||
	    (s % NAND_BLOCK_SIZE) != 0U || (l % NAND_BLOCK_SIZE) != 0U ||
	    s < FLASH_WRITE_FLOOR_OFF ||
	    (uint64_t)s + l > (uint64_t)NAND_TOTAL_BLOCKS * NAND_BLOCK_SIZE)
		return 0;
	ks = (uint64_t)g_kern_start_blk * NAND_BLOCK_SIZE;
	ke = ks + (uint64_t)g_kern_nr_blks * NAND_BLOCK_SIZE;
	us = (uint64_t)g_ubi_start_blk * NAND_BLOCK_SIZE;
	ue = us + (uint64_t)g_ubi_nr_blks * NAND_BLOCK_SIZE;
	if ((s < ke && ks < (uint64_t)s + l) ||
	    (s < ue && us < (uint64_t)s + l))
		return 0;
	*start = s / NAND_BLOCK_SIZE;
	*n = l / NAND_BLOCK_SIZE;
	if (*n < 2U || *n > UBI_PART_MAX_BLKS)
		return 0;
	return 1;
}

int ubi_clear_overlay(uint32_t *freed, char *msg_buf, size_t msg_sz)
{
	uint32_t start = g_ubi_start_blk, n = g_ubi_nr_blks;
	uint32_t data_id = 0U, img_seq = UBI_DEFAULT_SEQ, freed_cnt = 0U;
	int have;

	if (freed)
		*freed = 0;
	(void)rdata_env_part(&start, &n);
	have = rdata_scan_vol(start, n, &data_id, &img_seq);
	if (!have && start + n < NAND_TOTAL_BLOCKS) {
		/* env 未记录 dstart/dlen 的旧双 UBI 安装: rootfs_data UBI 分区
		 * 紧跟在 rootfs UBI 区之后 (到 flash 末尾之间) */
		uint32_t fs = start + n, fn = NAND_TOTAL_BLOCKS - fs;

		if (fn >= 2U && fn <= UBI_PART_MAX_BLKS &&
		    rdata_scan_vol(fs, fn, &data_id, &img_seq)) {
			start = fs;
			n = fn;
			have = 1;
		}
	}
	if (!have) {
		bsnprintf(msg_buf, msg_sz,
			  "UBI 卷表没有 rootfs_data 卷：不是 OpenWrt 系统，拒绝清空");
		return -1;
	}
	if (rdata_wipe_mapped(start, n, data_id, img_seq, &freed_cnt,
			      msg_buf, msg_sz) != 0)
		return -1;
	/* 本函数从不写卷表，复扫确认它仍完整可读，避免误报成功。 */
	if (!rdata_scan_vol(start, n, &data_id, &img_seq)) {
		bsnprintf(msg_buf, msg_sz, "清空 overlay 后卷表读取失败，请检查设备");
		return -1;
	}
	led_set(GPIO_LED_WAN, 1);
	ubi_invalidate_cache();
	bprintf("[BootWeb] Clear overlay: freed %u rootfs_data PEBs (vol_id %u)\n",
		freed_cnt, data_id);
	bsnprintf(msg_buf, msg_sz,
		  "已清空 overlay：释放 %u 个块；配置恢复默认，重启后由内核重建空 overlay",
		  freed_cnt);
	if (freed)
		*freed = freed_cnt;
	return 0;
}

static int flash_raw_ubi_to_part(const uint8_t *ubi, size_t ubi_len,
				 char *msg_buf, size_t msg_sz)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	static uint8_t pg1[NAND_PAGE_SIZE];
	static uint64_t old_ec[UBI_PART_MAX_BLKS];
	static uint32_t old_seq_arr[UBI_PART_MAX_BLKS];
	static uint8_t ec_valid_arr[UBI_PART_MAX_BLKS];
	uint32_t i, good_blks = 0, need_pebs;
	uint32_t target_seq, wrote_peb = 0;

	if (ubi_len < 2U * NAND_BLOCK_SIZE || (ubi_len % NAND_BLOCK_SIZE) != 0) {
		bsnprintf(msg_buf, msg_sz, "无效的 UBI 镜像大小 (%u)", (unsigned)ubi_len);
		return -1;
	}
	if (be32_r(ubi) != UBI_EC_MAGIC) {
		bsnprintf(msg_buf, msg_sz, "缺少 UBI# 文件头标识");
		return -1;
	}

	target_seq = s_ubi_cache.active_seq ? s_ubi_cache.active_seq : UBI_DEFAULT_SEQ;
	need_pebs = (uint32_t)(ubi_len / NAND_BLOCK_SIZE);

	for (i = 0; i < g_ubi_nr_blks; i++) {
		uint32_t blk = g_ubi_start_blk + i;
		uint64_t ec = 0;
		uint32_t seq = 0;

		old_ec[i] = 1;
		old_seq_arr[i] = 0;
		ec_valid_arr[i] = 0;
		if (is_part_block_bad(i))
			continue;
		good_blks++;
		if (nand_read_page(blk, 0, pg) == 0 && parse_ec_hdr(pg, &ec, &seq) == 0) {
			old_ec[i] = ec + 1ULL;
			old_seq_arr[i] = seq;
			ec_valid_arr[i] = 1;
		}
	}

	if (need_pebs + 16U > good_blks) {
		bsnprintf(msg_buf, msg_sz, "可用好块不足 (%u < %u)",
			  good_blks, need_pebs + 16U);
		return -1;
	}

	bprintf("[BootWeb] Flashing %u UBI PEBs (seq=0x%08x, %u good / %u bad blocks)...\n",
		need_pebs, target_seq, good_blks, g_ubi_nr_blks - good_blks);

	for (i = 0; i < g_ubi_nr_blks; i++) {
		uint32_t blk = g_ubi_start_blk + i;
		uint64_t ec = old_ec[i];

		if (is_part_block_bad(i))
			continue;

		if (wrote_peb < need_pebs) {
			const uint8_t *peb_src = ubi + (size_t)wrote_peb * NAND_BLOCK_SIZE;
			uint32_t p;

			if (nand_erase_block(blk) != 0) {
				ubi_invalidate_cache();
				bsnprintf(msg_buf, msg_sz, "擦除物理块 %u 失败", blk);
				return -1;
			}

			build_clean_ec_page(pg, ec, target_seq);
			if (nand_write_page(blk, 0, pg) != 0) {
				ubi_invalidate_cache();
				bsnprintf(msg_buf, msg_sz, "写入 EC 头失败 (%u)", blk);
				return -1;
			}
			for (p = 1; p < NAND_PAGES_PER_BLK; p++) {
				const uint8_t *src_pg = peb_src + p * NAND_PAGE_SIZE;
				if (is_page_all_ff(src_pg))
					continue;
				if (nand_write_page(blk, p, src_pg) != 0) {
					ubi_invalidate_cache();
					bsnprintf(msg_buf, msg_sz, "写入数据失败 (%u:%u)", blk, p);
					return -1;
				}
			}
			if (nand_read_page(blk, 0, pg) != 0 || be32_r(pg) != UBI_EC_MAGIC) {
				ubi_invalidate_cache();
				bsnprintf(msg_buf, msg_sz, "回读校验失败 (%u)", blk);
				return -1;
			}
			wrote_peb++;
			if ((wrote_peb % 16U) == 0 || wrote_peb == need_pebs)
				bprintf("[BootWeb] Flash progress: %u / %u PEBs\n",
					wrote_peb, need_pebs);
		} else {
			/* Fast skip if tail block is already a clean empty PEB with matching seq */
			if (ec_valid_arr[i] && old_seq_arr[i] == target_seq &&
			    nand_read_page(blk, 1, pg1) == 0 && is_page_all_ff(pg1))
				continue;

			if (nand_erase_block(blk) != 0) {
				ubi_invalidate_cache();
				bsnprintf(msg_buf, msg_sz, "清理剩余块 %u 失败", blk);
				return -1;
			}
			build_clean_ec_page(pg, ec, target_seq);
			if (nand_write_page(blk, 0, pg) != 0) {
				ubi_invalidate_cache();
				bsnprintf(msg_buf, msg_sz, "写入空闲 EC 头失败 (%u)", blk);
				return -1;
			}
		}

		led_set(GPIO_LED_WAN, (i & 1U) ? 1 : 0);
	}
	led_set(GPIO_LED_WAN, 1);

	{
		struct zxbw_state st;

		/* 只记录系统状态; 引导方式由调用方按 kernel 读法/用户选择设置
		 * (FIT+UBI 的裸 FIT 在内核分区, 不再关闭自定义 o 链预读). */
		zxbw_load_state(&st);
		st.mode = ZXBW_MODE_OWRT;
		st.reserved0 |= ZXBW_FLAG_UBI_REBUILT;
		zxbw_save_state(&st);
	}

	ubi_invalidate_cache();
	bsnprintf(msg_buf, msg_sz, "固件写入并校验完成");
	return 0;
}

/* kernel+UBI combo: split a package into its raw kernel (FIT) and UBI
 * parts. Kernel is erased+written into kernel1 (mtd7, blocks 184..503) with
 * the restore window unlocked; UBI is written to the unified area unchanged.
 * Boot order (main.c) prefers the UBI kernel volume, then falls back to the
 * bare FIT in kernel1, then OEM. */
static int write_verified_good_blocks(uint32_t start_blk, uint32_t nr_blks,
				      const uint8_t *img, uint32_t write_bytes,
				      const char *tag, char *msg_buf, size_t msg_sz);

/* Erase kernel1 (mtd7) entirely and write a bare FIT kernel over the good
 * blocks. Requires the restore unlock window; re-locks on exit. */

/* ---- 固件包 DTB 布局解析 ----
 * 固件作者可以按自己的想法给分区表起名/排布; 这里从 FIT 内核的 DTB 里
 * 解析 fixed-partitions, 按角色自动识别可写目标, 写入时直接采用包内声明:
 *   - kernel 槽: label "kernel" > "kernel1" > "oem_kernel1"
 *   - UBI/数据区: rootfs+rootfs_data 拆分合并 > rootfs > ubi
 *                  > kernel2 > oem_kernel2 (老 OEM 双槽布局)
 * 其余分区(u-boot/others/parameter tags/wlan/usercfg/middle/bootmeta/
 * bbt_reserved 等) 一律不写; 写入区与任何非目标分区重叠即拒绝。
 * 写入范围严格按 DTS 目标分区声明(不自行截断/扩展; 有的布局没有 bbt 区).
 * 返回: 0=解析到可用布局  1=包里没有可识别的 fixed-partitions
 *       (走运行时布局: env recipe / flash 探测 / 老 OEM 默认) */
#define DTB_MAX_PARTS	24U
struct dtb_part {
	const char *label;
	const char *compat;
	uint32_t off;
	uint32_t sz;
	uint8_t ro;
};
struct dtb_layout {
	struct dtb_part parts[DTB_MAX_PARTS];
	uint32_t nparts;
	uint32_t kern_off, kern_sz;
	uint32_t rootfs_off, rootfs_sz;
	uint32_t rdata_off, rdata_sz;
	uint32_t ubi_off, ubi_sz;	/* 统一 UBI 写区: rootfs..rootfs_data 末 */
	const char *kern_label;
	const char *ubi_label;
	const char *rdata_label;
	uint8_t has_kern, has_rootfs, has_rdata;
	uint8_t has_split;	/* rootfs + rootfs_data 两分区拆分 */
	uint8_t ded_rdata;	/* rootfs 为 linux,ubi 单卷 UBI + 独立 rootfs_data 分区 */
	uint8_t bad_contig;
	uint8_t kern_ro;	/* kernel 槽只读(原厂保留): 内核在 UBI kernel 卷 */
	uint8_t ubi_linux;	/* UBI 目标分区 compatible 为 linux,ubi */
	uint8_t kern_in_ubi;	/* 内核写入 UBI kernel 卷(不写 kernel 分区) */
};

static int fit_find_dtb(const uint8_t *fit, size_t fit_len,
			const uint8_t **dtb_out, uint32_t *dtb_len_out)
{
	uint32_t totalsize, struct_off, strings_off, strings_sz, struct_sz;
	uint32_t struct_end, pos;
	int depth = 0, in_images = 0, imgs_depth = -1;
	uint32_t fb_off = 0, fb_len = 0, ft_off = 0, ft_len = 0;
	int node_flat = 0;

	if (fit_len < 40U || be32_r(fit) != FDT_MAGIC)
		return 1;
	totalsize = be32_r(fit + 4);
	struct_off = be32_r(fit + 8);
	strings_off = be32_r(fit + 12);
	struct_sz = be32_r(fit + 36);
	strings_sz = be32_r(fit + 32);
	if (totalsize > fit_len || struct_off > totalsize ||
	    struct_sz > totalsize - struct_off ||
	    strings_off > totalsize || strings_sz > totalsize - strings_off)
		return 1;
	struct_end = struct_off + struct_sz;
	pos = struct_off;
	for (;;) {
		uint32_t tok, plen, voff;
		const char *s;

		if (fdt_next_token(fit, struct_end, strings_off, strings_sz,
				   &pos, &tok, &s, &plen, &voff) != 0)
			break;
		if (tok == FDT_END)
			break;
		if (tok == FDT_BEGIN_NODE) {
			depth++;
			if (depth == 2U && s && bw_strcmp(s, "images") == 0) {
				in_images = 1;
				imgs_depth = depth;
			} else if (in_images && depth == imgs_depth + 1) {
				node_flat = 0;	/* 新 image 节点 */
			}
		} else if (tok == FDT_END_NODE) {
			if (in_images && depth == imgs_depth)
				in_images = 0;
			depth--;
		} else if (tok == FDT_PROP) {
			if (!in_images || depth != imgs_depth + 1 || !s)
				continue;
			if (bw_strcmp(s, "type") == 0 && plen >= 8U &&
			    voff + plen <= (uint32_t)fit_len &&
			    bw_memcmp(fit + voff, "flat_dt", 7) == 0)
				node_flat = 1;
			if (bw_strcmp(s, "data") == 0 &&
			    plen >= 4U && voff <= (uint32_t)fit_len &&
			    plen <= (uint32_t)fit_len - voff &&
			    be32_r(fit + voff) == FDT_MAGIC) {
				/* 记录第一个 FDT 魔数 data 作兜底；
				 * type="flat_dt" 的优先(嵌套 FIT 内核会撞魔数) */
				if (fb_len == 0U) {
					fb_off = voff;
					fb_len = plen;
				}
				if (node_flat && ft_len == 0U) {
					ft_off = voff;
					ft_len = plen;
				}
			}
		}
	}
	if (ft_len != 0U) {
		*dtb_out = fit + ft_off;
		*dtb_len_out = ft_len;
		return 0;
	}
	if (fb_len != 0U) {
		*dtb_out = fit + fb_off;
		*dtb_len_out = fb_len;
		return 0;
	}
	return 1;
}

static int dtb_flash_layout(const uint8_t *dtb, uint32_t dtb_len,
			    struct dtb_layout *dl)
{
	uint32_t totalsize, struct_off, strings_off, strings_sz, struct_sz;
	uint32_t struct_end, pos;
	int depth = 0, in_parts = 0, parts_depth = -1, in_child = 0;
	uint32_t c_off = 0, c_sz = 0;
	const char *c_label = NULL;
	const char *c_compat = NULL;
	uint8_t c_ro = 0;
	uint32_t i;

	bw_memset(dl, 0, sizeof(*dl));

	if (dtb_len < 40U || be32_r(dtb) != FDT_MAGIC)
		return 1;
	totalsize = be32_r(dtb + 4);
	struct_off = be32_r(dtb + 8);
	strings_off = be32_r(dtb + 12);
	struct_sz = be32_r(dtb + 36);
	strings_sz = be32_r(dtb + 32);
	if (totalsize > dtb_len || struct_off > totalsize ||
	    struct_sz > totalsize - struct_off ||
	    strings_off > totalsize || strings_sz > totalsize - strings_off)
		return 1;
	struct_end = struct_off + struct_sz;
	pos = struct_off;
	for (;;) {
		uint32_t tok, plen, voff;
		const char *s;

		if (fdt_next_token(dtb, struct_end, strings_off, strings_sz,
				   &pos, &tok, &s, &plen, &voff) != 0)
			return 1;
		if (tok == FDT_END)
			break;
		if (tok == FDT_BEGIN_NODE) {
			depth++;
			if (s && bw_strcmp(s, "partitions") == 0) {
				in_parts = 1;
				parts_depth = depth;
			} else if (in_parts && depth == parts_depth + 1) {
				in_child = 1;
				c_off = 0;
				c_sz = 0;
				c_label = NULL;
				c_compat = NULL;
				c_ro = 0;
			}
		} else if (tok == FDT_END_NODE) {
			if (in_child && depth == parts_depth + 1) {
				if (c_label && c_sz != 0U &&
				    dl->nparts < DTB_MAX_PARTS) {
					struct dtb_part *pt = &dl->parts[dl->nparts++];
					pt->label = c_label;
					pt->compat = c_compat;
					pt->off = c_off;
					pt->sz = c_sz;
					pt->ro = c_ro;
				}
				in_child = 0;
			} else if (in_parts && depth == parts_depth) {
				in_parts = 0;
			}
			if (depth > 0)
				depth--;
		} else if (tok == FDT_PROP && in_child &&
			   depth == parts_depth + 1) {
			if (s && bw_strcmp(s, "reg") == 0) {
				/* reg=<off size> (cells 1/1 或 2/2 取低字) */
				if (plen == 8U) {
					c_off = be32_r(dtb + voff);
					c_sz = be32_r(dtb + voff + 4U);
				} else if (plen == 16U) {
					c_off = be32_r(dtb + voff + 4U);
					c_sz = be32_r(dtb + voff + 12U);
				}
			} else if (s && bw_strcmp(s, "label") == 0 && plen != 0U) {
				c_label = (const char *)(dtb + voff);
			} else if (s && bw_strcmp(s, "compatible") == 0 && plen != 0U) {
				c_compat = (const char *)(dtb + voff);
			} else if (s && bw_strcmp(s, "read-only") == 0) {
				c_ro = 1;
			}
		}
	}

	{
		const struct dtb_part *pk = NULL, *pk1 = NULL, *pk0 = NULL;
		const struct dtb_part *p_rfs = NULL, *p_rdt = NULL;
		const struct dtb_part *p_ubi = NULL, *p_k2 = NULL, *p_k20 = NULL;

		for (i = 0; i < dl->nparts; i++) {
			const struct dtb_part *pt = &dl->parts[i];

			if (!pt->label)
				continue;
			if (bw_strcmp(pt->label, "kernel") == 0 && !pk)
				pk = pt;
			else if (bw_strcmp(pt->label, "kernel1") == 0 && !pk1)
				pk1 = pt;
			else if (bw_strcmp(pt->label, "oem_kernel1") == 0 && !pk0)
				pk0 = pt;
			else if (bw_strcmp(pt->label, "rootfs") == 0 && !p_rfs)
				p_rfs = pt;
			else if (bw_strcmp(pt->label, "rootfs_data") == 0 && !p_rdt)
				p_rdt = pt;
			else if (bw_strcmp(pt->label, "ubi") == 0 && !p_ubi)
				p_ubi = pt;
			else if (bw_strcmp(pt->label, "kernel2") == 0 && !p_k2)
				p_k2 = pt;
			else if (bw_strcmp(pt->label, "oem_kernel2") == 0 && !p_k20)
				p_k20 = pt;
		}

		/* kernel 槽: 优先可写槽; 若声明为 read-only(如 OpenWrt 官方
		 * DTS 的 kernel1 保存原厂 kernel), 只记几何信息, 不写该分区,
		 * 内核写入 UBI 的 kernel 卷 (kernel-in-UBI, 见 kern_ro). */
		{
			const struct dtb_part *kc = NULL;

			if (pk && !pk->ro)
				kc = pk;
			else if (pk1 && !pk1->ro)
				kc = pk1;
			else if (pk0 && !pk0->ro)
				kc = pk0;
			else if (pk || pk1 || pk0)
				kc = pk ? pk : (pk1 ? pk1 : pk0);
			if (kc) {
				dl->kern_off = kc->off;
				dl->kern_sz = kc->sz;
				dl->kern_label = kc->label;
				if (kc->ro)
					dl->kern_ro = 1;
				else
					dl->has_kern = 1;
			}
		}

		if (p_rfs && p_rdt &&
		    !(p_rfs->compat &&
		      bw_strcmp(p_rfs->compat, "linux,ubi") == 0)) {
			/* ZTE 老布局: rootfs 与 rootfs_data 是连续的两段,
			 * 合并为一个统一 UBI 写区 (内部含 rootfs/rootfs_data 卷). */
			dl->has_rootfs = 1;
			dl->has_rdata = 1;
			dl->has_split = 1;
			dl->rootfs_off = p_rfs->off;
			dl->rootfs_sz = p_rfs->sz;
			dl->rdata_off = p_rdt->off;
			dl->rdata_sz = p_rdt->sz;
			if (dl->rootfs_off + dl->rootfs_sz != dl->rdata_off)
				dl->bad_contig = 1;
			dl->ubi_off = dl->rootfs_off;
			dl->ubi_sz = dl->rootfs_sz + dl->rdata_sz;
			dl->ubi_label = "rootfs+rootfs_data";
		} else if (p_rfs) {
			/* rootfs 自身即 linux,ubi 分区 (含 rootfs/rootfs_data 卷,
			 * 或单卷 rootfs + 独立的 rootfs_data 分区): 只写 rootfs,
			 * 独立 rootfs_data 分区不并入、不写入。 */
			dl->has_rootfs = 1;
			dl->ubi_off = p_rfs->off;
			dl->ubi_sz = p_rfs->sz;
			dl->ubi_label = p_rfs->label;
			if (p_rfs->compat &&
			    bw_strcmp(p_rfs->compat, "linux,ubi") == 0) {
				dl->ubi_linux = 1;
				/* 双 UBI 布局: rootfs 单卷 UBI, 独立 rootfs_data
				 * 分区承载 overlay (ubi1:rootfs_data), 不并入写区 */
				if (p_rdt) {
					dl->ded_rdata = 1;
					dl->rdata_off = p_rdt->off;
					dl->rdata_sz = p_rdt->sz;
					dl->rdata_label = p_rdt->label;
				}
			}
		} else if (p_ubi) {
			dl->ubi_off = p_ubi->off;
			dl->ubi_sz = p_ubi->sz;
			dl->ubi_label = p_ubi->label;
			if (p_ubi->compat &&
			    bw_strcmp(p_ubi->compat, "linux,ubi") == 0)
				dl->ubi_linux = 1;
		} else if (p_k2 || p_k20) {
			/* 老 OEM 双槽: kernel1 放 FIT, kernel2 起为 UBI 区 */
			const struct dtb_part *k2 = p_k2 ? p_k2 : p_k20;

			dl->ubi_off = k2->off;
			dl->ubi_sz = k2->sz;
			dl->ubi_label = k2->label;
			if (k2->compat &&
			    bw_strcmp(k2->compat, "linux,ubi") == 0)
				dl->ubi_linux = 1;
		}

		if (dl->ubi_sz == 0U || (!dl->has_kern && !dl->kern_ro))
			return 1;
		/* 只读 kernel 槽(原厂保留) 仅接受显式 linux,ubi 的分区放内核卷 */
		if (!dl->has_kern && !dl->ubi_linux)
			return 1;
		dl->kern_in_ubi = (!dl->has_kern && dl->kern_ro) ? 1 : 0;
	}
	return 0;
}

static int range_overlap(uint32_t a_off, uint32_t a_sz,
			 uint32_t b_off, uint32_t b_sz)
{
	return (uint64_t)a_off < (uint64_t)b_off + (uint64_t)b_sz &&
	       (uint64_t)b_off < (uint64_t)a_off + (uint64_t)a_sz;
}

/* 校验 DTB 自动识别出的写区: 只写 kernel 槽 + 统一 UBI 区; 不得越界、
 * 不得进入 U-Boot 区(floor) 或与任何其他声明分区重叠。 */
static int dtb_layout_validate(const struct dtb_layout *dl,
			       char *msg_buf, size_t msg_sz)
{
	uint32_t floor_off = FLASH_WRITE_FLOOR_OFF;
	uint32_t flash_bytes = NAND_TOTAL_BLOCKS * NAND_BLOCK_SIZE;
	uint32_t i;

	if (dl->bad_contig) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 的 rootfs 与 rootfs_data 不连续（0x%x+0x%x vs 0x%x），"
			  "无法合并为统一 UBI 写区",
			  dl->rootfs_off, dl->rootfs_sz, dl->rdata_off);
		return -1;
	}
	if ((dl->kern_off % NAND_BLOCK_SIZE) != 0U ||
	    (dl->kern_sz % NAND_BLOCK_SIZE) != 0U ||
	    (dl->ubi_off % NAND_BLOCK_SIZE) != 0U ||
	    (dl->ubi_sz % NAND_BLOCK_SIZE) != 0U ||
	    dl->kern_sz == 0U || dl->ubi_sz == 0U) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 分区未按 128KiB 块对齐或大小为零"
			  "（kernel@0x%x+0x%x, UBI@0x%x+0x%x）",
			  dl->kern_off, dl->kern_sz, dl->ubi_off, dl->ubi_sz);
		return -1;
	}
	if (dl->kern_off < floor_off || dl->ubi_off < floor_off) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 写入分区进入 U-Boot 保留区（kernel@0x%x, UBI@0x%x；"
			  "红线：0x%x 之前永不写入）",
			  dl->kern_off, dl->ubi_off, (unsigned)floor_off);
		return -1;
	}
	if ((uint64_t)dl->kern_off + dl->kern_sz > dl->ubi_off) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 的 kernel(0x%x+0x%x) 与 UBI(0x%x+0x%x) 重叠或越序",
			  dl->kern_off, dl->kern_sz, dl->ubi_off, dl->ubi_sz);
		return -1;
	}
	if ((uint64_t)dl->ubi_off + dl->ubi_sz > flash_bytes ||
	    (uint64_t)dl->kern_off + dl->kern_sz > flash_bytes) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 的写入区超出 flash 末尾 0x%x（kernel@0x%x+0x%x, UBI@0x%x+0x%x）",
			  (unsigned)flash_bytes,
			  dl->kern_off, dl->kern_sz, dl->ubi_off, dl->ubi_sz);
		return -1;
	}
	if (dl->ubi_sz / NAND_BLOCK_SIZE > UBI_PART_MAX_BLKS) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 的 UBI 写区 %u 块超出引擎上限 %u 块",
			  (unsigned)(dl->ubi_sz / NAND_BLOCK_SIZE),
			  (unsigned)UBI_PART_MAX_BLKS);
		return -1;
	}
	if ((uint64_t)dl->rootfs_sz > dl->ubi_sz ||
	    (dl->has_rdata &&
	     (dl->rootfs_sz + dl->rdata_sz > dl->ubi_sz ||
	      dl->rdata_off != dl->rootfs_off + dl->rootfs_sz))) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 的 rootfs/rootfs_data 声明不一致");
		return -1;
	}
	if (dl->ded_rdata &&
	    (dl->rdata_sz == 0U || (dl->rdata_off % NAND_BLOCK_SIZE) != 0U ||
	     (dl->rdata_sz % NAND_BLOCK_SIZE) != 0U ||
	     dl->rdata_sz < 2U * NAND_BLOCK_SIZE || dl->rdata_off < floor_off ||
	     (uint64_t)dl->rdata_off + dl->rdata_sz > flash_bytes ||
	     dl->rdata_sz / NAND_BLOCK_SIZE > UBI_PART_MAX_BLKS ||
	     range_overlap(dl->rdata_off, dl->rdata_sz, dl->ubi_off, dl->ubi_sz) ||
	     range_overlap(dl->rdata_off, dl->rdata_sz, dl->kern_off, dl->kern_sz))) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 的独立 rootfs_data 分区无效（未对齐/越界/与写入区重叠），拒绝写入");
		return -1;
	}
	/* 写入区不得与任何其他 DTS 分区重叠: 只允许写自动识别出的
	 * kernel 槽与 UBI 区(单分区/拆分 rootfs+rootfs_data/老 OEM kernel2);
	 * bootmeta/bbt/只读分区及其他分区一律不碰。 */
	for (i = 0; i < dl->nparts; i++) {
		const struct dtb_part *pt = &dl->parts[i];
		int is_kern, is_ubi_part;

		if (!pt->label || pt->sz == 0U)
			continue;
		is_kern = (dl->has_kern && dl->kern_label &&
			   pt->label == dl->kern_label);
		if (dl->has_split)
			is_ubi_part = (bw_strcmp(pt->label, "rootfs") == 0 ||
				       bw_strcmp(pt->label, "rootfs_data") == 0);
		else
			is_ubi_part = (dl->ubi_label &&
				       bw_strcmp(pt->label, dl->ubi_label) == 0);
		if (dl->has_kern && !is_kern &&
		    range_overlap(dl->kern_off, dl->kern_sz, pt->off, pt->sz)) {
			bsnprintf(msg_buf, msg_sz,
				  "固件 DTB 的 kernel 区与分区 %s@0x%x 重叠，拒绝写入",
				  pt->label, pt->off);
			return -1;
		}
		if (!is_ubi_part &&
		    range_overlap(dl->ubi_off, dl->ubi_sz, pt->off, pt->sz)) {
			bsnprintf(msg_buf, msg_sz,
				  "固件 DTB 的 UBI 区与分区 %s@0x%x 重叠（只写 kernel 槽与 "
				  "UBI 目标分区），拒绝写入",
				  pt->label, pt->off);
			return -1;
		}
	}
	return 0;
}

static int apply_dts_layout(const uint8_t *kern, size_t kern_len,
			    const uint8_t *ubi, size_t ubi_len,
			    char *msg_buf, size_t msg_sz)
{
	const uint8_t *dtb = NULL;
	uint32_t dtb_len = 0;
	struct dtb_layout dl;
	uint32_t rootfs_nr = 0U;

	(void)ubi;		/* dry-run 解析: 镜像参数仅供调用方使用 */
	(void)ubi_len;

	if (fit_find_dtb(kern, kern_len, &dtb, &dtb_len) != 0) {
		bsnprintf(msg_buf, msg_sz,
			  "固件内核 FIT 中未找到 DTB，无法识别分区布局，拒绝写入");
		return -1;
	}
	if (dtb_flash_layout(dtb, dtb_len, &dl) != 0) {
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 中未找到可识别的 fixed-partitions 分区表"
			  "（需 kernel 槽与 rootfs/rootfs_data/ubi 目标），拒绝写入");
		return -1;
	}
	if (dtb_layout_validate(&dl, msg_buf, msg_sz) != 0)
		return -1;
	s_dtb_kern_ro = dl.kern_in_ubi;
	bsnprintf(s_dtb_kern_label, sizeof(s_dtb_kern_label), "%s",
		  dl.kern_label ? dl.kern_label : "kernel");
	bsnprintf(s_dtb_ubi_label, sizeof(s_dtb_ubi_label), "%s",
		  dl.ubi_label ? dl.ubi_label : "UBI");
	s_dtb_rdata_ded = dl.ded_rdata ? 1 : 0;
	s_dtb_rdata_start_blk = dl.ded_rdata ? dl.rdata_off / NAND_BLOCK_SIZE : 0U;
	s_dtb_rdata_nr_blks = dl.ded_rdata ? dl.rdata_sz / NAND_BLOCK_SIZE : 0U;
	if ((dl.has_kern && dl.kern_sz < kern_len) || dl.ubi_sz < ubi_len) {
		bsnprintf(msg_buf, msg_sz,
			  "固件内容与 DTB 分区表不匹配：内核 %u 字节需 ≤ %s 分区 %u 字节，"
			  "UBI %u 字节需 ≤ %s 写区 %u 字节",
			  (unsigned)kern_len, dl.kern_label ? dl.kern_label : "kernel",
			  dl.has_kern ? dl.kern_sz : 0U,
			  (unsigned)ubi_len, dl.ubi_label ? dl.ubi_label : "UBI",
			  dl.ubi_sz);
		return -1;
	}
	rootfs_nr = dl.has_split ? (dl.rootfs_sz / NAND_BLOCK_SIZE) : 0U;
	bprintf("[BootWeb] DTB layout: kern=%s@%u+%u blk%s, ubi=%s@%u+%u blk%s\n",
		dl.kern_label ? dl.kern_label : "kernel",
		(unsigned)(dl.kern_off / NAND_BLOCK_SIZE),
		(unsigned)(dl.kern_sz / NAND_BLOCK_SIZE),
		dl.kern_in_ubi ? "(ro,kiu)" : "",
		dl.ubi_label ? dl.ubi_label : "UBI",
		(unsigned)(dl.ubi_off / NAND_BLOCK_SIZE),
		(unsigned)(dl.ubi_sz / NAND_BLOCK_SIZE),
		dl.ded_rdata ? " +ded rootfs_data" : "");
	bw_layout_set(dl.kern_off / NAND_BLOCK_SIZE,
		      dl.kern_sz / NAND_BLOCK_SIZE,
		      dl.ubi_off / NAND_BLOCK_SIZE,
		      dl.ubi_sz / NAND_BLOCK_SIZE,
		      rootfs_nr);
	return 0;
}

/* 轻量探测: 内核区起点页 0 是否为合法 FIT 头。自定义 o 链开机路径用,
 * 只读一页 —— FDT 魔数 + totalsize 合理即认为 kernel1 裸 FIT 在位。 */
int kernel1_fit_header_ok(void)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t tsz;

	if (nand_read_page(g_kern_start_blk, 0, pg) != 0)
		return 0;
	if (be32_r(pg) != FDT_MAGIC)
		return 0;
	tsz = be32_r(pg + 4);
	if (tsz < 64U || tsz > FIT_MAX_SIZE)
		return 0;
	return 1;
}

static int flash_kernel1_fit(const uint8_t *kern, size_t kern_len,
			     char *msg_buf, size_t msg_sz)
{
	uint32_t i;
	int rc;

	nand_set_restore_unlock(1);
	for (i = g_kern_start_blk; i < g_kern_start_blk + g_kern_nr_blks; i++) {
		if (nand_block_is_bad(i))
			continue;
		if (nand_erase_block(i) != 0) {
			nand_set_restore_unlock(0);
			bsnprintf(msg_buf, msg_sz, "擦除内核区物理块 %u 失败", i);
			return -1;
		}
	}
	rc = write_verified_good_blocks(g_kern_start_blk, g_kern_nr_blks,
					kern, (uint32_t)kern_len, "kernel1",
					msg_buf, msg_sz);
	nand_set_restore_unlock(0);
	if (rc != 0)
		return -1;

	bprintf("[BootWeb] kernel1 FIT kernel written (%u bytes)\n",
		(unsigned)kern_len);
	return 0;
}

static int flash_kernel1_plus_ubi(const uint8_t *img, size_t img_len,
				  uint32_t kern_len, uint32_t ubi_off,
				  int by_dts, int reuse, char *msg_buf, size_t msg_sz)
{
	int rc, kiu = s_dtb_kern_ro;

	if (!kiu) {
		rc = flash_kernel1_fit(img, kern_len, msg_buf, msg_sz);
		if (rc != 0)
			return -1;
	}

	rc = flash_raw_ubi_to_part(img + ubi_off, img_len - (size_t)ubi_off,
				   msg_buf, msg_sz);
	if (rc != 0)
		return rc;

	if (rdata_part_ensure(1, reuse, msg_buf, msg_sz) < 0)
		return -1;
	if (kiu)
		bsnprintf(msg_buf, msg_sz,
			  "组合包刷写完成：UBI %u MiB → 0x%08x%s；%s 分区只读保留未写（内核在 UBI kernel 卷）；重启后由 bootweb 引导",
			  (unsigned)((img_len - ubi_off) / 1024U / 1024U),
			  (unsigned)(g_ubi_start_blk * NAND_BLOCK_SIZE),
			  by_dts ? "（按固件 DTB 声明）" : "",
			  "kernel");
	else
		bsnprintf(msg_buf, msg_sz,
			  "组合包刷写完成：内核 %u KiB → 0x%08x，UBI %u MiB → 0x%08x%s；重启后由 bootweb 从内存引导%s",
			  kern_len / 1024U,
			  (unsigned)(g_kern_start_blk * NAND_BLOCK_SIZE),
			  (unsigned)((img_len - ubi_off) / 1024U / 1024U),
			  (unsigned)(g_ubi_start_blk * NAND_BLOCK_SIZE),
			  by_dts ? "（按固件 DTB 声明）" : "", s_dtb_rdata_note);
	return 0;
}

/* 将运行时布局镜像进 fw_probe (无 DTB 声明/预览时显示当前板级或已应用布局). */
static void probe_copy_label(char *dst, size_t dst_sz, const char *src)
{
	size_t i = 0;

	if (!dst || dst_sz == 0U)
		return;
	if (src) {
		while (src[i] != '\0' && i + 1 < dst_sz) {
			dst[i] = src[i];
			i++;
		}
	}
	dst[i] = '\0';
}

static void probe_fill_layout(struct fw_probe *pr)
{
	pr->kern_start_blk = g_kern_start_blk;
	pr->kern_blks = g_kern_nr_blks;
	pr->ubi_start_blk = g_ubi_start_blk;
	pr->ubi_blks = g_ubi_nr_blks;
	pr->rootfs_start_blk = g_rootfs_start_blk;
	pr->rootfs_blks = g_rootfs_nr_blks;
	pr->rdata_start_blk = g_rdata_start_blk;
	pr->rdata_blks = g_rdata_nr_blks;
	pr->kern_part_mb = (uint32_t)((uint64_t)g_kern_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U);
	pr->ubi_part_mb = (uint32_t)((uint64_t)g_ubi_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U);
	pr->rootfs_part_mb = (uint32_t)((uint64_t)g_rootfs_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U);
	pr->rdata_part_mb = (uint32_t)((uint64_t)g_rdata_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U);
	probe_copy_label(pr->kern_label, sizeof(pr->kern_label), "kernel");
	probe_copy_label(pr->ubi_label, sizeof(pr->ubi_label),
			 g_rdata_nr_blks ? "rootfs+rootfs_data" : "UBI");
}

/* DTB 声明布局 dry-run: 只解析与严格校验, 不应用 (应用在写入时
 * apply_dts_layout 做)。0=有合法声明 -1=声明违规/识别不了分区(拒绝)。
 * 严格按包内 DTB fixed-partitions: 没有 DTB 或认不出 kernel/UBI 目标
 * 分区一律拒绝, 不再退回运行时布局。 */
static int probe_dts_layout(const uint8_t *kern, size_t kern_len,
			    struct fw_probe *pr, char *msg_buf, size_t msg_sz)
{
	const uint8_t *dtb = NULL;
	uint32_t dtb_len = 0;
	struct dtb_layout dl;

	if (fit_find_dtb(kern, kern_len, &dtb, &dtb_len) != 0) {
		pr->dts = -1;
		bsnprintf(msg_buf, msg_sz,
			  "固件内核 FIT 中未找到 DTB，无法识别分区布局，拒绝写入");
		return -1;
	}
	if (dtb_flash_layout(dtb, dtb_len, &dl) != 0) {
		pr->dts = -1;
		bsnprintf(msg_buf, msg_sz,
			  "固件 DTB 中未找到可识别的 fixed-partitions 分区表"
			  "（需 kernel 槽与 rootfs/rootfs_data/ubi 目标），拒绝写入");
		return -1;
	}
	if (dtb_layout_validate(&dl, msg_buf, msg_sz) != 0) {
		pr->dts = -1;
		return -1;
	}
	pr->dts = 0;
	pr->has_kernel_part = dl.has_kern ? 1 : 0;
	pr->kern_in_ubi = dl.kern_in_ubi;
	pr->rdata_dedicated = dl.ded_rdata ? 1 : 0;
	pr->rdata_ubi_ok = 0;
	s_dtb_rdata_ded = dl.ded_rdata ? 1 : 0;
	s_dtb_rdata_start_blk = dl.ded_rdata ? dl.rdata_off / NAND_BLOCK_SIZE : 0U;
	s_dtb_rdata_nr_blks = dl.ded_rdata ? dl.rdata_sz / NAND_BLOCK_SIZE : 0U;
	probe_copy_label(pr->kern_label, sizeof(pr->kern_label),
			 dl.kern_label ? dl.kern_label : "kernel");
	probe_copy_label(pr->ubi_label, sizeof(pr->ubi_label),
			 dl.ubi_label ? dl.ubi_label : "UBI");
	pr->kern_start_blk = dl.kern_off / NAND_BLOCK_SIZE;
	pr->kern_blks = dl.kern_sz / NAND_BLOCK_SIZE;
	pr->ubi_start_blk = dl.ubi_off / NAND_BLOCK_SIZE;
	pr->ubi_blks = dl.ubi_sz / NAND_BLOCK_SIZE;
	pr->rootfs_start_blk = dl.ubi_off / NAND_BLOCK_SIZE;
	if (dl.has_rdata) {
		pr->rootfs_blks = dl.rootfs_sz / NAND_BLOCK_SIZE;
		pr->rdata_start_blk = dl.rdata_off / NAND_BLOCK_SIZE;
		pr->rdata_blks = dl.rdata_sz / NAND_BLOCK_SIZE;
	} else {
		pr->rootfs_blks = dl.ubi_sz / NAND_BLOCK_SIZE;
		if (dl.ded_rdata) {
			pr->rdata_start_blk = dl.rdata_off / NAND_BLOCK_SIZE;
			pr->rdata_blks = dl.rdata_sz / NAND_BLOCK_SIZE;
			pr->rdata_ubi_ok = (rdata_part_ensure(0, 0, NULL, 0) == 1) ? 1 : 0;
		} else {
			pr->rdata_start_blk = 0U;
			pr->rdata_blks = 0U;
		}
	}
	pr->kern_part_mb = dl.kern_sz / 1024U / 1024U;
	pr->ubi_part_mb = dl.ubi_sz / 1024U / 1024U;
	pr->rootfs_part_mb = (uint32_t)((uint64_t)pr->rootfs_blks * NAND_BLOCK_SIZE / 1024U / 1024U);
	pr->rdata_part_mb = (uint32_t)((uint64_t)pr->rdata_blks * NAND_BLOCK_SIZE / 1024U / 1024U);
	return 0;
}

/* 上传探测: 按 mtd8_flash_image 的识别分支做只读分类, 供前端在写入前
 * 提示用户。不写 flash、不改布局、不改引导状态。返回 0=识别成功
 * (FWPROBE_UBI/COMBO 填入 pr)  -1=拒绝(包无效或声明违规)。 */
int fw_probe_image(const uint8_t *img, size_t img_len,
		   struct fw_probe *pr, char *msg_buf, size_t msg_sz)
{
	bw_memset(pr, 0, sizeof(*pr));
	pr->kind = FWPROBE_UBI;
	pr->dts = 1;
	probe_fill_layout(pr);

	if (img_len >= 512 && be32_r(img) == UBI_EC_MAGIC) {
		bsnprintf(msg_buf, msg_sz,
			  "纯 UBI 镜像不含内核 FIT/DTB，无法识别分区布局，拒绝写入"
			  "（请上传含 FIT 内核的 sysupgrade.tar 或 kernel+UBI 组合包）");
		return -1;
	}
	if (img_len >= 1024 && bw_memcmp(img + 257, "ustar", 5) == 0) {
		struct sysupgrade_parts pt;
		int rc;

		if (sysupgrade_scan(img, img_len, &pt, msg_buf, msg_sz) != 0)
			return -1;
		if (pt.kern && pt.root_ubi) {
			pr->kind = FWPROBE_COMBO;
			pr->has_kernel_part = 1;
			pr->kern_mb = (uint32_t)(pt.kern_len / 1024U / 1024U);
			pr->ubi_mb = (uint32_t)(pt.ubi_len / 1024U / 1024U);
			rc = probe_dts_layout(pt.kern, pt.kern_len, pr,
					      msg_buf, msg_sz);
			if (rc != 0)
				return -1;
			if (pr->kern_in_ubi)
				pr->kind = FWPROBE_UBI;
			return 0;
		}
		if (pt.kern && pt.root_squash) {
			/* FIT 内核 + SquashFS:
			 *  - kernel 槽可写: 内核裸写独立分区, SquashFS 合成
			 *    rootfs/rootfs_data 两卷 UBI 写 UBI 区;
			 *  - kernel 槽只读(原厂保留): 内核与 rootfs 一起合成
			 *    kernel/rootfs/rootfs_data 三卷 UBI 写 UBI 区. */
			pr->kind = FWPROBE_COMBO;
			pr->has_kernel_part = 1;
			pr->kern_mb = (uint32_t)(pt.kern_len / 1024U / 1024U);
			pr->ubi_mb = (uint32_t)(pt.squash_len / 1024U / 1024U);
			pr->rootfs_lebs = (uint32_t)((pt.squash_len + UBI_LEB_SIZE - 1U) /
						     UBI_LEB_SIZE);
			rc = probe_dts_layout(pt.kern, pt.kern_len, pr,
					      msg_buf, msg_sz);
			if (rc != 0)
				return -1;
			if (pr->kern_in_ubi) {
				uint32_t kpebs = (uint32_t)((pt.kern_len + UBI_LEB_SIZE - 1U) /
							    UBI_LEB_SIZE);
				uint32_t totsz = (2U + kpebs + pr->rootfs_lebs) *
						 NAND_BLOCK_SIZE;
				pr->kind = FWPROBE_UBI;
				pr->ubi_mb = totsz / 1024U / 1024U;
			}
			return 0;
		}
		if (!pt.kern && pt.root_ubi) {
			bsnprintf(msg_buf, msg_sz,
				  "固件包只有 UBI 镜像、没有 FIT 内核与 DTB，无法识别分区布局，拒绝写入"
				  "（需要 FIT 内核 + UBI 镜像或 FIT 内核 + SquashFS）");
			return -1;
		}
		if (pt.root_squash && !pt.kern) {
			bsnprintf(msg_buf, msg_sz,
				  "固件包只有 SquashFS rootfs、没有内核，无法刷写（需要 FIT 内核 + rootfs）");
			return -1;
		}
		bsnprintf(msg_buf, msg_sz,
			  "sysupgrade 包内未识别出可用内容：需要 FIT 内核 + SquashFS rootfs，或 FIT 内核 + UBI 镜像，或单独 UBI 镜像");
		return -1;
	}
	if (img_len >= 4096 && be32_r(img) == FDT_MAGIC) {
		uint32_t kern_len, ubi_off;
		int rc;

		kern_len = be32_r(img + 4);
		if (kern_len < 64 || kern_len > img_len ||
		    kern_len > FIT_MAX_SIZE) {
			bsnprintf(msg_buf, msg_sz,
				  "组合包内核长度无效 (%u 字节，需 ≤ FIT 上限 %u MiB)",
				  kern_len, (unsigned)(FIT_MAX_SIZE / 1024U / 1024U));
			return -1;
		}
		ubi_off = (kern_len + NAND_BLOCK_SIZE - 1U) & ~(uint32_t)(NAND_BLOCK_SIZE - 1U);
		if (img_len < (size_t)ubi_off + 2U * NAND_BLOCK_SIZE ||
		    be32_r(img + ubi_off) != UBI_EC_MAGIC ||
		    ((img_len - (size_t)ubi_off) % NAND_BLOCK_SIZE) != 0) {
			bsnprintf(msg_buf, msg_sz,
				  "识别到裸 FIT 内核但未找到合法 UBI 部分：请上传 kernel+UBI 组合包（内核 FIT 在前、UBI# 镜像按 128 KiB 对齐紧跟其后），或 sysupgrade.tar / factory-ubi.bin；单独的 FIT 请用「引导内存镜像」试跑");
			return -1;
		}
		pr->kind = FWPROBE_COMBO;
		pr->has_kernel_part = 1;
		pr->kern_mb = kern_len / 1024U / 1024U;
		pr->ubi_mb = (uint32_t)((img_len - (size_t)ubi_off) / 1024U / 1024U);
		rc = probe_dts_layout(img, kern_len, pr, msg_buf, msg_sz);
		if (rc != 0)
			return -1;
		if (pr->kern_in_ubi)
			pr->kind = FWPROBE_UBI;
		return 0;
	}
	if (img_len >= 4096 && be32_r(img) == 0x27051956U) {
		bsnprintf(msg_buf, msg_sz,
			  "裸 uImage 内核不支持持久刷写（引导链只从内存 bootm FIT）：请改用 FIT 内核的组合包，或 sysupgrade.tar / factory-ubi.bin");
		return -1;
	}
	bsnprintf(msg_buf, msg_sz,
		  "不支持的固件格式：需要含 FIT 内核（包内 DTB 声明分区表）的 sysupgrade.tar 或 kernel+UBI 组合包（FIT 在前、UBI# 紧跟）；识别不了分区布局的一律拒绝");
	return -1;
}

static int mtd8_flash_image_inner(const uint8_t *img, size_t img_len, int reuse,
				  char *msg_buf, size_t msg_sz)
{
	/* 所有可接受格式最终都经 flash_raw_ubi_to_part 整区重建 UBI,
	 * 无须预先按旧布局擦一遍 (布局以固件 DTB 声明为准). */
	if (img_len >= 512 && be32_r(img) == UBI_EC_MAGIC) {
		bsnprintf(msg_buf, msg_sz,
			  "纯 UBI 镜像不含内核 FIT/DTB，无法识别分区布局，拒绝写入"
			  "（请上传含 FIT 内核的 sysupgrade.tar 或 kernel+UBI 组合包）");
		return -1;
	}
	if (img_len >= 1024 && bw_memcmp(img + 257, "ustar", 5) == 0) {
		struct sysupgrade_parts pt;
		uint8_t *synth;
		size_t synth_len;
		int rc, dts = 1, reuse_fb = 0, kiu = 0;

		/* sysupgrade tar: classify members by content magic, then
		 * dispatch on the combination:
		 *   FIT + SquashFS -> raw FIT into kernel partition + rootfs-only UBI into UBI partition
		 *   FIT + prebuilt UBI -> FIT raw into kernel area, UBI as-is
		 * Write positions follow the firmware's own DTB fixed-partitions
		 * when the package carries one (red-line checked). */
		if (sysupgrade_scan(img, img_len, &pt, msg_buf, msg_sz) != 0)
			return -1;
		if (pt.kern) {
			dts = apply_dts_layout(pt.kern, pt.kern_len,
					       pt.root_ubi ? pt.root_ubi
							   : pt.root_squash,
					       pt.root_ubi ? pt.ubi_len
							   : pt.squash_len,
					       msg_buf, msg_sz);
			if (dts < 0)
				return -1;
			kiu = s_dtb_kern_ro;
		} else {
			bsnprintf(msg_buf, msg_sz,
				  "sysupgrade 包内没有 FIT 内核，无法按包内 DTB 识别分区布局，拒绝写入"
				  "（需要 FIT 内核 + SquashFS 或 FIT 内核 + UBI 镜像）");
			return -1;
		}
		if (pt.kern && (pt.kern_len < 64 ||
				pt.kern_len > FIT_MAX_SIZE ||
				(dts == 1 &&
				 pt.kern_len >
					 (size_t)g_kern_nr_blks * NAND_BLOCK_SIZE))) {
			bsnprintf(msg_buf, msg_sz,
				  "固件包内核长度无效 (%u 字节，需 64B ~ min(FIT 上限 %u MiB, 内核区 %u MiB))",
				  (unsigned)pt.kern_len,
				  (unsigned)(FIT_MAX_SIZE / 1024U / 1024U),
				  (unsigned)((uint32_t)g_kern_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U));
			return -1;
		}
		if (pt.uimage_seen && !pt.kern) {
			bsnprintf(msg_buf, msg_sz,
				  "固件包内核是 uImage（引导链只接受 FIT 内核），无法刷写");
			return -1;
		}
		if (pt.root_ubi &&
		    pt.ubi_len > (size_t)g_ubi_nr_blks * NAND_BLOCK_SIZE) {
			bsnprintf(msg_buf, msg_sz,
				  "固件包 UBI 镜像 %u MiB 超出统一区上限 %u MiB",
				  (unsigned)(pt.ubi_len / 1024U / 1024U),
				  (unsigned)((uint32_t)g_ubi_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U));
			return -1;
		}
		if (pt.kern && pt.root_squash && !pt.root_ubi) {
			/* 第三方 FIT+UBI 包: FIT 内核裸写独立 kernel 分区,
			 * SquashFS 合成仅含 rootfs/rootfs_data 卷的 UBI 写 UBI 区.
			 * reuse=1 时优先就地更新现有 UBI 卷（卷表符合才生效），
			 * 不符合自动回退整区重建. */
			synth = (uint8_t *)SYNTH_UBI_ADDR;
			synth_len = 0;
			if (build_ubi_from_parts(pt.kern, pt.kern_len,
						 pt.root_squash, pt.squash_len,
						 kiu, !s_dtb_rdata_ded, synth, &synth_len,
						 msg_buf, msg_sz) != 0)
				return -1;
			if (dts == 1) {
				dts = apply_dts_layout(pt.kern, pt.kern_len,
						       synth, synth_len,
						       msg_buf, msg_sz);
				if (dts < 0)
					return -1;
			}
			if ((uint64_t)synth_len >
			    (uint64_t)g_ubi_nr_blks * NAND_BLOCK_SIZE) {
				bsnprintf(msg_buf, msg_sz,
					  "合成 UBI (%u KiB) 超出固件 DTB 声明的 UBI 分区大小 (%u MiB)",
					  (unsigned)(synth_len / 1024U),
					  (unsigned)((uint32_t)g_ubi_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U));
				return -1;
			}
			if (kiu) {
				/* kernel 槽只读原厂保留: 不写 kernel 分区, 内核在 UBI 卷 */
			} else {
				rc = flash_kernel1_fit(pt.kern, pt.kern_len,
						       msg_buf, msg_sz);
				if (rc != 0)
					return -1;
			}
			if (reuse && !kiu && !s_dtb_rdata_ded) {
				int rur = ubi_fit_squash_reuse_write(pt.root_squash,
								     pt.squash_len,
								     g_ubi_start_blk,
								     g_ubi_nr_blks,
								     msg_buf, msg_sz);
				if (rur == 0) {
					char rb[160];

					bsnprintf(rb, sizeof(rb), "%s", msg_buf);
					bsnprintf(msg_buf, msg_sz,
						  "固件包刷写完成：FIT 内核 %u KiB → kernel 区 0x%08x（%u MiB）；%s；重启后由 bootweb 引导",
						  (unsigned)(pt.kern_len / 1024U),
						  (unsigned)(g_kern_start_blk * NAND_BLOCK_SIZE),
						  (unsigned)(g_kern_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U),
						  rb);
					return 0;
				}
				if (rur < 0)
					return -1;
				/* rur == 1：现有 UBI 不符合复用条件，msg_buf 里是原因，继续全量重建 */
				reuse_fb = 1;
				bprintf("[BootWeb] UBI reuse skipped: %s\n", msg_buf);
			}
			rc = flash_raw_ubi_to_part(synth, synth_len,
						   msg_buf, msg_sz);
			if (rc != 0) {
				char eb[160];

				bsnprintf(eb, sizeof(eb), "%s", msg_buf);
				bsnprintf(msg_buf, msg_sz,
					  kiu
					  ? "UBI 写入失败：%s；请重新上传完整固件包"
					  : "内核区已写入新 FIT，但 UBI 写入失败：%s；请重新上传完整固件包",
					  eb);
				return -1;
			}
			if (rdata_part_ensure(1, reuse, msg_buf, msg_sz) < 0)
				return -1;
			if (kiu)
				bsnprintf(msg_buf, msg_sz,
					  "固件包刷写完成：FIT 内核 %u KiB + SquashFS %u MiB 合成 UBI %u MiB（kernel/rootfs/rootfs_data 卷）→ %s 0x%08x（%u MiB）；原厂 %s 分区只读保留未写；重启后由 bootweb 引导",
					  (unsigned)(pt.kern_len / 1024U),
					  (unsigned)(pt.squash_len / 1024U / 1024U),
					  (unsigned)(synth_len / 1024U / 1024U),
					  s_dtb_ubi_label,
					  (unsigned)(g_ubi_start_blk * NAND_BLOCK_SIZE),
					  (unsigned)(g_ubi_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U),
					  s_dtb_kern_label);
			else
				bsnprintf(msg_buf, msg_sz,
					  "固件包刷写完成：FIT 内核 %u KiB → kernel 区 0x%08x（%u MiB），rootfs 合成 UBI %u MiB → UBI 区 0x%08x（%u MiB）%s%s；重启后由 bootweb 引导",
					  (unsigned)(pt.kern_len / 1024U),
					  (unsigned)(g_kern_start_blk * NAND_BLOCK_SIZE),
					  (unsigned)(g_kern_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U),
					  (unsigned)(synth_len / 1024U / 1024U),
					  (unsigned)(g_ubi_start_blk * NAND_BLOCK_SIZE),
					  (unsigned)(g_ubi_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U),
					  reuse_fb ? "（按固件 DTB 声明；现有 UBI 不符合复用条件，已全量重建）"
						   : "（按固件 DTB 声明）", s_dtb_rdata_note);
			return 0;
		}
		if (pt.kern && pt.root_ubi) {
			if (!kiu) {
				rc = flash_kernel1_fit(pt.kern, pt.kern_len,
						       msg_buf, msg_sz);
				if (rc != 0)
					return -1;
			}
			rc = flash_raw_ubi_to_part(pt.root_ubi, pt.ubi_len,
						   msg_buf, msg_sz);
			if (rc != 0) {
				bsnprintf(msg_buf, msg_sz,
					  kiu
					  ? "UBI 写入失败：%s；请重新上传完整固件包"
					  : "内核区已写入新 FIT，但 UBI 写入失败：%s；请重新上传完整固件包",
					  msg_buf);
				return -1;
			}
			if (rdata_part_ensure(1, reuse, msg_buf, msg_sz) < 0)
				return -1;
			if (kiu)
				bsnprintf(msg_buf, msg_sz,
					  "固件包刷写完成：UBI %u MiB → 0x%08x%s；%s 分区只读保留未写（内核在 UBI kernel 卷）；重启后由 bootweb 引导",
					  (unsigned)(pt.ubi_len / 1024U / 1024U),
					  (unsigned)(g_ubi_start_blk * NAND_BLOCK_SIZE),
					  dts == 0 ? "（按固件 DTB 声明）" : "",
					  s_dtb_kern_label);
			else
				bsnprintf(msg_buf, msg_sz,
					  "固件包刷写完成：内核 %u KiB → 0x%08x，UBI %u MiB → 0x%08x%s；重启后由 bootweb 从内存引导%s",
					  (unsigned)(pt.kern_len / 1024U),
					  (unsigned)(g_kern_start_blk * NAND_BLOCK_SIZE),
					  (unsigned)(pt.ubi_len / 1024U / 1024U),
					  (unsigned)(g_ubi_start_blk * NAND_BLOCK_SIZE),
					  dts == 0 ? "（按固件 DTB 声明）" : "", s_dtb_rdata_note);
			return 0;
		}
		bsnprintf(msg_buf, msg_sz,
			  "sysupgrade 包内未识别出可用内容：需要 FIT 内核 + SquashFS rootfs，或 FIT 内核 + UBI 镜像（按包内 DTB 识别分区布局）");
		return -1;
	}
	if (img_len >= 4096 && be32_r(img) == FDT_MAGIC) {
		uint32_t kern_len, ubi_off;
		int dts;

		/* kernel+UBI combo: bare FIT kernel at offset 0, followed by
		 * UBI# at the next 128 KiB-aligned offset. Write positions
		 * come from the firmware's own DTB fixed-partitions when
		 * present (red-line checked); otherwise the current layout.
		 * FIT-only by design: the boot fallback loader (and U-Boot's
		 * bootm 0x88000000) only accepts FIT images in RAM. */
		kern_len = be32_r(img + 4);
		if (kern_len < 64 || kern_len > img_len ||
		    kern_len > FIT_MAX_SIZE) {
			bsnprintf(msg_buf, msg_sz,
				  "组合包内核长度无效 (%u 字节，需 ≤ FIT 上限 %u MiB)",
				  kern_len, (unsigned)(FIT_MAX_SIZE / 1024U / 1024U));
			return -1;
		}
		ubi_off = (kern_len + NAND_BLOCK_SIZE - 1U) & ~(uint32_t)(NAND_BLOCK_SIZE - 1U);
		if (img_len < (size_t)ubi_off + 2U * NAND_BLOCK_SIZE ||
		    be32_r(img + ubi_off) != UBI_EC_MAGIC ||
		    ((img_len - (size_t)ubi_off) % NAND_BLOCK_SIZE) != 0) {
			bsnprintf(msg_buf, msg_sz,
				  "识别到裸 FIT 内核但未找到合法 UBI 部分：请上传 kernel+UBI 组合包（内核 FIT 在前、UBI# 镜像按 128 KiB 对齐紧跟其后），或 sysupgrade.tar / factory-ubi.bin；单独的 FIT 请用「引导内存镜像」试跑");
			return -1;
		}
		/* 包内 DTB 声明的分区位置优先；没有声明则回退当前布局 */
		dts = apply_dts_layout(img, kern_len, img + ubi_off,
				       img_len - (size_t)ubi_off,
				       msg_buf, msg_sz);
		if (dts < 0)
			return -1;
		if (dts == 1 &&
		    (img_len - (size_t)ubi_off) >
			    (size_t)g_ubi_nr_blks * NAND_BLOCK_SIZE) {
			bsnprintf(msg_buf, msg_sz,
				  "组合包 UBI 部分 %u MiB 超出当前布局统一区上限 %u MiB",
				  (unsigned)((img_len - ubi_off) / 1024U / 1024U),
				  (unsigned)((uint32_t)g_ubi_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U));
			return -1;
		}
		return flash_kernel1_plus_ubi(img, img_len, kern_len, ubi_off,
					      dts == 0, reuse, msg_buf, msg_sz);
	}
	if (img_len >= 4096 && be32_r(img) == 0x27051956U) {
		bsnprintf(msg_buf, msg_sz,
			  "裸 uImage 内核不支持持久刷写（引导链只从内存 bootm FIT）：请改用 FIT 内核的组合包，或 sysupgrade.tar / factory-ubi.bin");
		return -1;
	}
	bsnprintf(msg_buf, msg_sz,
		  "不支持的固件格式：需要含 FIT 内核（包内 DTB 声明分区表）的 sysupgrade.tar 或 kernel+UBI 组合包（FIT 在前、UBI# 紧跟）；识别不了分区布局的一律拒绝");
	return -1;
}

/* 刷写入口: 先探测固件类型, 写入成功后固化内核读法到 zxbw_state。
 * 独立 kernel 分区(combo/裸FIT)记 RAW_FIT + kernel 区地址长度;
 * 内核在 UBI 卷内(factory-ubi / FIT+squash 合成)记 UBI_VOL + UBI 区地址长度。
 * 地址长度取刷写后已生效的运行时布局(DTB 声明已在此前 apply), 单位为字节。 */
int mtd8_flash_image(const uint8_t *img, size_t img_len, int reuse,
		     char *msg_buf, size_t msg_sz)
{
	struct fw_probe pr;
	int has_kpart, rc;

	has_kpart = (fw_probe_image(img, img_len, &pr, msg_buf, msg_sz) == 0 &&
		     pr.has_kernel_part);
	rc = mtd8_flash_image_inner(img, img_len, reuse, msg_buf, msg_sz);
	if (rc != 0)
		return rc;

	/* kstart/klen 始终记录 kernel 分区几何 (严格分区大小, 不含 bootmeta);
	 * ustart/ulen/rsize 由 record 函数从当前布局另行写入 env. */
	zxbw_record_kernel_recipe(has_kpart ? ZXBW_KREAD_RAW_FIT
					    : ZXBW_KREAD_UBI_VOL,
		(uint32_t)(g_kern_start_blk * NAND_BLOCK_SIZE),
		(uint32_t)(g_kern_nr_blks * NAND_BLOCK_SIZE));
	return 0;
}

/* ---------- BootWeb self-update (with 8 strict uImage safety checks) ---------- */
int validate_bootweb_uimage(const uint8_t *img, size_t img_len,
			    uint32_t *ih_size_out, char *msg_buf, size_t msg_sz)
{
	uint8_t hdr[64];
	uint32_t hcrc_stored, hcrc_calc, ih_size, dcrc_stored, dcrc_calc;

	if (img_len < 4096U || img_len > BOOTWEB_MAX_UIMAGE_SIZE) {
		bsnprintf(msg_buf, msg_sz, "BootWeb 文件大小异常 (%u 字节)", (unsigned)img_len);
		return -1;
	}
	if (be32_r(img + 0) != 0x27051956U) {
		bsnprintf(msg_buf, msg_sz, "无效镜像：不是 U-Boot uImage 格式");
		return -1;
	}
	bw_memcpy(hdr, img, 64U);
	hcrc_stored = be32_r(hdr + 4U);
	bw_memset(hdr + 4U, 0, 4U);
	hcrc_calc = crc32_ieee(hdr, 64U);
	if (hcrc_calc != hcrc_stored) {
		bsnprintf(msg_buf, msg_sz, "BootWeb 镜像头部 CRC 校验失败");
		return -1;
	}

	ih_size = be32_r(img + 12U);
	/* 镜像可按 128 KiB 对齐用 0xFF 补齐（NAND 擦除态）；允许 64+payload <= 文件大小，
	 * 但多出来的尾部必须全是 0xFF，且总长不超过上限。 */
	if (ih_size < 4096U || ih_size > img_len - 64U) {
		bsnprintf(msg_buf, msg_sz, "BootWeb 镜像长度字段与文件大小不匹配");
		return -1;
	}
	{
		size_t t, tail = img_len - 64U - ih_size;
		for (t = 64U + ih_size; t < img_len; t++) {
			if (img[t] != 0xFFU) {
				bsnprintf(msg_buf, msg_sz, "BootWeb 镜像尾部不是擦除态填充 (0xFF)");
				return -1;
			}
		}
		(void)tail;
	}
	/* 加载/入口地址不设白名单: 自家 o 链 plain `bootm` 全程认镜像头,
	 * 链接基址任意 (标准版 0x8f000000 / 迁移版 0x81000000 / 未来其他),
	 * 自升级均按头加载执行, 无需改 env。仅要求 load == ep —— 无压缩
	 * standalone 镜像必须加载即运行, mkimage_standalone 恒等值产出。 */
	{
		uint32_t load = be32_r(img + 16U), ep = be32_r(img + 20U);

		if (load != ep) {
			bsnprintf(msg_buf, msg_sz,
				  "加载地址 0x%08x 与入口地址 0x%08x 不一致", load, ep);
			return -1;
		}
	}
	if (img[28] != 17U || img[29] != 22U || img[30] != 1U || img[31] != 0U) {
		bsnprintf(msg_buf, msg_sz, "架构或镜像类型不匹配（非 ARM64 Standalone BootWeb）");
		return -1;
	}
	if (bw_strncmp((const char *)(img + 32U), BOOTWEB_IH_NAME, BOOTWEB_IH_NAME_LEN) != 0) {
		bsnprintf(msg_buf, msg_sz, "镜像标识不是 %s", BOOTWEB_IH_NAME);
		return -1;
	}

	dcrc_stored = be32_r(img + 24U);
	dcrc_calc = crc32_ieee(img + 64U, ih_size);
	if (dcrc_calc != dcrc_stored) {
		bsnprintf(msg_buf, msg_sz, "BootWeb 镜像数据 CRC32 校验失败");
		return -1;
	}

	if (ih_size_out)
		*ih_size_out = ih_size;
	return 0;
}

int bootweb_self_update(const uint8_t *img, size_t img_len, char *msg_buf, size_t msg_sz)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	static uint8_t vpg[NAND_PAGE_SIZE];
	uint32_t ih_size = 0;
	uint32_t good_blks[BOOTWEB_IMG_NR_BLKS];
	uint32_t good_cnt = 0, need_blks, b, off = 0;
	uint32_t start_blk = BOOTWEB_IMG_START_BLK;

	if (validate_bootweb_uimage(img, img_len, &ih_size, msg_buf, msg_sz) != 0)
		return -1;

	/* Write from the FIXED window start (blk14, 0x1c0000), compacted over
	 * good blocks (skipnand). The `o` chain reads the same fixed offset and
	 * nand_read_skip_bad skips bad blocks on both sides symmetrically —
	 * no boff env variable, no chain edit, ever. */
	for (b = start_blk; b <= BOOTWEB_IMG_END_BLK; b++) {
		if (!nand_block_is_bad(b))
			good_blks[good_cnt++] = b;
	}

	need_blks = ((uint32_t)img_len + NAND_BLOCK_SIZE - 1U) / NAND_BLOCK_SIZE;
	if (need_blks == 0 || need_blks > good_cnt) {
		bsnprintf(msg_buf, msg_sz,
			  "BootWeb 窗口可用好块不足 (%u < %u)，镜像过大或坏块过多",
			  good_cnt, need_blks);
		return -1;
	}

	bprintf("[BootWeb] Self-updating %u bytes into %u block(s) from blk%u...\n",
		(unsigned)img_len, need_blks, (unsigned)start_blk);

	/* NO destructive erase-probe here: blk14..19 sit inside U-Boot's
	 * reserved mtd1. Each block is temporarily permitted only for the exact
	 * erase/write/verify sequence, then immediately locked again. */
	for (b = 0; b < need_blks; b++) {
		uint32_t blk = good_blks[b];
		uint32_t p;

		hw_bootweb_img_allow(blk);
		if (nand_erase_block(blk) != 0) {
			hw_bootweb_img_disallow();
			bsnprintf(msg_buf, msg_sz, "擦除 BootWeb 块 %u 失败", blk);
			return -1;
		}
		for (p = 0; p < NAND_PAGES_PER_BLK && off < (uint32_t)img_len; p++) {
			uint32_t take = (uint32_t)img_len - off;
			if (take > NAND_PAGE_SIZE)
				take = NAND_PAGE_SIZE;
			bw_memset(pg, 0xff, NAND_PAGE_SIZE);
			bw_memcpy(pg, img + off, take);

			if (nand_write_page(blk, p, pg) != 0) {
				hw_bootweb_img_disallow();
				bsnprintf(msg_buf, msg_sz, "写入 BootWeb 失败 (%u:%u)", blk, p);
				return -1;
			}
			if (nand_read_page(blk, p, vpg) != 0 ||
			    bw_memcmp(pg, vpg, NAND_PAGE_SIZE) != 0) {
				hw_bootweb_img_disallow();
				bsnprintf(msg_buf, msg_sz, "校验 BootWeb 失败 (%u:%u)", blk, p);
				return -1;
			}
			off += take;
		}
		hw_bootweb_img_disallow();
	}

	/* The `o` chain is intentionally left unchanged: it reads the fixed
	 * 0x1c0000 with length 0x40000 (256 KiB, the current image limit), so
	 * no env edit is needed on upgrade. */

	bprintf("[BootWeb] Self-update verified (%u bytes, ih=%u).\n",
		(unsigned)img_len, (unsigned)ih_size);
	bsnprintf(msg_buf, msg_sz,
		  "BootWeb 固件校验并写入成功（%u 块，从 blk%u 起），重启后生效",
		  need_blks, (unsigned)start_blk);
	return 0;
}

static uint8_t s_env_buf[NAND_BLOCK_SIZE];
static uint8_t s_env_new[NAND_BLOCK_SIZE];

static const char *get_oem_bootcmd_fallback(void)
{
	/* 原厂 bootcmd 里 vid 因版本而异, 且 BootWeb 不改 bootcmd —— 回退串
	 * 必须与本机的 vid 一致, 否则 do_settings 比对时会被改回。 */
	static char fallback[192];
	uint32_t vid = hw_partition_vid();

	bsnprintf(fallback, sizeof(fallback),
		  "setenv bootargs console=$(console) swiotlb=128 root=/dev/mtdblock12 ro "
		  "rootfstype=jffs2 pcie_pme=nomsi  vid=%u mem=$(memsize) patch=9ef80000;"
		  "bootm 0x88000240#conf@132SG;",
		  (unsigned)(vid ? vid : (hw_is_hx5_fm1pro() ? BW_VID_HX5 : BW_VID_CMCC)));
	return fallback;
}

static int mem_contains(const char *hay, uint32_t hay_len, const char *needle)
{
	uint32_t nlen = (uint32_t)bw_strlen(needle);
	uint32_t i;

	if (nlen == 0U || hay_len < nlen)
		return 0;
	for (i = 0; i <= hay_len - nlen; i++) {
		if (bw_memcmp(hay + i, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

static int env_append_pair(uint8_t *buf, uint32_t *dst_off,
			   const char *prefix, uint32_t plen,
			   const char *val, uint32_t vlen)
{
	if (*dst_off + plen + vlen + 2U > NAND_BLOCK_SIZE)
		return -1;
	if (plen > 0U) {
		bw_memcpy(buf + *dst_off, prefix, plen);
		*dst_off += plen;
	}
	if (vlen > 0U) {
		bw_memcpy(buf + *dst_off, val, vlen);
		*dst_off += vlen;
	}
	buf[(*dst_off)++] = 0;
	return 0;
}

static int write_verified_env_block(uint32_t env_blk, uint8_t *env_buf, uint32_t used_len,
				  char *msg_buf, size_t msg_sz)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t npages, p;

	env_buf[used_len++] = 0;
	le32_w(env_buf, crc32_ieee(env_buf + 4, NAND_BLOCK_SIZE - 4U));
	npages = (used_len + NAND_PAGE_SIZE - 1U) / NAND_PAGE_SIZE;

	if (nand_erase_block(env_blk) != 0) {
		if (msg_buf != NULL)
			bsnprintf(msg_buf, msg_sz, "擦除 U-Boot 环境变量块 %u 失败", env_blk);
		return -1;
	}
	for (p = 0; p < npages; p++) {
		if (nand_write_page(env_blk, p, env_buf + p * NAND_PAGE_SIZE) != 0) {
			if (msg_buf != NULL)
				bsnprintf(msg_buf, msg_sz, "写入 U-Boot 环境变量失败 (%u:%u)",
					  env_blk, p);
			return -1;
		}
	}
	for (p = 0; p < npages; p++) {
		if (nand_read_page(env_blk, p, pg) != 0 ||
		    bw_memcmp(pg, env_buf + p * NAND_PAGE_SIZE, NAND_PAGE_SIZE) != 0) {
			if (msg_buf != NULL)
				bsnprintf(msg_buf, msg_sz, "校验 U-Boot 环境变量失败 (%u:%u)",
					  env_blk, p);
			return -1;
		}
	}
	if (npages < NAND_PAGES_PER_BLK) {
		if (nand_read_page(env_blk, npages, pg) != 0 || !is_page_all_ff(pg)) {
			if (msg_buf != NULL)
				bsnprintf(msg_buf, msg_sz, "U-Boot 环境变量尾页校验失败 (%u:%u)",
					  env_blk, npages);
			return -1;
		}
	}
	return (int)npages;
}

/* ---- Generic, bounded U-Boot env access --------------------------------
 * All helpers share s_env_buf/s_env_new (single-threaded bare metal). Every
 * mutation refuses an env block whose CRC does not verify and calls
 * write_verified_env_block() which erases/writes page-by-page and reads
 * every page back before returning success. bootcmd persistence relies on the
 * bootzpon string-slot hook (run o;bootzpon), not on env-side guards. */
#define ENV_MAX_ENTRIES	128U

/* Number of the first good env block, or -1 if none is usable. */
static int env_live_block(void)
{
	uint32_t env_blk;
	for (env_blk = MTD1_ENV_START_BLK;
	     env_blk < MTD1_ENV_START_BLK + MTD1_ENV_NR_BLKS; env_blk++)
		if (!nand_block_is_bad(env_blk))
			return (int)env_blk;
	return -1;
}

/* Load the live env block into s_env_buf, verify its CRC, and parse the
 * NUL-separated key=value pairs into ent_off/ent_len. Returns 0 on success
 * (also sets *n), or -1 on any read/CRC/format failure. */
static int env_load_live(uint32_t ent_off[], uint32_t ent_len[], int *n)
{
	uint32_t p, off, stored_crc, calc_crc;
	int cnt = 0, blk = env_live_block();

	if (blk < 0)
		return -1;
	for (p = 0; p < NAND_PAGES_PER_BLK; p++)
		if (nand_read_page((uint32_t)blk, p, s_env_buf + p * NAND_PAGE_SIZE) != 0)
			return -1;
	stored_crc = le32_r(s_env_buf);
	calc_crc = crc32_ieee(s_env_buf + 4, NAND_BLOCK_SIZE - 4U);
	if (stored_crc != calc_crc)
		return -1;

	off = 4U;
	while (off < NAND_BLOCK_SIZE && s_env_buf[off] != 0U &&
	       s_env_buf[off] != 0xffU && cnt < (int)ENV_MAX_ENTRIES) {
		uint32_t end = off;
		while (end < NAND_BLOCK_SIZE && s_env_buf[end] != 0U)
			end++;
		if (end >= NAND_BLOCK_SIZE)
			return -1;
		ent_off[cnt] = off;
		ent_len[cnt] = end - off;
		cnt++;
		off = end + 1U;
	}
	*n = cnt;
	return 0;
}

/* Key length of a NUL-terminated "key=value" string, or -1 if no '='. */
static int env_item_keylen(const char *kv)
{
	int i = 0;
	while (kv[i] && kv[i] != '=' && i < 64)
		i++;
	return (kv[i] == '=') ? i : -1;
}

static int env_key_valid(const char *key, uint32_t klen)
{
	uint32_t i;
	if (klen == 0U || klen > 31U)
		return 0;
	for (i = 0; i < klen; i++) {
		char c = key[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-'))
			return 0;
	}
	return 1;
}

static int env_value_valid(const char *val, uint32_t vlen)
{
	uint32_t i;
	if (vlen > ZXBW_ENV_VALUE_MAX)
		return 0;
	for (i = 0; i < vlen; i++) {
		unsigned char c = (unsigned char)val[i];
		if (c < 0x20U || c > 0x7eU)
			return 0;
	}
	return 1;
}

int zxbw_env_crc_ok(void)
{
	uint32_t p, stored_crc, calc_crc;
	int blk = env_live_block();

	if (blk < 0)
		return 0;
	for (p = 0; p < NAND_PAGES_PER_BLK; p++)
		if (nand_read_page((uint32_t)blk, p, s_env_buf + p * NAND_PAGE_SIZE) != 0)
			return 0;
	stored_crc = le32_r(s_env_buf);
	calc_crc = crc32_ieee(s_env_buf + 4, NAND_BLOCK_SIZE - 4U);
	return (stored_crc == calc_crc) ? 1 : 0;
}

int zxbw_env_get(const char *key, char *out, size_t out_sz)
{
	uint32_t ent_off[ENV_MAX_ENTRIES], ent_len[ENV_MAX_ENTRIES];
	int n, i, klen = (int)bw_strlen(key);

	out[0] = '\0';
	if (!key || klen <= 0 || klen > 31 || !out_sz)
		return -1;
	if (env_load_live(ent_off, ent_len, &n) < 0)
		return -1;
	for (i = 0; i < n; i++) {
		const char *kv = (const char *)&s_env_buf[ent_off[i]];
		if ((int)ent_len[i] > klen && kv[klen] == '=' &&
		    bw_memcmp(kv, key, (uint32_t)klen) == 0) {
			uint32_t vlen = ent_len[i] - (uint32_t)klen - 1U;
			if (vlen >= out_sz)
				vlen = (uint32_t)out_sz - 1U;
			bw_memcpy(out, kv + klen + 1U, vlen);
			out[vlen] = '\0';
			return 0;
		}
	}
	return 1;
}

static int env_write_items(char *const items[], int n_items, char *msg, size_t msg_sz);

/* Count "bootm" command tokens in env `o`. The bootweb chain starts with one
 * bootm (bootweb itself); a second bootm means U-Boot's next step will boot
 * the kernel that BootWeb loaded into FIT_LOAD_ADDR. */
int zxbw_env_o_boots_kernel(void)
{
	char o[ZXBW_ENV_VALUE_MAX];
	const char *p;
	int n = 0;

	if (zxbw_env_get("o", o, sizeof(o)) != 0)
		return 0;
	for (p = o; *p; p++) {
		if (p[0] == 'b' && bw_strncmp(p, "bootm", 5) == 0) {
			n++;
			if (n >= 2)
				return 1;
			p += 4;
		}
	}
	return 0;
}

/* Drop kernel recipe keys; no record means stock OEM system (no third-party
 * kernel to load). Keeps every other env variable verbatim. */
int zxbw_env_clear_recipe(void)
{
	uint32_t ent_off[ENV_MAX_ENTRIES], ent_len[ENV_MAX_ENTRIES];
	char *items[ENV_MAX_ENTRIES];
	int n, i, ni = 0, removed = 0;

	if (env_load_live(ent_off, ent_len, &n) < 0)
		return -1;
	for (i = 0; i < n; i++) {
		const char *kv = (const char *)&s_env_buf[ent_off[i]];
		int kl = env_item_keylen(kv);

		if ((kl == 6 && bw_memcmp(kv, "kstart", 6) == 0) ||
		    (kl == 4 && bw_memcmp(kv, "klen", 4) == 0) ||
		    (kl == 5 && bw_memcmp(kv, "kmode", 5) == 0) ||
		    (kl == 6 && bw_memcmp(kv, "ustart", 6) == 0) ||
		    (kl == 4 && bw_memcmp(kv, "ulen", 4) == 0) ||
		    (kl == 5 && bw_memcmp(kv, "rsize", 5) == 0) ||
		    (kl == 6 && bw_memcmp(kv, "dstart", 6) == 0) ||
		    (kl == 4 && bw_memcmp(kv, "dlen", 4) == 0)) {
			removed = 1;
			continue;
		}
		items[ni++] = (char *)kv;
	}
	if (!removed)
		return 0;
	return env_write_items(items, ni, NULL, 0);
}

/* Rebuild the env image from an array of NUL-terminated "key=value" strings
 * into s_env_new, then write and read it back by write_verified_env_block(). */
static int env_write_items(char *const items[], int n_items, char *msg, size_t msg_sz)
{
	uint32_t dst_off;
	int i, blk = env_live_block(), npages;

	if (blk < 0) {
		if (msg) bsnprintf(msg, msg_sz, "没有可用的 U-Boot env 块");
		return -1;
	}
	bw_memset(s_env_new, 0xff, NAND_BLOCK_SIZE);
	dst_off = 4U;
	for (i = 0; i < n_items; i++) {
		if (env_append_pair(s_env_new, &dst_off, NULL, 0, items[i],
				    (uint32_t)bw_strlen(items[i])) != 0) {
			if (msg) bsnprintf(msg, msg_sz, "env 空间不足，无法写入");
			return -1;
		}
	}
	npages = write_verified_env_block((uint32_t)blk, s_env_new, dst_off, msg, msg_sz);
	return (npages < 0) ? -1 : 0;
}

int zxbw_env_list(char *out, size_t out_sz)
{
	uint32_t ent_off[ENV_MAX_ENTRIES], ent_len[ENV_MAX_ENTRIES];
	int n, i;
	size_t pos = 0;

	if (env_load_live(ent_off, ent_len, &n) < 0)
		return -1;
	for (i = 0; i < n; i++) {
		uint32_t len = ent_len[i];
		if (pos + len + 1U > out_sz)
			return -1;
		bw_memcpy(out + pos, &s_env_buf[ent_off[i]], len);
		pos += len;
		out[pos++] = '\0';
	}
	return (int)pos;
}

int zxbw_env_set(const char *key, const char *value, char *msg, size_t msg_sz)
{
	uint32_t ent_off[ENV_MAX_ENTRIES], ent_len[ENV_MAX_ENTRIES];
	char *items[ENV_MAX_ENTRIES + 2];
	static char kv_new[8U + ZXBW_ENV_VALUE_MAX];
	int n, i, ni = 0, found = 0;
	int klen = (int)bw_strlen(key);

	if (!env_key_valid(key, (uint32_t)klen) ||
	    !env_value_valid(value, (uint32_t)bw_strlen(value))) {
		if (msg) bsnprintf(msg, msg_sz, "env 变量名或值非法(值上限 %u 字节)", ZXBW_ENV_VALUE_MAX);
		return -1;
	}
	if (env_load_live(ent_off, ent_len, &n) < 0) {
		if (msg) bsnprintf(msg, msg_sz, "env 块读取或 CRC 校验失败，拒绝写入");
		return -1;
	}
	/* No saveenv/sv hook: bootcmd is stock and do_settings() is never reached
	 * before `run o`, so writing a key never needs a companion variable. */
	bsnprintf(kv_new, sizeof(kv_new), "%s=%s", key, value);
	for (i = 0; i < n; i++) {
		const char *e = (const char *)&s_env_buf[ent_off[i]];
		int kl = env_item_keylen(e);
		if (kl == klen && bw_memcmp(e, key, (uint32_t)klen) == 0) {
			items[ni++] = kv_new;
			found = 1;
		} else {
			items[ni++] = (char *)e; /* NUL-terminated inside s_env_buf */
		}
	}
	if (!found)
		items[ni++] = kv_new;
	return env_write_items(items, ni, msg, msg_sz);
}

/* ---------- Syzygy o 链自动迁移 ----------
 * 他的引导链 env: o=run m6_a; run m6_b, m6_go=...; go 81000000 wps。
 * 迁移版镜像 (0x81000000 基址) 被他的链 `go` 进入时 argv 带 "wps"
 * (main.c 检测, 自家 bootm 链无此参数), 此处把 env 的 o 重写为我们的
 * 安装期链并删除全部 m6_* 变量。bootzpon 名槽补丁两家同款无需处理;
 * bootcmd 保持原厂值不动 (run o 失败时落回原厂引导兜底)。写回经
 * write_verified_env_block 逐页回读校验; 成功后调用方 soc_reset 重启,
 * 下次开机起 U-Boot 读到新 env, 纯我们的引导。 */
static const char SYZYGY_ENV_PREFIX[] = "m6_";
static const char BW_O_CHAIN_INSTALL[] =
	"nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000";

int syzygy_env_migrate(char *msg_buf, size_t msg_sz)
{
	uint32_t ent_off[ENV_MAX_ENTRIES], ent_len[ENV_MAX_ENTRIES];
	char *items[ENV_MAX_ENTRIES + 2];
	const size_t pfx_len = bw_strlen(SYZYGY_ENV_PREFIX);
	int n, i, ni = 0, found_m6 = 0, found_o = 0;

	if (env_load_live(ent_off, ent_len, &n) < 0) {
		if (msg_buf)
			bsnprintf(msg_buf, msg_sz, "env 块读取或 CRC 校验失败，拒绝迁移");
		return -1;
	}
	for (i = 0; i < n; i++) {
		const char *e = (const char *)&s_env_buf[ent_off[i]];
		int kl = env_item_keylen(e);

		/* 删除他的 m6_* 全套链变量 */
		if (kl >= (int)pfx_len &&
		    bw_memcmp(e, SYZYGY_ENV_PREFIX, pfx_len) == 0) {
			found_m6 = 1;
			continue;
		}
		/* o 变量原位替换为我们的链 */
		if (kl == 1 && e[0] == 'o') {
			items[ni++] = (char *)BW_O_CHAIN_INSTALL;
			found_o = 1;
			continue;
		}
		items[ni++] = (char *)e; /* NUL-terminated inside s_env_buf */
	}
	if (!found_m6)
		return 0; /* 非 Syzygy 布局 (或已迁移过), 无事可做 */
	if (!found_o)
		items[ni++] = (char *)BW_O_CHAIN_INSTALL;

	bprintf("[BootWeb] Syzygy o-chain (m6_*) detected -> migrating env...\n");
	if (env_write_items(items, ni, msg_buf, msg_sz) != 0)
		return -1;
	bprintf("[BootWeb] env migrated: o -> our chain, m6_* removed.\n");
	return 1;
}

/* ---------- Syzygy 引导还原（B 槽镜像复制回 A 槽 + 重建他的 env） ----------
 * 迁移时只覆盖了 A 槽 (blk14 起) 并改写 env，B 槽 (blk17-18) 原样未动。
 * 还原 = 校验 B 槽仍是他家 uImage（头魔数 + 头 CRC + load=ep=0x81000000
 * + 数据 CRC）→ 整槽读入内存 → 擦写复制回 A 槽（逐页回读校验）→
 * 一次重建 env：删除我们的引导链与私有状态（o/kstart/klen/kmode/
 * zmode/zflags），追加他家完整 o 链与 m6_* 变量（值逐字取自他家
 * U-Boot 二进制内嵌 env 定义）。bootcmd 原厂值与 bootzpon 名槽补丁
 * 两家一致，不动。成功后调用方安排重启，开机即回到他家引导。 */
#define SYZYGY_A_START_BLK	14U	/* 0x1c0000, 他家 A 槽 */
#define SYZYGY_B_START_BLK	17U	/* 0x220000, 他家 B 槽 */
#define SYZYGY_SLOT_BLKS	2U	/* 每槽 2 块 = 256 KiB */
#define SYZYGY_SLOT_BYTES	(SYZYGY_SLOT_BLKS * NAND_BLOCK_SIZE)
#define SYZYGY_IMG_BASE		0x81000000U
/* 跳坏块搜索上限 (U-Boot nand read/write 对称跳坏块, 读写按同一路径):
 * A 槽 blk14..16 —— 故意不含 blk17+, A 区坏块过多(好块不足 2 块)时
 * 直接报错, 绝不让 A 的紧凑写入越界冲掉 B 槽他家备份镜像;
 * B 槽 blk17..19 —— 不越 blk20 (env 区)。 */
#define SYZYGY_A_SPAN_BLKS	3U
#define SYZYGY_B_SPAN_BLKS	3U

static const char *const SYZYGY_ENV_ITEMS[] = {
	"o=run m6_a; run m6_b",
	"m6_ra=nand read 89200000 1c0000 40000",
	"m6_rb=nand read 89200000 220000 40000",
	"m6_v=bootm start 89200000",
	"m6_l=bootm loados",
	"m6_go=dcache flush; icache flush; go 81000000 wps",
	"m6_a=run m6_ra m6_v m6_l m6_go",
	"m6_b=run m6_rb m6_v m6_l m6_go",
};
#define SYZYGY_ENV_NR_ITEMS \
	(sizeof(SYZYGY_ENV_ITEMS) / sizeof(SYZYGY_ENV_ITEMS[0]))

/* 跳坏块整槽读取: 与他家 U-Boot `nand read` (nand_read_skip_bad) 对称 ——
 * 从 start_blk 起, 坏块跳过, 好块数据紧凑读满 SYZYGY_SLOT_BYTES。
 * 他家链将来读该槽走的正是同一条物理块序列, 数据一一对应。 */
static int syzygy_read_slot(uint32_t start_blk, uint32_t max_span, uint8_t *buf,
			    char *msg_buf, size_t msg_sz, const char *tag)
{
	uint32_t got = 0, i;
	uint32_t blk = start_blk;

	for (i = 0; i < max_span && got < SYZYGY_SLOT_BYTES; i++, blk++) {
		uint32_t p;

		if (nand_block_is_bad(blk))
			continue;
		for (p = 0; p < NAND_PAGES_PER_BLK && got < SYZYGY_SLOT_BYTES; p++) {
			if (nand_read_page(blk, p, buf + got) != 0) {
				bsnprintf(msg_buf, msg_sz, "读取 %s块 %u 失败",
					  tag, blk);
				return -1;
			}
			got += NAND_PAGE_SIZE;
		}
	}
	if (got < SYZYGY_SLOT_BYTES) {
		bsnprintf(msg_buf, msg_sz,
			  "%s区域 (blk%u..%u) 好块不足，无法读出整槽镜像",
			  tag, start_blk, start_blk + max_span - 1U);
		return -1;
	}
	return 0;
}

/* 跳坏块整槽写入: 从 start_blk 起, 坏块跳过, 把 buf 紧凑写进好块
 * (与他家 U-Boot 读取路径对称), 逐页回读校验; 写不满说明好块不足。
 * blk 位于镜像窗口内, 由授权钩子逐块放行。 */
static int syzygy_write_slot(uint32_t start_blk, uint32_t max_span,
			     const uint8_t *buf,
			     char *msg_buf, size_t msg_sz, const char *tag)
{
	static uint8_t vpg[NAND_PAGE_SIZE];
	uint32_t done = 0, i;
	uint32_t blk = start_blk;

	for (i = 0; i < max_span && done < SYZYGY_SLOT_BYTES; i++, blk++) {
		uint32_t p;

		if (nand_block_is_bad(blk))
			continue;
		hw_bootweb_img_allow(blk);
		if (nand_erase_block(blk) != 0) {
			hw_bootweb_img_disallow();
			bsnprintf(msg_buf, msg_sz, "擦除 %s块 %u 失败", tag, blk);
			return -1;
		}
		for (p = 0; p < NAND_PAGES_PER_BLK && done < SYZYGY_SLOT_BYTES; p++) {
			if (nand_write_page(blk, p, buf + done) != 0) {
				hw_bootweb_img_disallow();
				bsnprintf(msg_buf, msg_sz, "写入 %s失败 (%u:%u)",
					  tag, blk, p);
				return -1;
			}
			if (nand_read_page(blk, p, vpg) != 0 ||
			    bw_memcmp(buf + done, vpg, NAND_PAGE_SIZE) != 0) {
				hw_bootweb_img_disallow();
				bsnprintf(msg_buf, msg_sz, "校验 %s失败 (%u:%u)",
					  tag, blk, p);
				return -1;
			}
			done += NAND_PAGE_SIZE;
		}
		hw_bootweb_img_disallow();
	}
	if (done < SYZYGY_SLOT_BYTES) {
		bsnprintf(msg_buf, msg_sz,
			  "%s区域 (blk%u..%u) 好块不足，无法容纳整槽镜像",
			  tag, start_blk, start_blk + max_span - 1U);
		return -1;
	}
	return 0;
}

/* 他家 uImage 校验: 魔数 / 头 CRC / 他家基址 / 数据 CRC。
 * 通过返回 payload 长度 (ih_size), 失败返回 -1 并在 msg_buf 给出原因。 */
static int syzygy_validate_uimage(const uint8_t *buf, char *msg_buf, size_t msg_sz)
{
	uint8_t hdr[64];
	uint32_t ih_size, hcrc_stored, hcrc_calc, dcrc_stored, dcrc_calc;

	bw_memcpy(hdr, buf, 64U);
	if (be32_r(hdr + 0) != 0x27051956U) {
		bsnprintf(msg_buf, msg_sz, "镜像不是 uImage 格式");
		return -1;
	}
	/* 镜像名鉴别: 本引导镜像名为 BOOTWEB_IH_NAME ("G7615 BootWeb")。
	 * 迁移后 A 区坏块多时, 我们的迁移镜像可能被溢写进 B 区 —— 与他家
	 * 镜像同基址 0x81000000, 从头部分辨不出, 用镜像名挡住, 避免把
	 * 自己的镜像当他家备份还原 (还原后会被他的链再次加载触发重迁移)。 */
	if (bw_memcmp(buf + 32U, BOOTWEB_IH_NAME, BOOTWEB_IH_NAME_LEN) == 0) {
		bsnprintf(msg_buf, msg_sz,
			  "这是本引导自己的镜像 (%s)，不是他家备份", BOOTWEB_IH_NAME);
		return -1;
	}
	hcrc_stored = be32_r(hdr + 4U);
	bw_memset(hdr + 4U, 0, 4U);
	hcrc_calc = crc32_ieee(hdr, 64U);
	if (hcrc_calc != hcrc_stored) {
		bsnprintf(msg_buf, msg_sz, "镜像头部 CRC 校验失败");
		return -1;
	}
	if (be32_r(hdr + 16U) != SYZYGY_IMG_BASE ||
	    be32_r(hdr + 20U) != SYZYGY_IMG_BASE) {
		bsnprintf(msg_buf, msg_sz, "镜像基址不是他家 0x81000000");
		return -1;
	}
	ih_size = be32_r(hdr + 12U);
	if (ih_size < 4096U || ih_size > SYZYGY_SLOT_BYTES - 64U) {
		bsnprintf(msg_buf, msg_sz, "镜像长度字段异常 (%u 字节)", ih_size);
		return -1;
	}
	dcrc_stored = be32_r(hdr + 24U);
	dcrc_calc = crc32_ieee(buf + 64U, ih_size);
	if (dcrc_calc != dcrc_stored) {
		bsnprintf(msg_buf, msg_sz, "镜像数据 CRC 校验失败");
		return -1;
	}
	return (int)ih_size;
}

int syzygy_restore_boot(const uint8_t *img, uint32_t img_len,
			char *msg_buf, size_t msg_sz)
{
	static uint8_t slot_buf[SYZYGY_SLOT_BYTES];
	static const char *const drop_keys[] = {
		"o", "kstart", "klen", "kmode", "ustart", "ulen", "rsize",
		"zmode", "zflags",
	};
	uint32_t ent_off[ENV_MAX_ENTRIES], ent_len[ENV_MAX_ENTRIES];
	uint32_t d;
	char *items[ENV_MAX_ENTRIES + SYZYGY_ENV_NR_ITEMS];
	int n, i, ni = 0, dropped, ok_a = 0, ok_b = 0;

	/* 1. 取镜像。NAND 读写跳坏块（与他家 U-Boot nand_read_skip_bad 对称），
	 * 无需槽区固定块全好。
	 * 上传模式 (img 非空) = 全新安装: 校验后 A/B 双槽尽力写入, 任一槽
	 * 成功即可用（他的链 m6_a/m6_b 顺序尝试）, 供此前从未装过他家引导
	 * 的设备; 常规还原 (img 为空) = 只认 B 槽 —— 迁移后 A 槽是我们自己
	 * 的迁移镜像, 头部与他家镜像同基址无法区分, 拿它当源会在 env 恢复
	 * 后被他的链再次加载触发自动迁移死循环。 */
	if (img != NULL) {
		if (img_len < 64U + 4096U || img_len > SYZYGY_SLOT_BYTES) {
			bsnprintf(msg_buf, msg_sz,
				  "上传镜像大小无效 (%u 字节，需 4 KiB ~ 256 KiB)",
				  img_len);
			return -1;
		}
		bw_memset(slot_buf, 0xff, sizeof(slot_buf));
		bw_memcpy(slot_buf, img, img_len);
		if (syzygy_validate_uimage(slot_buf, msg_buf, msg_sz) < 0)
			return -1;

		ok_a = syzygy_write_slot(SYZYGY_A_START_BLK, SYZYGY_A_SPAN_BLKS,
					 slot_buf, msg_buf, msg_sz, "A 槽") == 0;
		if (ok_a)
			bprintf("[BootWeb] Syzygy slot A written (%u bytes payload).\n",
				img_len - 64U);
		ok_b = syzygy_write_slot(SYZYGY_B_START_BLK, SYZYGY_B_SPAN_BLKS,
					 slot_buf, msg_buf, msg_sz, "B 槽") == 0;
		if (ok_b)
			bprintf("[BootWeb] Syzygy slot B written.\n");
		if (!ok_a && !ok_b)
			return -1;	/* msg_buf 已带最后一个槽的失败原因 */
		if (!ok_a || !ok_b)
			bprintf("[BootWeb] Syzygy single-slot install (one region short of good blocks).\n");
	} else {
		/* 常规还原只认 B 槽（迁移时的原样备份）。B 里的镜像还必须
		 * 确是他家的: A 区坏块多时我们的迁移镜像可能被溢写进 B 区,
		 * 同基址, 由 syzygy_validate_uimage 的镜像名鉴别挡下。 */
		char why[80];
		int rc = -1;

		if (syzygy_read_slot(SYZYGY_B_START_BLK, SYZYGY_B_SPAN_BLKS,
				     slot_buf, msg_buf, msg_sz, "B 槽") == 0)
			rc = syzygy_validate_uimage(slot_buf, msg_buf, msg_sz);
		if (rc < 0) {
			bsnprintf(why, sizeof(why), "%s", msg_buf);
			bsnprintf(msg_buf, msg_sz,
				  "B 槽 (blk17-18) 不能作为他家备份源：%s。可在此界面选择他家镜像文件，走「全新安装」写入",
				  why);
			return -1;
		}
		/* A 区好块够才回写 A (B→A); 坏块过多则不动 A, 仅恢复 env,
		 * 他的链 m6_a 读 A 失败后由 m6_b 从 B 槽引导 */
		ok_a = syzygy_write_slot(SYZYGY_A_START_BLK, SYZYGY_A_SPAN_BLKS,
					 slot_buf, msg_buf, msg_sz, "A 槽") == 0;
		bprintf("[BootWeb] Syzygy slot B -> A %s.\n",
			ok_a ? "copied" :
			       "skipped (A short of good blocks), env-only restore");
	}

	/* 2. 重建 env: 删我们的链与私有状态, 追加他家全套变量 */
	if (env_load_live(ent_off, ent_len, &n) < 0) {
		bsnprintf(msg_buf, msg_sz, "env 块读取或 CRC 校验失败，拒绝写入");
		return -1;
	}
	for (i = 0; i < n; i++) {
		const char *e = (const char *)&s_env_buf[ent_off[i]];
		int kl = env_item_keylen(e);

		dropped = 0;
		if (kl >= 3 && bw_memcmp(e, "m6_", 3) == 0)
			dropped = 1;	/* 他家变量下面统一重新追加 */
		for (d = 0; d < sizeof(drop_keys) / sizeof(drop_keys[0]); d++) {
			if (kl == (int)bw_strlen(drop_keys[d]) &&
			    bw_memcmp(e, drop_keys[d], bw_strlen(drop_keys[d])) == 0) {
				dropped = 1;
				break;
			}
		}
		if (!dropped)
			items[ni++] = (char *)e;
	}
	for (i = 0; i < (int)SYZYGY_ENV_NR_ITEMS; i++)
		items[ni++] = (char *)SYZYGY_ENV_ITEMS[i];
	if (env_write_items(items, ni, msg_buf, msg_sz) != 0)
		return -1;

	bprintf("[BootWeb] Syzygy env restored (o + m6_*), reboot to take effect.\n");
	if (img != NULL) {
		if (ok_a)
			bsnprintf(msg_buf, msg_sz,
				  "Syzygy 引导安装完成（镜像已写入 A/B 双槽，env 已重建），重启后生效");
		else
			bsnprintf(msg_buf, msg_sz,
				  "Syzygy 引导安装完成（A 槽 blk14-16 好块不足，仅写入 B 槽；env 已重建），重启后生效。注意：A 区若残留本引导旧镜像，他家链 m6_a 会优先加载——标准版基址不同会引导失败，迁移版会自动迁回本引导");
	} else {
		bsnprintf(msg_buf, msg_sz,
			  ok_a ?
			  "Syzygy 引导还原完成（B 槽镜像已回写 A 槽，env 已重建），重启后生效" :
			  "Syzygy 引导还原完成（A 区坏块过多未回写 A，仅恢复 env，他的链将从 B 槽引导），重启后生效");
	}
	return 0;
}

int zxbw_env_replace(const char *text, size_t len, char *msg, size_t msg_sz)
{
	uint32_t ent_off[ENV_MAX_ENTRIES], ent_len[ENV_MAX_ENTRIES];
	char *items[ENV_MAX_ENTRIES + 2];
	int n, i, ni = 0, have_eth = 0, have_bootcmd = 0;
	const char *old_eth = NULL;
	size_t pos = 0;

	/* Parse incoming NUL-separated key=value pairs, validating each. */
	while (pos < len && ni < (int)ENV_MAX_ENTRIES) {
		const char *kv = text + pos;
		size_t remain = len - pos, kvlen = 0;
		while (kvlen < remain && kv[kvlen] != '\0')
			kvlen++;
		if (kvlen == 0 || kvlen == remain)
			break;
		{
			int kl = env_item_keylen(kv);
			if (kl < 0 || !env_value_valid(kv + kl + 1, (uint32_t)(kvlen - kl - 1))) {
				if (msg) bsnprintf(msg, msg_sz, "env 文本第 %d 项格式或字符非法", ni + 1);
				return -1;
			}
			if (kl == 7 && bw_memcmp(kv, "ethaddr", 7) == 0) have_eth = 1;
			else if (kl == 7 && bw_memcmp(kv, "bootcmd", 7) == 0) have_bootcmd = 1;
		}
		items[ni++] = (char *)kv; /* caller buffer is NUL-separated already */
		pos += kvlen + 1;
	}
	if (ni == 0 || !have_bootcmd) {
		if (msg) bsnprintf(msg, msg_sz, "env 文本必须至少包含 bootcmd");
		return -1;
	}

	/* Refuse to overwrite a CRC-invalid block; remember MAC so an operator
	 * editing the text cannot drop the hardware identity. */
	if (env_load_live(ent_off, ent_len, &n) < 0) {
		if (msg) bsnprintf(msg, msg_sz, "env 块读取或 CRC 校验失败，拒绝写入");
		return -1;
	}
	for (i = 0; i < n; i++) {
		const char *e = (const char *)&s_env_buf[ent_off[i]];
		int kl = env_item_keylen(e);
		if (!old_eth && kl == 7 && bw_memcmp(e, "ethaddr", 7) == 0) old_eth = e;
	}
	if (!have_eth && old_eth)
		items[ni++] = (char *)old_eth;

	return env_write_items(items, ni, msg, msg_sz);
}

int zxbw_env_export(uint8_t *dst, size_t dst_sz)
{
	uint32_t p;
	int blk = env_live_block();

	if (dst_sz < NAND_BLOCK_SIZE || blk < 0)
		return -1;
	for (p = 0; p < NAND_PAGES_PER_BLK; p++)
		if (nand_read_page((uint32_t)blk, p, dst + p * NAND_PAGE_SIZE) != 0)
			return -1;
	return 0;
}

/* Export the whole env region as a skipnand image, exactly the order U-Boot
 * sees it through nand_read_skip_bad(): good physical blocks are compacted
 * into image blocks 0..N in order, bad blocks take no slot, tail padded 0xff.
 * The active env block (first good physical block) is therefore always image
 * block 0, so a saved image restores to a first-good-block on any chip. */
int zxbw_env_export_full(uint8_t *dst, size_t dst_sz)
{
	uint32_t i, p, o = 0U;

	if (dst_sz < ZXBW_ENV_IMAGE_SIZE)
		return -1;
	bw_memset(dst, 0xff, ZXBW_ENV_IMAGE_SIZE);
	for (i = 0U; i < MTD1_ENV_NR_BLKS; i++) {
		uint32_t blk = MTD1_ENV_START_BLK + i;
		uint8_t *out;
		if (nand_block_is_bad(blk))
			continue;
		out = dst + (size_t)o * NAND_BLOCK_SIZE;
		for (p = 0U; p < NAND_PAGES_PER_BLK; p++)
			if (nand_read_page(blk, p, out + (size_t)p * NAND_PAGE_SIZE) != 0)
				return -1;
		o++;
	}
	return 0;
}

/* Flash a 512 KiB skipnand env image back to blocks MTD1_ENV_START_BLK..+N.
 * Image block 0..N-1 are written to the first N good physical blocks in order
 * -- the same order U-Boot reads them back. Safety: refuse any image without
 * at least one CRC-valid env block BEFORE erasing, so a random file cannot
 * brick the env area; every written page is read back and compared. */
int zxbw_env_import_full(const uint8_t *src, size_t len, char *msg, size_t msg_sz)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t i, p, in = 0U, valid = 0U, skipped = 0U, written = 0U;

	if (len != ZXBW_ENV_IMAGE_SIZE) {
		if (msg) bsnprintf(msg, msg_sz,
				  "env 镜像大小必须是 %u 字节（4 块 × 128 KiB），收到 %u 字节",
				  (unsigned)ZXBW_ENV_IMAGE_SIZE, (unsigned)len);
		return -1;
	}
	/* Pre-flight: at least one image block must carry a valid U-Boot env CRC. */
	for (i = 0U; i < MTD1_ENV_NR_BLKS; i++) {
		const uint8_t *b = src + (size_t)i * NAND_BLOCK_SIZE;
		if (is_page_all_ff(b))
			continue;
		if (le32_r(b) == crc32_ieee(b + 4, NAND_BLOCK_SIZE - 4U))
			valid++;
	}
	if (valid == 0U) {
		if (msg) bsnprintf(msg, msg_sz,
				  "镜像中没有合法的 env 块（4 字节 CRC 全部不符），拒绝刷写");
		return -1;
	}

	for (i = 0U; i < MTD1_ENV_NR_BLKS; i++) {
		uint32_t blk = MTD1_ENV_START_BLK + i;
		const uint8_t *blk_in;
		if (nand_block_is_bad(blk)) {
			skipped++;
			continue;
		}
		blk_in = src + (size_t)in * NAND_BLOCK_SIZE;
		in++;
		if (nand_erase_block(blk) != 0) {
			if (msg) bsnprintf(msg, msg_sz, "擦除 env 块 %u 失败", blk);
			return -1;
		}
		if (is_page_all_ff(blk_in)) {
			/* Image had fewer good blocks than this chip: keep it erased. */
			if (nand_read_page(blk, 0, pg) != 0 || !is_page_all_ff(pg)) {
				if (msg) bsnprintf(msg, msg_sz, "env 块 %u 擦除校验失败", blk);
				return -1;
			}
			continue;
		}
		for (p = 0U; p < NAND_PAGES_PER_BLK; p++) {
			if (nand_write_page(blk, p, blk_in + (size_t)p * NAND_PAGE_SIZE) != 0) {
				if (msg) bsnprintf(msg, msg_sz, "写入 env 块 %u 页 %u 失败", blk, p);
				return -1;
			}
		}
		for (p = 0U; p < NAND_PAGES_PER_BLK; p++) {
			if (nand_read_page(blk, p, pg) != 0 ||
			    bw_memcmp(pg, blk_in + (size_t)p * NAND_PAGE_SIZE, NAND_PAGE_SIZE) != 0) {
				if (msg) bsnprintf(msg, msg_sz, "校验 env 块 %u 页 %u 失败", blk, p);
				return -1;
			}
		}
		written++;
	}
	if (msg) bsnprintf(msg, msg_sz, "env 整区刷写完成（写入好块 %u，跳过坏块 %u）",
			   written, skipped);
	return 0;
}

static int verify_zte_part_on_flash(uint32_t start_blk)
{
	static uint8_t hdr_buf[2U * NAND_PAGE_SIZE];
	uint32_t blk;

	for (blk = start_blk; blk < start_blk + 8U && blk < NAND_TOTAL_BLOCKS; blk++) {
		uint32_t hdr_off, base, calc, stored, i;

		if (nand_block_is_bad(blk))
			continue;
		if (nand_read_page(blk, 0, hdr_buf) != 0 ||
		    nand_read_page(blk, 1, hdr_buf + NAND_PAGE_SIZE) != 0)
			return 0;

		if (le32_r(hdr_buf + 0) != 0x99999999U ||
		    le32_r(hdr_buf + 4) != 0x44444444U ||
		    le32_r(hdr_buf + 8) != 0x55555555U ||
		    le32_r(hdr_buf + 12) != 0xaaaaaaaaU)
			return 0;

		hdr_off = le32_r(hdr_buf + 16);
		if (hdr_off > 0x400U)
			return 0;

		base = hdr_off + 0x14U;
		calc = crc32_ieee(hdr_buf + base, 204U);
		stored = le32_r(hdr_buf + base + 204U);
		if (calc != stored)
			return 0;

		for (i = 0x200U; i < sizeof(hdr_buf); i++) {
			if (hdr_buf[i] != 0xffU)
				return 1;
		}
		return 0;
	}
	return 0;
}

static int verify_oem_k1_on_flash(void)
{
	return verify_zte_part_on_flash(hw_oem_kernel1_blk());
}

int oem_k1_is_valid(void)
{
	return verify_oem_k1_on_flash();
}

static const char *maybe_normalize_g7615_orig(const char *orig_val, uint32_t orig_len,
					      char *scratch, size_t scratch_sz,
					      int *normalized)
{
	static const char pat[] = "root=/dev/mtdblock13";
	uint32_t plen = (uint32_t)(sizeof(pat) - 1U);
	uint32_t i;

	*normalized = 0;
	if (!mem_contains(orig_val, orig_len, pat) ||
	    verify_zte_part_on_flash(hw_oem_kernel2_blk()) ||
	    (size_t)orig_len + 1U > scratch_sz)
		return orig_val;

	bw_memcpy(scratch, orig_val, orig_len);
	scratch[orig_len] = '\0';
	for (i = 0; i + plen <= orig_len; i++) {
		if (bw_memcmp(scratch + i, pat, plen) == 0) {
			scratch[i + plen - 1U] = '2';
			*normalized = 1;
			break;
		}
	}
	return scratch;
}

/* 从 o 链文本解析引导选项: 先匹配 5 种标准模板 (2x2+1 中合法组合),
 * 不匹配 (手动编辑链) 返回 -1 并默认 web + o 链 bootm。 */
int uboot_ochain_parse(const char *o, int *read_mode, int *web_bootm)
{
	static const uint8_t tab[5][2] = {
		{ ZXBW_READ_PRE, 0 }, { ZXBW_READ_PRE, 1 },
		{ ZXBW_READ_POST, 0 },
		{ ZXBW_READ_WEB, 0 }, { ZXBW_READ_WEB, 1 }
	};
	char expect[320];
	int i;

	if (read_mode)
		*read_mode = ZXBW_READ_WEB;
	if (web_bootm)
		*web_bootm = 0;
	if (!o)
		return -1;
	for (i = 0; i < 5; i++) {
		if (build_ochain(expect, sizeof(expect), tab[i][0], tab[i][1]) == 0 &&
		    bw_strcmp(o, expect) == 0) {
			if (read_mode)
				*read_mode = tab[i][0];
			if (web_bootm)
				*web_bootm = tab[i][1];
			return 0;
		}
	}
	/* 兼容旧版未加 `setenv bootargs;` 前缀的 bootweb 链 (含初装只启 BootWeb 链) */
	if (bw_strcmp(o, "nand read 0x8e000000 0x1c0000 0x40000; "
			  "bootm 0x8e000000") == 0) {
		if (read_mode)
			*read_mode = ZXBW_READ_WEB;
		if (web_bootm)
			*web_bootm = 1;
		return 0;
	}
	if (bw_strcmp(o, "mw.l 0x88000000 0; "
			  "nand read 0x88000000 $(kstart) $(klen); "
			  "nand read 0x8e000000 0x1c0000 0x40000; "
			  "bootm 0x8e000000") == 0) {
		if (read_mode)
			*read_mode = ZXBW_READ_PRE;
		if (web_bootm)
			*web_bootm = 1;
		return 0;
	}
	return -1;
}

/* 读 env `o` 解析当前引导方式 (不依赖 state 记录)。 */
int uboot_env_o_mode(int *read_mode, int *web_bootm)
{
	static char cur[ZXBW_ENV_VALUE_MAX];

	if (zxbw_env_get("o", cur, sizeof(cur)) != 0)
		return uboot_ochain_parse(NULL, read_mode, web_bootm);
	return uboot_ochain_parse(cur, read_mode, web_bootm);
}

/* 只读比较: o 链文本是否等于按引导选项生成的模板。 */
int uboot_ochain_is(const char *o_text, int read_mode, int web_bootm)
{
	char expect[320];

	if (!o_text)
		return 0;
	if (build_ochain(expect, sizeof(expect), read_mode, web_bootm) != 0)
		return 0;
	return (bw_strcmp(o_text, expect) == 0) ? 1 : 0;
}

/* 只读检查: env `o` 是否等于按引导选项生成的 o 链模板。
 * U-Boot 本次开机已读走旧 env, 刚写入的 o 链下次开机才生效 —— 此函数
 * 返回 0 时(刚写入未生效/写入失败/被外部改回)开机链不得直接交回, 须由
 * BootWeb 本次自己读内核后再交回。 */
int uboot_env_ochain_ok(int read_mode, int web_bootm)
{
	static char cur[ZXBW_ENV_VALUE_MAX];

	if (zxbw_env_get("o", cur, sizeof(cur)) != 0)
		return 0;
	return uboot_ochain_is(cur, read_mode, web_bootm);
}

/* 设置引导方式: 仅重写 env `o` (链形态即引导选项, 不写 state)。
 *   READ_WEB : BootWeb 自己读内核 (FIT/UBI 均可);
 *   READ_PRE : 启动 BootWeb 前 o 链 `nand read ... $(kstart) $(klen)`;
 *   READ_POST: BootWeb 交回后 o 链 `nand read ...; setenv bootargs; bootm`
 *              (web_bootm 强制 0, post 只能由 o 链 bootm);
 *   web_bootm=0: 交回 o 链末尾 bootm; web_bootm=1: BootWeb 读入后直接 bootm。
 * bootcmd 始终不动(保持原厂值)。 */
int uboot_env_apply_boot_mode(int read_mode, int web_bootm)
{
	char o_val[320];
	char emsg[128];

	if (read_mode != ZXBW_READ_WEB && read_mode != ZXBW_READ_PRE &&
	    read_mode != ZXBW_READ_POST)
		return -1;
	web_bootm = web_bootm ? 1 : 0;
	if (read_mode == ZXBW_READ_POST)
		web_bootm = 0;
	if (build_ochain(o_val, sizeof(o_val), read_mode, web_bootm) != 0)
		return -1;

	emsg[0] = '\0';
	if (zxbw_env_set("o", o_val, emsg, sizeof(emsg)) != 0) {
		bprintf("[BootWeb] boot mode: env o write failed: %s\n", emsg);
		return -1;
	}
	ubi_invalidate_cache();
	bprintf("[BootWeb] boot mode: read=%d web_bootm=%d (env o updated)\n",
		read_mode, web_bootm);
	return 0;
}

static int write_verified_good_blocks(uint32_t start_blk, uint32_t nr_blks,
				      const uint8_t *img, uint32_t write_bytes,
				      const char *tag, char *msg_buf, size_t msg_sz)
{
	static uint8_t vpg[NAND_PAGE_SIZE];
	static uint8_t pad_pg[NAND_PAGE_SIZE];
	uint32_t i, off = 0, good_done = 0;

	for (i = 0; i < nr_blks; i++) {
		uint32_t blk = start_blk + i;
		uint32_t p;

		if (nand_block_is_bad(blk))
			continue;

		if (nand_erase_block(blk) != 0) {
			led_set(GPIO_LED_WAN, 1);
			bsnprintf(msg_buf, msg_sz, "擦除 %s 物理块 %u 失败", tag, blk);
			return -1;
		}

		for (p = 0; p < NAND_PAGES_PER_BLK && off < write_bytes; p++) {
			uint32_t rem = write_bytes - off;
			uint32_t take = (rem >= NAND_PAGE_SIZE) ? NAND_PAGE_SIZE : rem;
			const uint8_t *src_pg;

			if (take == NAND_PAGE_SIZE) {
				src_pg = img + off;
			} else {
				bw_memset(pad_pg, 0xff, NAND_PAGE_SIZE);
				bw_memcpy(pad_pg, img + off, take);
				src_pg = pad_pg;
			}

			if (!is_page_all_ff(src_pg)) {
				if (nand_write_page(blk, p, src_pg) != 0) {
					led_set(GPIO_LED_WAN, 1);
					bsnprintf(msg_buf, msg_sz, "写入 %s 失败 (%u:%u)",
						  tag, blk, p);
					return -1;
				}
				if (nand_read_page(blk, p, vpg) != 0 ||
				    bw_memcmp(src_pg, vpg, NAND_PAGE_SIZE) != 0) {
					led_set(GPIO_LED_WAN, 1);
					bsnprintf(msg_buf, msg_sz, "校验 %s 失败 (%u:%u)",
						  tag, blk, p);
					return -1;
				}
			}
			off += take;
		}

		good_done++;
		if ((good_done & 15U) == 0U)
			led_set(GPIO_LED_WAN, (int)((good_done >> 4) & 1U));
		if ((good_done & 63U) == 0U)
			bprintf("[BootWeb] Restore %s progress: %u blocks\n", tag, good_done);
	}
	led_set(GPIO_LED_WAN, 1);
	return 0;
}

/* padnand: 镜像与分区整片等大，物理块 i 的数据固定在镜像偏移 i*BLOCK。
   好块按绝对偏移写（保留坏块占位），坏块跳过；全 FF 页跳过不写。 */
static int write_verified_padded_blocks(uint32_t start_blk, uint32_t nr_blks,
					const uint8_t *img, uint32_t img_len,
					const char *tag, char *msg_buf, size_t msg_sz)
{
	static uint8_t vpg[NAND_PAGE_SIZE];
	uint32_t i, good_done = 0;

	for (i = 0; i < nr_blks; i++) {
		uint32_t blk = start_blk + i;
		uint32_t base = i * NAND_BLOCK_SIZE;
		uint32_t p;

		if (base + NAND_BLOCK_SIZE > img_len)
			break; /* 镜像不足整片，剩余块保持不动 */
		if (nand_block_is_bad(blk))
			continue; /* 坏块位在镜像里是 FF，跳过即可 */
		if (nand_erase_block(blk) != 0) {
			led_set(GPIO_LED_WAN, 1);
			bsnprintf(msg_buf, msg_sz, "擦除 %s 物理块 %u 失败", tag, blk);
			return -1;
		}
		for (p = 0; p < NAND_PAGES_PER_BLK; p++) {
			const uint8_t *src_pg = img + base + p * NAND_PAGE_SIZE;
			if (!is_page_all_ff(src_pg)) {
				if (nand_write_page(blk, p, src_pg) != 0) {
					led_set(GPIO_LED_WAN, 1);
					bsnprintf(msg_buf, msg_sz, "写入 %s 失败 (%u:%u)", tag, blk, p);
					return -1;
				}
				if (nand_read_page(blk, p, vpg) != 0 ||
				    bw_memcmp(src_pg, vpg, NAND_PAGE_SIZE) != 0) {
					led_set(GPIO_LED_WAN, 1);
					bsnprintf(msg_buf, msg_sz, "校验 %s 失败 (%u:%u)", tag, blk, p);
					return -1;
				}
			}
		}
		good_done++;
		if ((good_done & 63U) == 0U)
			bprintf("[BootWeb] Restore %s (pad) progress: %u blocks\n", tag, good_done);
	}
	led_set(GPIO_LED_WAN, 1);
	return 0;
}

/* oob: 镜像每页 (page + spare) 字节交错；ZX279132 是 SPI-NAND，spare = 128 B，
   故 stride = 2048 + 128 = 2176。spare 前两字节是出厂坏块标记（非 FF 即坏块）。
   写入只取每页前 NAND_PAGE_SIZE 主区字节、按物理块绝对偏移写，spare 不回写
   （原厂备份工具不支持 dumpall，spare 通常恒 FF）。镜像标记坏块或目标坏块都跳过。 */
static int write_verified_oob_blocks(uint32_t start_blk, uint32_t nr_blks,
				     const uint8_t *img, uint32_t stride, uint32_t img_len,
				     const char *tag, char *msg_buf, size_t msg_sz)
{
	static uint8_t vpg[NAND_PAGE_SIZE];
	uint32_t img_block = NAND_PAGES_PER_BLK * stride; /* 64 * 2176 = 139264 */
	uint32_t i, good_done = 0;

	for (i = 0; i < nr_blks; i++) {
		uint32_t blk = start_blk + i;
		size_t base = (size_t)i * img_block;
		uint32_t p;

		if (base + img_block > img_len)
			break; /* 镜像不足整片，剩余块保持不动 */

		/* 镜像里 spare 前两页的首字节非 FF => 镜像认为该块是坏块，跳过。 */
		if (img[base + NAND_PAGE_SIZE] != 0xffU ||
		    img[base + stride + NAND_PAGE_SIZE] != 0xffU)
			continue;
		if (nand_block_is_bad(blk))
			continue; /* 目标块本身是坏块 */
		if (nand_erase_block(blk) != 0) {
			led_set(GPIO_LED_WAN, 1);
			bsnprintf(msg_buf, msg_sz, "擦除 %s 物理块 %u 失败", tag, blk);
			return -1;
		}
		for (p = 0; p < NAND_PAGES_PER_BLK; p++) {
			const uint8_t *src_pg = img + base + (size_t)p * stride;
			if (!is_page_all_ff(src_pg)) {
				if (nand_write_page(blk, p, src_pg) != 0) {
					led_set(GPIO_LED_WAN, 1);
					bsnprintf(msg_buf, msg_sz, "写入 %s 失败 (%u:%u)", tag, blk, p);
					return -1;
				}
				if (nand_read_page(blk, p, vpg) != 0 ||
				    bw_memcmp(src_pg, vpg, NAND_PAGE_SIZE) != 0) {
					led_set(GPIO_LED_WAN, 1);
					bsnprintf(msg_buf, msg_sz, "校验 %s 失败 (%u:%u)", tag, blk, p);
					return -1;
				}
			}
		}
		good_done++;
		if ((good_done & 63U) == 0U)
			bprintf("[BootWeb] Restore %s (oob) progress: %u blocks\n", tag, good_done);
	}
	led_set(GPIO_LED_WAN, 1);
	return 0;
}

static int uboot_env_restore_oem(char *msg_buf, size_t msg_sz)
{
	uint32_t env_blk = 0;
	int found_blk = 0;
	uint32_t p, off, dst_off;
	uint32_t stored_crc, calc_crc;
	uint32_t ent_off[128], ent_len[128];
	int n = 0, i, wrote_bootcmd = 0, npages;
	const char *orig_val = get_oem_bootcmd_fallback();
	uint32_t orig_val_len = (uint32_t)bw_strlen(orig_val);
	static char norm_orig[512];
	int orig_norm = 0;

	for (env_blk = MTD1_ENV_START_BLK;
	     env_blk < MTD1_ENV_START_BLK + MTD1_ENV_NR_BLKS; env_blk++) {
		if (!nand_block_is_bad(env_blk)) {
			found_blk = 1;
			break;
		}
	}
	if (!found_blk) {
		bsnprintf(msg_buf, msg_sz, "未找到可用的 U-Boot 环境变量块");
		return -1;
	}

	for (p = 0; p < NAND_PAGES_PER_BLK; p++) {
		if (nand_read_page(env_blk, p, s_env_buf + p * NAND_PAGE_SIZE) != 0) {
			bsnprintf(msg_buf, msg_sz, "读取 U-Boot 环境变量失败 (%u:%u)", env_blk, p);
			return -1;
		}
	}

	stored_crc = le32_r(s_env_buf);
	calc_crc = crc32_ieee(s_env_buf + 4, NAND_BLOCK_SIZE - 4U);
	if (stored_crc != calc_crc) {
		bsnprintf(msg_buf, msg_sz, "U-Boot 环境变量区 CRC 校验异常，已中止修改");
		return -1;
	}

	off = 4;
	while (off < NAND_BLOCK_SIZE && s_env_buf[off] != 0U &&
	       s_env_buf[off] != 0xffU && n < 128) {
		uint32_t end = off;
		while (end < NAND_BLOCK_SIZE && s_env_buf[end] != 0U)
			end++;
		if (end >= NAND_BLOCK_SIZE) {
			bsnprintf(msg_buf, msg_sz, "U-Boot 环境变量区格式异常");
			return -1;
		}
		ent_off[n] = off;
		ent_len[n] = end - off;
		if (ent_len[n] > 13U &&
		    bw_strncmp((const char *)&s_env_buf[off], "bootcmd_orig=", 13) == 0) {
			orig_val = (const char *)&s_env_buf[off + 13U];
			orig_val_len = ent_len[n] - 13U;
		}
		n++;
		off = end + 1U;
	}

	orig_val = maybe_normalize_g7615_orig(orig_val, orig_val_len,
					      norm_orig, sizeof(norm_orig), &orig_norm);
	orig_val_len = (uint32_t)bw_strlen(orig_val);
	(void)orig_norm;

	bw_memset(s_env_new, 0xff, NAND_BLOCK_SIZE);
	dst_off = 4;
	for (i = 0; i < n; i++) {
		const char *kv = (const char *)&s_env_buf[ent_off[i]];
		uint32_t len = ent_len[i];

		/* Drop all BootWeb-owned env variables on uninstall. In particular
		 * `o` MUST be removed: a leftover bootzpon hook runs `run o;bootzpon`,
		 * and a defined `o` would still boot into BootWeb. With `o` undefined
		 * that step is a no-op and `;bootzpon` falls through to the OEM path. */
		if ((len >= 2U && bw_strncmp(kv, "o=", 2) == 0) ||
		    (len >= 5U && bw_strncmp(kv, "boff=", 5) == 0) ||
		    (len >= 7U && bw_strncmp(kv, "kstart=", 7) == 0) ||
		    (len >= 5U && bw_strncmp(kv, "klen=", 5) == 0) ||
		    (len >= 6U && bw_strncmp(kv, "kmode=", 6) == 0) ||
		    (len >= 7U && bw_strncmp(kv, "ustart=", 7) == 0) ||
		    (len >= 5U && bw_strncmp(kv, "ulen=", 5) == 0) ||
		    (len >= 6U && bw_strncmp(kv, "rsize=", 6) == 0) ||
		    (len >= 6U && bw_strncmp(kv, "zmode=", 6) == 0) ||
		    (len >= 7U && bw_strncmp(kv, "zflags=", 7) == 0) ||
		    (len >= 3U && bw_strncmp(kv, "sv=", 3) == 0) ||
		    (len >= 10U && bw_strncmp(kv, "ethrotate=", 10) == 0) ||
		    (len >= 8U && bw_strncmp(kv, "oemboot=", 8) == 0) ||
		    (len >= 13U && bw_strncmp(kv, "bootcmd_orig=", 13) == 0))
			continue;

		if (len >= 8U && bw_strncmp(kv, "bootcmd=", 8) == 0) {
			if (!wrote_bootcmd) {
				if (env_append_pair(s_env_new, &dst_off, "bootcmd=", 8U,
						    orig_val, orig_val_len) != 0) {
					bsnprintf(msg_buf, msg_sz, "U-Boot 环境变量空间不足");
					return -1;
				}
				wrote_bootcmd = 1;
			}
			continue;
		}

		if (len >= 7U && bw_strncmp(kv, "ethact=", 7) == 0) {
			static const char eth_str[] = "ethact=eth0";
			if (env_append_pair(s_env_new, &dst_off, NULL, 0, eth_str,
					    (uint32_t)(sizeof(eth_str) - 1U)) != 0) {
				bsnprintf(msg_buf, msg_sz, "U-Boot 环境变量空间不足");
				return -1;
			}
			continue;
		}

		if (len == 16U && bw_strncmp(kv, "serverip=0.0.0.0", 16) == 0) {
			static const char srv_str[] = "serverip=192.168.1.100";
			if (env_append_pair(s_env_new, &dst_off, NULL, 0, srv_str,
					    (uint32_t)(sizeof(srv_str) - 1U)) != 0) {
				bsnprintf(msg_buf, msg_sz, "U-Boot 环境变量空间不足");
				return -1;
			}
			continue;
		}

		if (env_append_pair(s_env_new, &dst_off, NULL, 0, kv, len) != 0) {
			bsnprintf(msg_buf, msg_sz, "U-Boot 环境变量空间不足");
			return -1;
		}
	}
	if (!wrote_bootcmd) {
		if (env_append_pair(s_env_new, &dst_off, "bootcmd=", 8U,
				    orig_val, orig_val_len) != 0) {
			bsnprintf(msg_buf, msg_sz, "U-Boot 环境变量空间不足");
			return -1;
		}
	}

	npages = write_verified_env_block(env_blk, s_env_new, dst_off, msg_buf, msg_sz);
	if (npages < 0)
		return -1;

	bprintf("[BootWeb] Restored OEM U-Boot env (blk=%u, %d pages)\n", env_blk, npages);
	return 0;
}

int mtd_restore_partition(uint32_t mtd_idx, const uint8_t *img, size_t img_len,
			  int mode, char *msg_buf, size_t msg_sz)
{
	uint32_t cnt = 0, start_blk, nr_blks, i, good_cnt = 0;
	uint32_t good_sz, part_sz, write_sz;
	uint32_t stride = 0, page_cnt, img_stride;
	int use_padded = 0, use_oob = 0;
	const struct mtd_info_entry *tbl = get_mtd_table(&cnt);
	int rc;

	if (mtd_idx < FIRST_RESTORABLE_MTD_IDX || mtd_idx >= cnt) {
		bsnprintf(msg_buf, msg_sz,
			  "仅允许还原 mtd%u 及之后的可恢复分区（mtd0/mtd1 u-boot 受保护，恢复原厂请点击下方按钮）",
			  FIRST_RESTORABLE_MTD_IDX);
		return -1;
	}

	start_blk = tbl[mtd_idx].offset / NAND_BLOCK_SIZE;
	nr_blks = tbl[mtd_idx].size / NAND_BLOCK_SIZE;
	part_sz = tbl[mtd_idx].size;
	for (i = 0; i < nr_blks; i++) {
		if (!nand_block_is_bad(start_blk + i))
			good_cnt++;
	}
	good_sz = good_cnt * NAND_BLOCK_SIZE;

	if (good_cnt == 0U) {
		bsnprintf(msg_buf, msg_sz, "mtd%u 没有可用好块，无法还原", mtd_idx);
		return -1;
	}

	/* 整片页数，用于 oob stride 判别。SPI-NAND spare 通常是 128 B，
	   但兼容 64 B 的导出工具：两种 stride 都接受，按文件大小精确匹配。 */
	page_cnt = nr_blks * NAND_PAGES_PER_BLK;

	/* mode: 1=padnand(整片等大补FF) 2=skipnand(紧凑跳坏块)
	   3=oob(每页 page+spare 交错) 0=按大小自动 */
	if (mode == 1) {
		use_padded = 1;
		write_sz = part_sz;
	} else if (mode == 2) {
		use_padded = 0;
		/* skipnand 是紧凑镜像：按好块顺序写，写到分区结束（好块用尽）自然停止。
		   允许等大(part_sz)文件强制按此模式写——尾部多为 FF/空闲，写不进去无妨。 */
		write_sz = (uint32_t)img_len;
	} else if (mode == 3) {
		use_oob = 1;
		/* 优先 128 B spare（SPI-NAND），再试 64 B；都匹配则取精确值 */
		if (img_len == (size_t)(page_cnt * (NAND_PAGE_SIZE + 128U)))
			stride = NAND_PAGE_SIZE + 128U;
		else if (img_len == (size_t)(page_cnt * (NAND_PAGE_SIZE + 64U)))
			stride = NAND_PAGE_SIZE + 64U;
		else {
			stride = NAND_PAGE_SIZE + 128U; /* 用于报错提示 */
			bsnprintf(msg_buf, msg_sz,
				  "oob 镜像大小不匹配：上传 %u 字节，期望 %u 字节（SPI-NAND 每页 2048+128）或 %u 字节（2048+64）",
				  (unsigned)img_len,
				  page_cnt * (NAND_PAGE_SIZE + 128U),
				  page_cnt * (NAND_PAGE_SIZE + 64U));
			return -1;
		}
		write_sz = img_len;
	} else {
		/* 自动判别：oob(每页 page+spare) > 分区 > skipnand(紧凑)。
		   oob 尺寸严格大于 part_sz，与 padnand 判别不冲突。 */
		img_stride = (uint32_t)(img_len / page_cnt);
		if (img_len == (size_t)part_sz) {
			use_padded = 1;
			write_sz = part_sz;
		} else if (img_len == (size_t)good_sz) {
			use_padded = 0;
			write_sz = good_sz;
		} else if (img_len % page_cnt == 0U &&
			   (img_stride == NAND_PAGE_SIZE + 128U ||
			    img_stride == NAND_PAGE_SIZE + 64U)) {
			use_oob = 1;
			stride = img_stride;
			write_sz = img_len;
		} else {
			/* 尺寸落在紧凑与整片之间时按紧凑镜像处理，能写多少写多少 */
			use_padded = 0;
			write_sz = (uint32_t)img_len;
		}
	}

	if (use_padded || use_oob) {
		/* padnand / oob 必须严格等大（含整片占位 / 交错 spare） */
		if (img_len != (size_t)write_sz) {
			bsnprintf(msg_buf, msg_sz,
				  "镜像大小与 %s 模式不匹配：上传 %u 字节，期望 %u 字节（整片 %u 字节）",
				  use_oob ? "oob" : "padnand",
				  (unsigned)img_len, (unsigned)write_sz,
				  (unsigned)part_sz);
			return -1;
		}
	} else if (img_len == 0U || img_len > (size_t)part_sz) {
		/* skipnand 紧凑镜像：不超过分区即可。好块用尽即到分区结束，
		   尾部写不进去的数据（多为 FF / 空闲）忽略，不强求等于 good_sz。 */
		bsnprintf(msg_buf, msg_sz,
			  "skipnand 镜像大小不匹配：上传 %u 字节，需大于 0 且不超过分区 %u 字节",
			  (unsigned)img_len, (unsigned)part_sz);
		return -1;
	}

	/* padnand 的坏块位必须真是 FF，避免把垃圾写进坏块占位（校验整片尾部无意义，
	   这里逐块检查坏块对应的镜像位置）。skipnand 无占位，跳过此检查。 */
	if (use_padded) {
		for (i = 0; i < nr_blks; i++) {
			uint32_t blk = start_blk + i;
			if (!nand_block_is_bad(blk))
				continue;
			{
				size_t j, base = (size_t)i * NAND_BLOCK_SIZE;
				for (j = 0; j < NAND_BLOCK_SIZE; j++) {
					if (img[base + j] != 0xffU) {
						bsnprintf(msg_buf, msg_sz,
							  "mtd%u 物理块 %u 是坏块，但镜像对应位置不是 FF（不是有效的 padnand 镜像？）",
							  mtd_idx, blk);
						return -1;
					}
				}
			}
		}
	}

	bprintf("[BootWeb] Restoring mtd%u (%s), %u bytes (%u good blocks, mode=%s)...\n",
		mtd_idx, tbl[mtd_idx].name, write_sz, good_cnt,
		use_oob ? "oob" : (use_padded ? "padnand" : "skipnand"));

	nand_set_restore_unlock(1);
	if (use_oob)
		rc = write_verified_oob_blocks(start_blk, nr_blks, img, stride, write_sz,
					      tbl[mtd_idx].name, msg_buf, msg_sz);
	else if (use_padded)
		rc = write_verified_padded_blocks(start_blk, nr_blks, img, write_sz,
						  tbl[mtd_idx].name, msg_buf, msg_sz);
	else
		rc = write_verified_good_blocks(start_blk, nr_blks, img, write_sz,
						tbl[mtd_idx].name, msg_buf, msg_sz);
	nand_set_restore_unlock(0);

	ubi_invalidate_cache();
	if (rc != 0)
		return -1;

	{
		struct zxbw_state st;
		if (zxbw_load_state(&st) == 0 && (st.reserved0 & ZXBW_FLAG_UBI_REBUILT)) {
			st.reserved0 &= (uint8_t)~ZXBW_FLAG_UBI_REBUILT;
			zxbw_save_state(&st);
		}
	}

	/* 按主区实际写入量报告：oob 不含 spare；skipnand 好块用尽即停，尾部未写的不算 */
	{
		uint32_t report_sz = use_oob ? (good_cnt * NAND_BLOCK_SIZE) : write_sz;
		if (!use_padded && !use_oob && img_len > (size_t)good_sz) {
			uint32_t tail_sz = (uint32_t)img_len - good_sz;
			bsnprintf(msg_buf, msg_sz,
				  "mtd%u (%s) 还原成功 (%u KiB, skipnand)；尾部 %u KiB 空数据未写入（好块用尽）",
				  mtd_idx, tbl[mtd_idx].name, good_sz / 1024U, tail_sz / 1024U);
		} else {
			bsnprintf(msg_buf, msg_sz, "mtd%u (%s) 还原并校验成功 (%u KiB, %s)",
				  mtd_idx, tbl[mtd_idx].name, report_sz / 1024U,
				  use_oob ? "oob" : (use_padded ? "padnand" : "skipnand"));
		}
	}
	return 0;
}

/* 恢复引导为「安装 BootWeb 时的原厂引导」——用于「分区刷写」把原厂分区
 * (mtd7 kernel1 / mtd8 等) 刷回后, 把之前刷 OpenWrt 时补全的自定义 o 链复位。
 *
 * 只把 env `o` 写回安装时初始值 (bootweb-only, 不读/不 bootm 内核):
 *   nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000
 * BootWeb 本体 (mtd1 blk14-19)、bootzpon 劫持、zmode 全部保留。下次
 * 开机经劫持 `run o` 只进 BootWeb; BootWeb 探测到原厂 kernel1 有效即交回
 * 原厂系统 (main.c 的 oem_k1_is_valid 分支), 不会再去 bootm 已不存在的
 * 第三方内核。同时删除 kstart/klen/kmode 内核读法记录: 按「参数无记录 =
 * 未装第三方(原厂)」语义, 下次恢复台「启动已安装系统」直接退出交回原厂。
 * 将来重刷第三方时由 record_kernel_recipe 重新写入。
 * 不自动重启 —— 分区刷写场景可能还要继续操作, 由前端提示用户手动重启。 */
int bootweb_restore_boot_oem(char *msg_buf, size_t msg_sz)
{
	static const char o_install[] =
		"nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000";
	char envmsg[128];

	if (zxbw_env_set("o", o_install, envmsg, sizeof(envmsg)) != 0) {
		bsnprintf(msg_buf, msg_sz,
			  "恢复引导失败：env o 写入被拒（%s）", envmsg);
		return -1;
	}
	(void)zxbw_env_clear_recipe();
	bsnprintf(msg_buf, msg_sz,
		  "已把引导链恢复为安装 BootWeb 时的原厂引导（env o 只进 BootWeb，不再读/启第三方内核），并已清空内核读法记录（kstart/klen/kmode）；BootWeb 与 bootzpon 劫持均保留。请点击左侧「重启」，BootWeb 将检测原厂内核并进入原厂系统。");
	return 0;
}

int bootweb_restore_oem_boot(char *msg_buf, size_t msg_sz, int restore_saveenv)
{
	int saveenv_state = 0; /* 0: kept/not requested, 1: restored, 2: restore failed */

	if (!verify_oem_k1_on_flash()) {
		bsnprintf(msg_buf, msg_sz,
			  "安全拦截：检测到原厂主系统 kernel1 内核头无效，无法恢复原厂引导！");
		return -1;
	}

	/* Optional: try to undo the bootzpon slot hook BEFORE touching env.
	 * Already-original is a no-op success. A failure MUST NOT abort the uninstall:
	 * the restore below removes env `o`/kstart/klen/kmode and restores the OEM
	 * bootcmd, so even if the slot still says "run o;bootzpon", `run o` is a
	 * no-op with o undefined and `;bootzpon` falls through to the stock path. */
	if (restore_saveenv) {
		int hook_state = -1;
		if (bk_bootzpon_hook(2, &hook_state) == 0)
			saveenv_state = 1;
		else
			saveenv_state = 2;
	}

	/* Restore the OEM U-Boot env (removes o/kstart/klen/kmode, restores bootcmd). mtd6 is NOT
	 * erased here: with the OEM bootcmd restored it is never booted again, and
	 * users normally already restored/cleared it (it is usually empty). */
	if (uboot_env_restore_oem(msg_buf, msg_sz) != 0)
		return -1;

	if (saveenv_state == 1)
		bsnprintf(msg_buf, msg_sz,
			  "已卸载 BootWeb 并恢复原厂 U-Boot 引导（已还原 bootzpon 劫持、还原原厂 env），设备正在重启进入原厂系统...");
	else if (saveenv_state == 2)
		bsnprintf(msg_buf, msg_sz,
			  "已卸载 BootWeb 并恢复原厂 U-Boot 引导（已还原原厂 env，但还原 bootzpon 劫持失败：劫持仍保留；env 已无 o 变量，run o 为空操作、不影响启动，可稍后用刷机工具撤销劫持），设备正在重启进入原厂系统...");
	else
		bsnprintf(msg_buf, msg_sz,
			  "已卸载 BootWeb 并恢复原厂 U-Boot 引导（保留 bootzpon 劫持，已还原原厂 env），设备正在重启进入原厂系统...");
	return 0;
}
