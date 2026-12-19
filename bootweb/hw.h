/* SPDX-License-Identifier: GPL-2.0 */
#ifndef BOOTWEB_HW_H
#define BOOTWEB_HW_H

#include <stdint.h>
#include <stddef.h>

/* Memory map */
#define FIT_LOAD_ADDR		0x88000000UL
#define FIT_MAX_SIZE		0x03000000UL /* 48 MiB */
#define FORCE_WEB_MAGIC_ADDR	0x8df00000UL
#define FORCE_WEB_MAGIC		0x5742585aU  /* "ZXBW" LE */

#define UPLOAD_BUF_ADDR		0x90000000UL
#define UPLOAD_MAX_SIZE		(96UL * 1024 * 1024)
#define RESTORE_MAX_SIZE	(100UL * 1024 * 1024)
#define SYNTH_UBI_ADDR		0x96000000UL
#define SYNTH_UBI_MAX_SIZE	(108UL * 1024 * 1024)

/* UBI erase-count header magic "UBI#" (shared: probe in hw.c, writer in ubi_flash.c) */
#define UBI_EC_MAGIC		0x55424923U

/* SoC MMIO bases */
#define SYSCTRL_BASE		0x10e00000UL
#define LSP0CRPM_BASE		0x10d00000UL
#define UART0_BASE		0x10d0d000UL
#define SPIFC_BASE		0x10d0f000UL
#define GPIO_BASE		0x10d10000UL
#define TOPCRM_BASE		0x10e10000UL
#define PINMUX1_BASE		0x10e20000UL
#define LSP1CRPM_BASE		0x14f00000UL
#define MDIO_BASE		0x14f01000UL
#define EFUSE_BASE		0x14f0d000UL
#define PON_BASE		0x17000000UL
#define PP_BASE			0x18000000UL
#define PPU_CFG_BASE		0x18080000UL
#define PPU_INS_BASE		0x18090000UL
#define NPPT_BASE		0x19000000UL
#define IDM_BASE		0x19280000UL
#define SW_BASE			0x1a000000UL

/* G7615 GPIOs (buttons/LEDs active-low, phy-rst active-high) */
#define GPIO_BTN_RESET		26	/* gpio1.10 */
#define GPIO_BTN_WLAN		1	/* gpio0.1 */
#define GPIO_BTN_LED		20	/* gpio1.4 (WPS button) */
#define GPIO_LED_POWER		50	/* gpio3.2 */
#define GPIO_LED_PON		29	/* gpio1.13 */
#define GPIO_LED_FAULT		30	/* gpio1.14 (LOS red LED) */
#define GPIO_LED_WAN		23	/* gpio1.7 (NET LED) */
#define GPIO_LED_WLAN		47	/* gpio2.15 */
#define GPIO_PHY_RST		36	/* gpio2.4 */

/* SPI-NAND geometry (256 MiB, 2K page, 64 pages/block = 128 KiB) */
#define NAND_PAGE_SIZE		2048U
#define NAND_OOB_SIZE		64U
#define NAND_PAGES_PER_BLK	64U
#define NAND_BLOCK_SIZE		(NAND_PAGE_SIZE * NAND_PAGES_PER_BLK)
#define NAND_TOTAL_BLOCKS	2048U

/* Partition boundaries (128 KiB block indices) */
#define BOOTWEB_IH_NAME		"G7615 BootWeb"
#define BOOTWEB_IH_NAME_LEN	13U

#define MTD1_UBOOT_START_BLK	0U
#define MTD1_UBOOT_NR_BLKS	24U	/* 0x00000000..0x00300000 */
#define MTD1_ENV_START_BLK	20U	/* 0x00280000 = mtd1 + 0x280000 */
#define MTD1_ENV_NR_BLKS	4U	/* block 20 + bad-block spares 21..23 */

#define MTD3_PTAG_START_BLK	40U	/* 0x00500000 */
#define MTD3_PTAG_NR_BLKS	16U	/* 0x00200000 */

#define MTD6_MW_START_BLK	136U	/* 0x01100000 */
#define MTD6_MW_NR_BLKS		48U	/* 0x00600000 = 6 MiB */

/* 系统刷写写入下限: mtd1 (u-boot) 末尾 = mtd2 "others" 起点。
 * 仅 mtd1 (U-Boot 区) 不可写；其余分区按固件 DTB 声明可写。 */
#define FLASH_WRITE_FLOOR_OFF	0x00300000U
#define KERNEL1_START_BLK	184U	/* 0x01700000 */
#define KERNEL1_NR_BLKS		(MTD8_K2_START_BLK - KERNEL1_START_BLK) /* 320 = 40 MiB mtd7 */
/* mtd1(u-boot, idx0) 含 BTL/U-Boot 代码，永不还原；mtd2..mtd11 (idx1..) 可还原原厂。 */
#define FIRST_RESTORABLE_MTD_IDX 1U	/* others..plugin_data in g_mtd_table_g7615 */

#define MTD8_K2_START_BLK	504U	/* 0x03f00000 */
#define MTD8_K2_NR_BLKS		320U	/* 0x02800000 = 40 MiB */

#define UBI_PART_START_BLK	504U	/* 0x03f00000 */
#define UBI_PART_NR_BLKS	1544U	/* 0x0c100000 = 193 MiB (blocks 504..2047) */

/* ---- 运行时写入布局 (自动识别, bw_layout_init() 启动时解析) ----
 * 固件作者可自定义 DTB fixed-partitions; 我们按固件包内 DTB 自动识别:
 *   kernel 槽 = label kernel > kernel1 > oem_kernel1;
 *   统一 UBI 区 = rootfs+rootfs_data > rootfs > ubi > kernel2/oem_kernel2.
 * 严格按 DTS 声明写: 写区与任何其他声明分区(如 bootmeta/bbt_reserved 或
 *   只读分区)重叠即拒绝; DTS 未声明 bbt 时写区可达 flash 末尾.
 * 红线: 写区不得低于 FLASH_WRITE_FLOOR_OFF(0x300000, mtd1 U-Boot 段末).
 * 布局来源优先级: 固件包内 DTB fixed-partitions 声明(刷写时解析并校验) >
 *   env 记录的完整布局(kstart/klen/ustart/ulen) > 手动锁 > flash 探测 > 老 OEM 默认.
 *   兼容旧 OEM/紧凑手动锁:
 *     OEM:   kern 184+320 块(40MiB), ubi 504..2048 (193MiB)
 *     紧凑:  kern 184+96 块(12MiB),  ubi 280..2048 (221MiB) */
#define UBI_PART_MAX_BLKS	2016U	/* 最大统一 UBI: 2048 - 24(floor) - 8(min kern) */
#define BW_LAYOUT_AUTO		0U	/* 探测 flash 现状 */
#define BW_LAYOUT_OEM		1U
#define BW_LAYOUT_COMPACT	2U
#define BW_LAYOUT_CUSTOM	3U	/* 探测到非预设 UBI 起点(只读展示) */

/* ---- 原厂分区布局变体 (按 U-Boot env 的 vid 识别, 见 hw_partition_vid()) ----
 * 同一颗 ZX279132 (ZXHN G7615 V1) 的不同运营商版本, mtd 分区表不同:
 *   STD  (vid=155 HX5 / vid=141 移动): kernel1=mtd7@0x1700000 40MiB,
 *         kernel2=mtd8@0x3f00000, UBI 从 blk504 起; 11 分区。
 *   TELE (vid=91 电信 CT): 分区号不按地址排序 ——
 *         mtd8=dbus@0x1500000, kernel1=mtd9@0x1700000 48MiB,
 *         kernel2=mtd10@0x4700000 48MiB (UBI 从 blk568 起),
 *         framework=mtd6@0x7700000 / framework1=mtd7@0x8700000 (各16MiB),
 *         plugin_data=mtd11@0x9700000 104MiB, bbt_reserved=blk2040 1MiB;
 *         rootfs1/rootfs2 是 kernel1/kernel2 内子分区(mtd12/13), 不单列。
 *   UNIC (vid=141 联通 G7615, 产品串 ZXHN G7610 UNI; 与标准同为 vid=141):
 *         mtd 号序=地址序, 11 裸分区: mtd6=middle@0x1100000 6MiB,
 *         kernel1=mtd7@0x1700000 48MiB, kernel2=mtd8@0x4700000 48MiB
 *         (UBI 从 blk568 起), framework=mtd9/framework1=mtd10 各16MiB,
 *         plugin_data=mtd11@0x9700000 104MiB; rootfs1/2(mtd12/13)不单列。
 * 两版 kernel1 都从 blk184 (0x1700000) 起, 仅标准 40MiB / 其余 48MiB。
 * vid 存于 mtd1 env 的 bootcmd "vid=NNN", BootWeb 只改 `o` 链不改 bootcmd,
 * 刷第三方系统也不动 env。vid=91 -> 电信; vid=141 标准与联通撞号, 需再读
 * kernel1/kernel2 ZTE 包头 +0x180 产品串区分: "ZXHN G7610"=联通,
 * "ZXHN G761x"=标准(读不到头时按标准兜底, 可在网页右上角手动切联通)。 */
#define BW_VID_HX5		155U
#define BW_VID_CMCC		141U
#define BW_VID_TELECOM		91U
#define BW_PT_STD		0U	/* 标准布局: 11 分区 */
#define BW_PT_TELECOM		1U	/* 电信布局: 11 裸分区(号序≠地址序) */
#define BW_PT_UNICOM		2U	/* 联通 G7615 布局: 11 分区, 48M 内核 */

#define ZXBW_LAYOUT_MASK	0x06U	/* reserved0 bits1-2: 0=auto 1=oem 2=compact */
#define ZXBW_LAYOUT_AUTO	0x00U
#define ZXBW_LAYOUT_OEM		0x02U
#define ZXBW_LAYOUT_COMPACT	0x04U
/* 内核读取方式 (由 env `o` 链形态推断, 不占用 state 位):
 *   READ_WEB : BootWeb 自己读内核入 RAM (FIT / UBI 均可);
 *   READ_PRE : o 链在启动 BootWeb 前 `nand read` 内核分区
 *              (仅独立 kernel 分区裸 FIT 有意义);
 *   READ_POST: o 链在 BootWeb 交回后 `nand read 内核分区; bootm`
 *              (仅独立 kernel 分区裸 FIT 有意义, bootm 只能在 o 链);
 * bootm 位置也由链尾 `bootm 0x88000000` 是否存在推断:
 *   有=o 链末尾 bootm (web_bootm=0); 无=BootWeb 读入后直接 bootm (web_bootm=1)。
 * bootcmd 永不改写。 */
#define ZXBW_READ_WEB		0
#define ZXBW_READ_PRE		1
#define ZXBW_READ_POST		2
#define UBI_DEFAULT_SEQ		0x5a584257U

/* 镜像内版本号: 构建时可用 `make dist VERSION=v0.2` 覆盖, 与 GitHub Release tag 对应。
 * 未指定时回退到默认值（当前 release 版本）。 */
#ifndef BOOTWEB_VERSION
#define BOOTWEB_VERSION		"v0.2"
#endif
/* BootWeb uImage window = mtd1 blk14..19 (6 blocks = 768 KiB), the contiguous
 * all-FF run immediately before env (blk20..23, 512 KiB) confirmed on all 5
 * stock mtd1 dumps. blk5..9 is also free but separated by the OEM parameter
 * blocks blk10..13 (ZTE magic) and is not used. Current image limit stays
 * 0x40000 (256 KiB, 2 blocks) so the `o` chain reads 0x40000; the 6-block
 * window is bad-block/expansion headroom (grow the limit AND the `o` read
 * length together later). The `o` chain reads the FIXED offset 0x1c0000:
 * images are written skipnand-style (compacted over good blocks) from the
 * window start and U-Boot's nand_read_skip_bad() skips bad blocks on both
 * sides symmetrically — no boff env variable needed. */
#define BOOTWEB_IMG_START_BLK	14U
#define BOOTWEB_IMG_END_BLK	19U
#define BOOTWEB_IMG_NR_BLKS	6U
#define BOOTWEB_MAX_UIMAGE_SIZE	0x40000U /* 256 KiB now; window holds 768 KiB */

/* BootWeb 镜像链接基址任意: 自家 o 链 plain `bootm` 全程认镜像头, 自升级
 * 按头加载、无需改 env。当前构建两个产物:
 *  0x8f000000 标准版 bootweb-g7615.uImage;
 *  0x81000000 迁移版 bootweb-migrate.uImage —— Syzygy o 链 `go 81000000 wps`
 *  写死跳转的基址, 只有链接在此处的镜像能被他的引导链直接加载。
 * 基址对引导内核无差别 (内核 FIT 在 0x88000000, entry 另有地址),
 * 仅要求不与 FIT 暂存(0x88000000..48MiB)/force-web magic(0x8df00000)/
 * bootweb 读取暂存(0x8e000000)/运行区(0x8f000000) 重叠。内核加载点
 * 0x88000000 与原厂 Stage2 预读 kernel1 的地址相同, 但原厂 FIT 头在
 * +0x240(ZTE 头之后), 由 bootcmd_orig 的 bootm 0x88000240 消费;
 * 本方案的裸 FIT 头直接在 0x88000000, 两者按各自 bootm 地址解析。 */

/* Boot state in mtd6 */
#define ZXBW_STATE_MAGIC	0x5742585aU /* "ZXBW" LE */
#define ZXBW_STATE_VERSION	1U
#define ZXBW_MODE_OWRT		0U
#define ZXBW_MODE_OEM_ONCE	1U
#define ZXBW_MODE_BOOTWEB	2U
#define ZXBW_FLAG_UBI_REBUILT	0x01U
#define ZXBW_BOARD_MASK		0x70U
#define ZXBW_BOARD_G7615	0x30U
#define ZXBW_BOARD_HX5_FM1PRO	0x40U

/* ---- Kernel read recipe (state tail, appended after v1 crc32) ----
 * 刷写系统时把内核的落点与读法固化下来, 下次开机 bootweb 严格按记录把内核
 * 读回 RAM, 而不是靠 flash 探测猜布局。作为 v1 结构尾部的追加字段:
 *   - 主状态(magic..crc32)与其 CRC 覆盖范围 [0..51] 完全不变, 老固件可读;
 *   - 老状态没有 recipe_magic -> 视为未记录 -> 回退到原有探测路径。
 *   - recipe 用独立 CRC 保护, mode 位等主状态变化不影响它。
 * kern_start/kern_len 是字节地址/长度(块对齐), 语义依 read_mode:
 *   RAW_FIT = kernel1 裸 FIT 所在分区的起点/长度;
 *   UBI_VOL = 统一 UBI 区的起点/长度(内核在该区 kernel 卷内, 无稳定字节地址)。 */
#define ZXBW_RECIPE_MAGIC	0x5245434bU /* arbitrary stable marker */
#define ZXBW_KREAD_NONE		0U	/* 无有效记录: 回退探测 */
#define ZXBW_KREAD_UBI_VOL	1U	/* 内核 FIT 在统一 UBI 的 kernel 卷 */
#define ZXBW_KREAD_RAW_FIT	2U	/* kernel1 裸 FIT, 跳坏块逐页读 */
#define ZXBW_RECIPE_CRC_LEN	16U	/* recipe_magic .. recipe_reserved */

struct zxbw_state {
	uint32_t magic;
	uint32_t version;
	uint32_t mode;
	uint8_t  mac[6];
	uint8_t  mac_valid;
	uint8_t  reserved0;
	char     sn[32];
	uint32_t crc32; /* standard IEEE 802.3 CRC32 over bytes [0..51] */
	uint32_t recipe_magic;
	uint32_t kern_start;	/* kernel region byte address (block aligned) */
	uint32_t kern_len;	/* kernel region byte length */
	uint8_t  kern_read_mode;
	uint8_t  recipe_reserved[3];
	uint32_t recipe_crc32; /* CRC32 over the 16 bytes above recipe_crc32 */
};

struct mtd_info_entry {
	const char *name;
	uint32_t offset;
	uint32_t size;
};

/* Assembly helpers (start.S) */
/* Call a U-Boot function with x18=gd restored.
 * fn=target, a0..a3 -> x0..x3, gd -> x18. */
int bw_call_uboot(uintptr_t fn, uintptr_t a0, uintptr_t a1, uintptr_t a2,
		  uintptr_t a3, uintptr_t gd);
void dcache_clean_range(const void *addr, size_t len);
void dcache_inval_range(void *addr, size_t len);
void dcache_clean_inval_range(void *addr, size_t len);
void icache_inval_all(void);
uint64_t read_cntfrq(void);
uint64_t read_cntpct(void);

/* MMIO helpers */
static inline uint32_t mmio_r32(uintptr_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline void mmio_w32(uintptr_t addr, uint32_t val)
{
	*(volatile uint32_t *)addr = val;
}

static inline uint16_t be16_r(const void *p)
{
	const uint8_t *b = (const uint8_t *)p;
	return ((uint16_t)b[0] << 8) | b[1];
}

static inline uint32_t be32_r(const void *p)
{
	const uint8_t *b = (const uint8_t *)p;
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
	       ((uint32_t)b[2] << 8) | b[3];
}

static inline void be32_w(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v >> 24);
	b[1] = (uint8_t)(v >> 16);
	b[2] = (uint8_t)(v >> 8);
	b[3] = (uint8_t)v;
}

static inline uint16_t le16_r(const void *p)
{
	const uint8_t *b = (const uint8_t *)p;
	return (uint16_t)b[0] | ((uint16_t)b[1] << 8);
}

static inline uint32_t le32_r(const void *p)
{
	const uint8_t *b = (const uint8_t *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
	       ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static inline void le32_w(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
	b[2] = (uint8_t)(v >> 16);
	b[3] = (uint8_t)(v >> 24);
}

/* libc-free utility functions (hw.c) */
void *bw_memcpy(void *dst, const void *src, size_t n);
void *bw_memset(void *s, int c, size_t n);
int bw_memcmp(const void *a, const void *b, size_t n);
size_t bw_strlen(const char *s);
int bw_strcmp(const char *a, const char *b);
int bw_strncmp(const char *a, const char *b, size_t n);
void bw_strlcpy(char *dst, const char *src, size_t dstsz);

/* Timer / UART / GPIO / Reset (hw.c) */
void timer_init(void);
void udelay(uint32_t us);
void mdelay(uint32_t ms);
uint64_t get_time_ms(void);

void uart_putc(char c);
void uart_puts(const char *s);
void uart_flush(void);
void bprintf(const char *fmt, ...);
int bsnprintf(char *buf, size_t sz, const char *fmt, ...);

void gpio_init(void);
int gpio_get(uint32_t pin);
int recovery_button_pressed(void);
void gpio_set_output(uint32_t pin, int high);
void led_set(uint32_t pin, int on);
void soc_reset(void);

/* CRC32 & SHA1 (hw.c) */
uint32_t crc32_ieee(const void *data, size_t len);
uint32_t crc32_ubi_raw(uint32_t init, const void *data, size_t len);
void sha1_sum(const void *data, size_t len, uint8_t out[20]);

/* SPI-NAND (hw.c) */
int nand_init(uint8_t id_out[4]);
int nand_block_is_bad(uint32_t block);
int nand_read_page(uint32_t block, uint32_t page, uint8_t *buf);
int nand_erase_block(uint32_t block);
int nand_write_page(uint32_t block, uint32_t page, const uint8_t *buf);
int nand_read_mtd_range(uint32_t mtd_idx, uint32_t offset, uint8_t *out, uint32_t len);
void nand_set_restore_unlock(int allow);
/* Single-block write permit for BootWeb self-update into mtd1 blk14..19.
 * allow() ignores any blk outside that window; disallow() clears it. */
void hw_bootweb_img_allow(uint32_t blk);
void hw_bootweb_img_disallow(void);
/* Stage 2 bootzpon string-slot hook (mtd1 blk3+blk4, exact-match permit only).
 * Rewrites the name slot to "run o;bootzpon" and its two u64 name pointers
 * (+6). action: 0=check (no write), 1=apply, 2=revert. On check,
 * *state_out=0 original / 1 hooked. Returns 0 ok, -1 error/not-found. */
int bk_bootzpon_hook(int action, int *state_out);
const struct mtd_info_entry *get_mtd_table(uint32_t *count);
int hw_is_hx5_fm1pro(void);
const char *hw_get_model_name(void);

/* UBI & Flash manager (ubi_flash.c) */
/* ---- Generic U-Boot env access (bounded, CRC-checked, readback-verified) ----
 * env block lives at mtd1 blk MTD1_ENV_START_BLK (0x280000), 128 KiB/block,
 * CRC32 LE at byte[0] over bytes[4..127], NUL-separated "key=value" pairs.
 * Every write refuses a CRC-invalid live block and reads back before reporting
 * success. The boot chain lives in env `o` (not bootcmd); bootcmd stays OEM.
 * Kernel read facts are persisted as kstart/klen/kmode, also in env. */
#define ZXBW_ENV_VALUE_MAX	1024U
/* Read one variable. Returns 0=found, 1=absent, -1=read/CRC error. */
int zxbw_env_get(const char *key, char *out, size_t out_sz);
/* Rewrite ONE variable, keeping every other pair verbatim. 0=OK. */
int zxbw_env_set(const char *key, const char *value, char *msg, size_t msg_sz);
/* Replace the WHOLE variable list. text is NUL-separated "key=value" pairs;
 * ethaddr is preserved from the live block if omitted. 0=OK. */
int zxbw_env_replace(const char *text, size_t len, char *msg, size_t msg_sz);
/* Serialize all variables as NUL-separated "key=value"; returns byte count
 * (not including the final NUL) or -1 on read/CRC error. */
int zxbw_env_list(char *out, size_t out_sz);
/* Export the raw 128 KiB block (with CRC header) into dst. 0=OK. */
int zxbw_env_export(uint8_t *dst, size_t dst_sz);
/* Export the WHOLE env region: 4 blocks x 128 KiB = 512 KiB (blocks 20..23).
 * skipnand order (matches U-Boot nand_read_skip_bad): good blocks compacted
 * from image block 0, bad blocks take no slot, tail padded 0xff. dst_sz must
 * be >= ZXBW_ENV_IMAGE_SIZE. 0=OK. */
#define ZXBW_ENV_IMAGE_SIZE ((size_t)MTD1_ENV_NR_BLKS * 131072U)
int zxbw_env_export_full(uint8_t *dst, size_t dst_sz);
/* Flash a 512 KiB skipnand env image back to blocks 20..23: image blocks go
 * to the first good physical blocks in order. At least one CRC-valid env
 * block is required before any erase, and every written page is read back.
 * 0=OK. */
int zxbw_env_import_full(const uint8_t *src, size_t len, char *msg, size_t msg_sz);
/* CRC validity of the live env block: 1=valid, 0=invalid/unreadable. */
int zxbw_env_crc_ok(void);
/* env `o` 链在 bootweb 的 bootm 之后是否还有下一段 bootm（即退出恢复台后
 * U-Boot 会继续 bootm 已加载的内核）。1=有下一步 bootm，0=没有（需自行 bootm）。 */
int zxbw_env_o_boots_kernel(void);
/* 删除内核读法记录 (kstart/klen/kmode): 恢复原厂引导后状态回到"未记录"，
 * 表示未装第三方系统，仅退出交回原厂引导。0=成功(或本就没有)。 */
int zxbw_env_clear_recipe(void);

/* 只读检查 env `o` 是否等于按引导选项生成的 o 链模板
 * (read_mode: READ_WEB/READ_PRE/READ_POST; web_bootm: 0=o 链末尾 bootm,
 * 1=BootWeb 直接 bootm)。1=一致。 */
int uboot_env_ochain_ok(int read_mode, int web_bootm);
/* 只读比较给定 o 链文本 (如开机快照) 是否等于按引导选项生成的模板。 */
int uboot_ochain_is(const char *o_text, int read_mode, int web_bootm);
/* 从 o 链文本解析引导选项 (不读 state): 匹配 5 种模板则返回 0 并填
 * read_mode/web_bootm; 不匹配(手动编辑链) 返回 -1 且按 web + o 链 bootm 处理。 */
int uboot_ochain_parse(const char *o_text, int *read_mode, int *web_bootm);
/* 读 env `o` 解析当前引导方式 (无 state 记录)。 */
int uboot_env_o_mode(int *read_mode, int *web_bootm);
/* 设置引导方式: 仅重写 env `o` 链 (不再改 state), bootcmd 始终不动:
 * READ_WEB  BootWeb 自己读内核 (FIT/UBI 均可);
 * READ_PRE  o 链在启动 BootWeb 前 nand read 内核分区 (独立分区裸 FIT);
 * READ_POST o 链在 BootWeb 交回后 nand read 内核分区并 bootm (仅独立分区 FIT);
 * web_bootm=0 BootWeb 交回 o 链末尾 bootm; web_bootm=1 BootWeb 读入后直接 bootm
 * (READ_POST 强制 0)。 */
int uboot_env_apply_boot_mode(int read_mode, int web_bootm);
int zxbw_load_state(struct zxbw_state *st);
int zxbw_save_state(const struct zxbw_state *st);

/* 运行时写入布局 (见 hw.h 顶部 UBI_PART_MAX_BLKS 注释)。
 * g_* 变量在 bw_layout_init() 后有效，全部子系统(写保护/UBI 引擎/引导链)据此工作。 */
extern uint32_t g_kern_start_blk;	/* kernel 分区起始块 */
extern uint32_t g_kern_nr_blks;		/* kernel 分区块数 (严格分区大小, 不含 bootmeta) */
extern uint32_t g_ubi_start_blk;	/* 统一 UBI 区起始块 (= rootfs 起点) */
extern uint32_t g_ubi_nr_blks;		/* 统一 UBI 区块数 (rootfs + rootfs_data, 不含 bbt) */
extern uint32_t g_rootfs_start_blk;	/* rootfs 分区起点 (与 UBI 起点同) */
extern uint32_t g_rootfs_nr_blks;	/* rootfs 分区块数; 无拆分信息时 = UBI 全区 */
extern uint32_t g_rdata_start_blk;	/* rootfs_data 分区起点 (无拆分=0) */
extern uint32_t g_rdata_nr_blks;	/* rootfs_data 分区块数 (无拆分=0) */
extern uint32_t g_ubi_min_good;		/* UBI 区最少好块数 */
void bw_layout_init(void);
int bw_layout_select(uint32_t which);	/* BW_LAYOUT_OEM/COMPACT/AUTO, 持久化; 0=成功 */
/* 按固件包 DTB 声明的分区布局直接应用: kernel 分区 + 统一 UBI 区
 * (rootfs + rootfs_data, rootfs_nr 用于分列显示; 0=整个 UBI 视为 rootfs),
 * 并清除手动锁——下次开机按 env 记录/探测。 */
void bw_layout_set(uint32_t kern_start, uint32_t kern_nr,
		   uint32_t ubi_start, uint32_t ubi_nr, uint32_t rootfs_nr);
/* 原厂分区布局: 从 U-Boot env 的 bootcmd 提取 vid, 映射到标准/电信布局。
 * 返回 vid 数值(155/141/91), 无法识别返回 0。结果缓存, 首次调用时探测。 */
uint32_t hw_partition_vid(void);
/* 当前原厂分区表(按 vid 选择标准 11 项 / 电信 13 项), 供网页分区刷写使用。 */
const struct mtd_info_entry *get_mtd_table(uint32_t *count);
/* 当前布局的 kernel1 起始块(标准/电信均 184), 供 OEM 内核校验使用。 */
uint32_t hw_oem_kernel1_blk(void);
/* 当前布局的 kernel1 块数(标准 320 / 电信 384)。 */
uint32_t hw_oem_kernel1_nr_blks(void);
/* 当前布局的 kernel2/UBI 起始块(标准 504 / 电信 568)。 */
uint32_t hw_oem_kernel2_blk(void);
/* 当前布局是否为电信分区表。 */
int hw_is_telecom_layout(void);
/* 当前布局是否为联通 G7615 分区表(vid=141 + 产品串 ZXHN G7610)。 */
int hw_is_unicom_layout(void);
/* 原厂分区布局手动覆盖(仅本次 BootWeb 运行有效, 重启后回到 vid 自动识别):
 * -1=自动(按 vid+产品串), BW_PT_STD=标准 11 分区, BW_PT_TELECOM=电信 11 分区,
 * BW_PT_UNICOM=联通 11 分区。供分区刷写页右上角手动切换。 */
void hw_set_part_layout_manual(int layout);
int hw_get_part_layout_manual(void);
void zxbw_get_identity(uint8_t mac[6], char sn[32]);
void ubi_invalidate_cache(void);
void ubi_get_status(int *ubi_ready, int *fw_ok, uint32_t *bad_cnt,
		    uint32_t *kernel_bytes, uint32_t *avg_ec);
int ubi_rebuild_partition(char *msg_buf, size_t msg_sz);
int mtd8_check_ubi(uint32_t *bad_cnt, uint32_t *kernel_bytes, uint32_t *avg_ec);
int mtd8_load_fit_to_ram(uintptr_t dst_addr, uint32_t *out_size);
/* Boot fallback: load a bare FIT written raw (skipnand layout) into kernel1
 * (mtd7) to dst, e.g. from a kernel+UBI combo package. -1 if kernel1 does not
 * start with a valid FIT header. */
int kernel1_load_fit_to_ram(uintptr_t dst_addr, uint32_t *out_size);
/* 轻量探测: 内核区起点页 0 是否为合法 FIT 头(FDT 魔数 + totalsize 合理)。
 * 自定义 o 链引导路径开机用, 只读一页, 不做整镜像加载。 */
int kernel1_fit_header_ok(void);
/* RAM boot: validate a bare initramfs FIT, then jump into U-Boot's do_bootm.
 * On success do_bootm never returns; on rejection -1 with msg explaining why.
 * Nothing is written to flash and bootcmd/env are left untouched. */
int fit_validate_initramfs(const uint8_t *fit, size_t fit_len, char *msg_buf, size_t msg_sz);
int bootweb_boot_ram_fit(const uint8_t *fit, size_t fit_len, char *msg_buf, size_t msg_sz);
/* 直接启动已加载到 RAM 的已安装系统内核 FIT（不做 initramfs/ramdisk 限制，
 * 仅校验 FIT 头与长度后调用 U-Boot do_bootm；成功不返回）。 */
int bootweb_boot_installed_fit(const uint8_t *fit, size_t fit_len,
			       char *msg_buf, size_t msg_sz);
int mtd8_flash_image(const uint8_t *img, size_t img_len, int reuse,
		     char *msg_buf, size_t msg_sz);
/* 利用已有 UBI 卷（FIT+SquashFS 两卷布局）：直接以固件 DTS 声明的 UBI
 * 区间 [ubi_start_blk, +ubi_blks) 读取 NAND，核对现存 UBI 是否与该布局
 * 相符（起点/范围/卷表 rootfs 预留==root_lebs/两卷映射完整）。相符则只
 * 擦写旧 rootfs/rootfs_data 映射 PEB 就地更新。probe 返回 1=符合可复用
 * (0=不符, why_buf 给原因)；write 返回 0=完成，1=不符(回退全量重建)，
 * -1=写入出错。 */
int ubi_fit_squash_reuse_probe(uint32_t root_lebs, uint32_t ubi_start_blk,
			       uint32_t ubi_blks, uint32_t *rootfs_res,
			       char *why_buf, size_t why_sz);
int ubi_fit_squash_reuse_write(const uint8_t *root, size_t root_len,
			       uint32_t ubi_start_blk, uint32_t ubi_blks,
			       char *msg_buf, size_t msg_sz);
/* 清空配置（factoryreset 等价）：只把 rootfs_data 卷已映射的 LEB 擦成空闲块，
 * 不动 kernel/rootfs/卷表/本就空闲的 PEB，不重建 UBI、不换固件。返回释放块数
 * 经 *freed 输出；卷表缺失/无 rootfs_data 时返回 -1 并写 msg。 */
int ubi_clear_overlay(uint32_t *freed, char *msg_buf, size_t msg_sz);
/* ---- 固件包上传探测 (只读, 不写 flash / 不改布局) ----
 * 上传后先探测再提示用户: 包类型、内核是否有独立分区(裸 FIT 落 kernel 区)、
 * DTB 声明的写入布局。写入仍由 mtd8_flash_image 执行。 */
#define FWPROBE_UBI	0	/* 内核无独立分区(整块 UBI / FIT+squash 合成卷) */
#define FWPROBE_COMBO	1	/* FIT 内核 + UBI, 内核独立写 kernel 区 */
struct fw_probe {
	int kind;		/* FWPROBE_UBI / FWPROBE_COMBO */
	int has_kernel_part;	/* 1=内核独立分区(自定义 o 链引导可用) */
	int dts;		/* 0=包内 DTB 声明已解析 -1=声明违规(拒绝) 1=无声明 */
	uint32_t kern_start_blk, kern_blks;	/* kernel 分区落点 (严格分区, 不含 bootmeta) */
	uint32_t ubi_start_blk, ubi_blks;	/* 统一 UBI 写入区 (rootfs+rootfs_data, 不含 bbt) */
	uint32_t rootfs_start_blk, rootfs_blks;	/* rootfs 分区 */
	uint32_t rdata_start_blk, rdata_blks;	/* rootfs_data 分区 (0=无拆分) */
	uint32_t kern_mb, ubi_mb;		/* 包内内核 / UBI 镜像写入大小( MiB ) */
	uint32_t rootfs_lebs;		/* FIT+SquashFS: 新 rootfs 卷需要 LEB 数 (0=不适用) */
	uint32_t kern_part_mb, ubi_part_mb;	/* 内核 / 统一 UBI 分区大小( MiB ) */
	uint32_t rootfs_part_mb, rdata_part_mb;	/* rootfs / rootfs_data 分区大小( MiB ) */
	char kern_label[16];	/* 自动识别出的 kernel 槽 DTB label (如 kernel/kernel1) */
	char ubi_label[24];	/* 自动识别出的 UBI 区 DTB label (rootfs+rootfs_data/ubi/kernel2) */
	int kern_in_ubi;	/* 1=kernel 槽只读(原厂保留), 内核在 UBI kernel 卷(不写 kernel 分区) */
	int rdata_dedicated;	/* 1=rootfs 为单卷 linux,ubi + 独立 rootfs_data 分区 */
	int rdata_ubi_ok;	/* 独立 rootfs_data 分区已有有效 UBI + rootfs_data 卷 */
};
int fw_probe_image(const uint8_t *img, size_t img_len,
		   struct fw_probe *pr, char *msg_buf, size_t msg_sz);
int bootweb_self_update(const uint8_t *img, size_t img_len, char *msg_buf, size_t msg_sz);
/* Syzygy o 链自动迁移: env 的 o 含 m6_ 特征时重写为我们的链并删除 m6_*。
 * 返回 1=已迁移(调用方应 soc_reset), 0=非 Syzygy 布局(无需迁移), -1=失败。 */
int syzygy_env_migrate(char *msg_buf, size_t msg_sz);
/* Syzygy 引导还原/全新安装。
 * img 非空 = 全新安装: 上传他家镜像写 A/B 双槽（跳坏块紧凑写, 任一槽
 *   成功即可用, 供此前从未装过他家引导的设备）, 重建他家 env;
 *   本引导自己的镜像 (镜像名相同) 会被拒绝。
 * img 为空 = 常规还原: 只认 B 槽 (blk17-18) 的他家镜像（镜像名鉴别,
 *   挡下因 A 区坏块溢写进 B 的本引导迁移镜像）; A 区好块够才回写 A,
 *   A 区坏块过多则不动 A、仅恢复 env (他的链 m6_a 失败由 m6_b 从 B 引导)。
 * env 重建 = 删我们的私有状态 (o/kstart/klen/kmode/zmode/zflags),
 *   追加他家 o + m6_* 全套。
 * 返回 0=成功(调用方安排重启), -1=失败(未改动任何状态)。 */
int syzygy_restore_boot(const uint8_t *img, uint32_t img_len,
			char *msg_buf, size_t msg_sz);
/* mode: 0=自动(按文件大小) 1=padnand(整片等大补FF) 2=skipnand(紧凑跳坏块) */
int mtd_restore_partition(uint32_t mtd_idx, const uint8_t *img, size_t img_len,
			  int mode, char *msg_buf, size_t msg_sz);
int oem_k1_is_valid(void);
int bootweb_restore_boot_oem(char *msg_buf, size_t msg_sz);
int bootweb_restore_oem_boot(char *msg_buf, size_t msg_sz, int restore_saveenv);

/* ---- Boot-time network recovery window (eth_httpd.c) -------------------
 * 参考 SG350H: 开机窗口期内先把网络建起来, 浏览器 GET /recover 即可激活
 * 恢复服务; 未激活超时则尽力清零网络状态后交回原引导。
 * 网络模式计时: GEPHY 自协商的 2~3s 不计入访问窗口 —— LAN 链路 up 后才开始
 *   BOOTWEB_WINDOW_LINK_MS, 另受 BOOTWEB_WINDOW_HARD_MS 总上限约束(没插网线时
 *   不会无限等)。
 * BOOTWEB_WINDOW_NET=0 退回纯按键窗口(网络静默), 此时用 BOOTWEB_WINDOW_MS。
 * BOOTWEB_WINDOW_QUIESCE_FULL=0 只关 SMAC/BMU, 不把 GEPHY 重新置 PDOWN。 */
#define BOOTWEB_WINDOW_MS	10000U	/* 纯按键模式(网络静默)窗口 */
#define BOOTWEB_WINDOW_LINK_MS	20000U	/* 网络模式: LAN link up 后的可访问窗口 */
#define BOOTWEB_WINDOW_HARD_MS	30000U	/* 网络模式: 总硬上限(含 PHY 自协商) */
#ifndef BOOTWEB_WINDOW_NET
#define BOOTWEB_WINDOW_NET	1
#endif
#ifndef BOOTWEB_WINDOW_QUIESCE_FULL
#define BOOTWEB_WINDOW_QUIESCE_FULL	1
#endif

/* 门禁: 窗口期锁住, 只有 /recover 能激活; 直接进服务则常开 */
void bootweb_gate_lock(void);
void bootweb_gate_unlock(void);
int  bootweb_gate_is_open(void);
/* 建网 (幂等, 窗口期与正式服务共用一次); 单次轮询; 超时清理 */
void bootweb_net_init(const uint8_t mac[6]);
void bootweb_net_poll_once(void);
void bootweb_net_quiesce(void);
int  bootweb_net_link_up(void);	/* 任一端口链路已 up (g_phy_state 有效) */

/* Ethernet & HTTP recovery server (eth_httpd.c) */
void bootweb_server_run(const uint8_t mac[6], const char *sn);

#endif
