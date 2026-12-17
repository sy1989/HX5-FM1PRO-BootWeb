/* SPDX-License-Identifier: GPL-2.0 */
#ifndef BOOTWEB_HW_H
#define BOOTWEB_HW_H

#include <stdint.h>
#include <stddef.h>

/* Memory map */
#define FIT_LOAD_ADDR		0x8c000000UL
#define FIT_MAX_SIZE		0x01f00000UL /* 31 MiB */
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

#ifdef SOC_ZX279132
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
#else
/* F7610U GPIOs (all active-low) */
#define GPIO_BTN_RESET		44
#define GPIO_BTN_WLAN		40
#define GPIO_BTN_LED		42
#define GPIO_LED_POWER		52
#define GPIO_LED_PON		75
#define GPIO_LED_FAULT		21
#define GPIO_LED_WAN		51
#define GPIO_LED_WLAN		49
#endif

/* SPI-NAND geometry (256 MiB, 2K page, 64 pages/block = 128 KiB) */
#define NAND_PAGE_SIZE		2048U
#define NAND_OOB_SIZE		64U
#define NAND_PAGES_PER_BLK	64U
#define NAND_BLOCK_SIZE		(NAND_PAGE_SIZE * NAND_PAGES_PER_BLK)
#define NAND_TOTAL_BLOCKS	2048U

/* Partition boundaries (128 KiB block indices) */
#ifdef SOC_ZX279132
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

/* ---- 运行时写入布局 (bw_layout_init() 启动时解析) ----
 * 布局 = 内核区(裸 FIT, 起点 g_kern_start_blk) + 统一 UBI 区(紧跟内核区到 flash 尾)。
 * 红线: 任何写入目标不得低于 KERNEL1_START_BLK(184, 0x01700000) —— mtd6 及之前永不写。
 * 布局来源优先级: 固件包内 DTB fixed-partitions 声明(刷写时解析) >
 *   zxbw_state 手动锁 > flash 探测(UBI 连续块 + 内核 FIT 魔数) > OEM 默认。
 *   OEM 兼容:  kern 184+320 块(40MiB), ubi 504..2047 (193MiB) —— 与原厂 kernel1/kernel2.. 对齐
 *   紧凑:      kern 184+96 块(12MiB),  ubi 280..2047 (220MiB) —— Syzygy 思想平移到红线之后 */
#define UBI_PART_MAX_BLKS	1864U	/* 静态数组按最大布局分配(=2048-184, 红线后全量) */
#define BW_LAYOUT_AUTO		0U	/* 探测 flash 现状 */
#define BW_LAYOUT_OEM		1U
#define BW_LAYOUT_COMPACT	2U
#define BW_LAYOUT_CUSTOM	3U	/* 探测到非预设 UBI 起点(只读展示) */

#define ZXBW_LAYOUT_MASK	0x06U	/* reserved0 bits1-2: 0=auto 1=oem 2=compact */
#define ZXBW_LAYOUT_AUTO	0x00U
#define ZXBW_LAYOUT_OEM		0x02U
#define ZXBW_LAYOUT_COMPACT	0x04U
#else
#define BOOTWEB_IH_NAME		"F7610U BootWeb"
#define BOOTWEB_IH_NAME_LEN	14U

/* BootWeb self-update window (see ZX279132 branch for rationale). */
#define BOOTWEB_IMG_START_BLK	14U
#define BOOTWEB_IMG_END_BLK	19U
#define BOOTWEB_IMG_NR_BLKS	6U
#define BOOTWEB_MAX_UIMAGE_SIZE	0x40000U /* 256 KiB now; window holds 768 KiB */

#define MTD1_UBOOT_START_BLK	1U
#define MTD1_UBOOT_NR_BLKS	7U
#define MTD1_ENV_START_BLK	6U	/* 0x0c0000 = mtd1 + 0xa0000 */
#define MTD1_ENV_NR_BLKS	2U	/* block 6 + bad-block spare block 7 */

#define MTD3_PTAG_START_BLK	12U
#define MTD3_PTAG_NR_BLKS	8U

#define MTD6_MW_START_BLK	44U	/* 0x580000 */
#define MTD6_MW_NR_BLKS		8U	/* 0x100000 = 1 MiB */

/* 系统刷写写入下限: mtd0 bootrom + mtd1 (u-boot) 末尾 = mtd2 "others" 起点。 */
#define FLASH_WRITE_FLOOR_OFF	0x00100000U
#define KERNEL1_START_BLK	52U	/* 0x00680000 */
#define FIRST_RESTORABLE_MTD_IDX 8U	/* kernel2..end in g_mtd_table_f7610u/f7610m0 */

#define MTD8_K2_START_BLK	436U	/* 0x3680000 */
#define MTD8_K2_NR_BLKS		384U	/* 0x3000000 = 48 MiB */

#define UBI_PART_START_BLK	436U	/* 0x03680000 */
#define UBI_PART_NR_BLKS	1612U	/* 0x0c980000 = 201.5 MiB (blocks 436..2047) */
#define UBI_PART_MAX_BLKS	1612U
#define BW_LAYOUT_AUTO		0U
#define BW_LAYOUT_OEM		1U
#define BW_LAYOUT_COMPACT	2U
#define BW_LAYOUT_CUSTOM	3U
#define ZXBW_LAYOUT_MASK	0x06U	/* reserved0 bits1-2 */
#define ZXBW_LAYOUT_AUTO	0x00U
#define ZXBW_LAYOUT_OEM		0x02U
#define ZXBW_LAYOUT_COMPACT	0x04U
#endif
/* reserved0 bit3: kernel1 裸 FIT 委托引导。开机 bootweb 只校验 kernel1
 * FIT 头即交回 U-Boot, 由 bootcmd_orig 按内核分区固定长度 nand read 整区
 * 读入再 bootm(bootm 按 FIT 头 totalsize 解析) —— 换内核无需同步 env。
 * 仅对裸 FIT 内核有意义; UBI 为主引导源的刷写成功后自动清除此位。 */
#define ZXBW_DELEGATE_MASK	0x08U
#define UBI_DEFAULT_SEQ		0x5a584257U

#define BOOTWEB_VERSION		"v2.0"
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

/* Boot state in mtd6 */
#define ZXBW_STATE_MAGIC	0x5742585aU /* "ZXBW" LE */
#define ZXBW_STATE_VERSION	1U
#define ZXBW_MODE_OWRT		0U
#define ZXBW_MODE_OEM_ONCE	1U
#define ZXBW_MODE_BOOTWEB	2U
#define ZXBW_FLAG_UBI_REBUILT	0x01U
#define ZXBW_BOARD_MASK		0x70U
#define ZXBW_BOARD_F7610U	0x10U
#define ZXBW_BOARD_F7610M0	0x20U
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
int hw_is_f7610m0(void);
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

int uboot_env_ensure_order(void);
/* 只读检查 env 的 bootcmd 是否已是委托链(bootm 前含内核分区整区 nand read)。
 * U-Boot 本次开机已读走旧 env, 刚写入的委托链对本次不生效 —— 委托位开着
 * 而此函数返回 0 时, 开机链不得交回, 须由 bootweb 本次自己读内核引导。 */
int uboot_env_delegate_chain_ok(void);
/* 设置引导方式并同步 env: 1=委托式 bootcmd(bootweb 仍在前, bootm 前插入
 * 按内核分区固定长度的整区 nand read), 0=标准 bootweb 内存引导链。 */
int uboot_env_apply_boot_mode(int delegate);
int zxbw_load_state(struct zxbw_state *st);
int zxbw_save_state(const struct zxbw_state *st);

/* 运行时写入布局 (见 hw.h 顶部 UBI_PART_MAX_BLKS 注释)。
 * g_* 变量在 bw_layout_init() 后有效，全部子系统(写保护/UBI 引擎/引导链)据此工作。 */
extern uint32_t g_kern_start_blk;	/* 内核区起始块 (>= KERNEL1_START_BLK 红线) */
extern uint32_t g_kern_nr_blks;		/* 内核区块数 */
extern uint32_t g_ubi_start_blk;	/* 统一 UBI 区起始块 */
extern uint32_t g_ubi_nr_blks;		/* 统一 UBI 区块数 */
extern uint32_t g_ubi_min_good;		/* UBI 区最少好块数 */
void bw_layout_init(void);
int bw_layout_select(uint32_t which);	/* BW_LAYOUT_OEM/COMPACT/AUTO, 持久化; 0=成功 */
/* 按固件包 DTB 声明的块位置直接应用布局（红线由调用方校验），
 * 并清除手动锁——下次开机按 flash 现状探测。 */
void bw_layout_set(uint32_t kern_start, uint32_t ubi_start);
/* kernel1 裸 FIT 委托引导状态读取(reserved0 bit3)。置位/清位与 env bootcmd
 * 形态的同步统一走 ubi_flash.c 的 uboot_env_apply_boot_mode()。 */
int bw_bootdelegate_get(void);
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
 * 委托引导路径开机用, 只读一页, 不做整镜像加载。 */
int kernel1_fit_header_ok(void);
/* RAM boot: validate a bare initramfs FIT, then jump into U-Boot's do_bootm.
 * On success do_bootm never returns; on rejection -1 with msg explaining why.
 * Nothing is written to flash and bootcmd/env are left untouched. */
int fit_validate_initramfs(const uint8_t *fit, size_t fit_len, char *msg_buf, size_t msg_sz);
int bootweb_boot_ram_fit(const uint8_t *fit, size_t fit_len, char *msg_buf, size_t msg_sz);
int mtd8_flash_image(const uint8_t *img, size_t img_len, int reuse,
		     char *msg_buf, size_t msg_sz);
/* 利用之前 UBI 卷（SG350H 语义）：卷表健康且新卷装得下预留时只擦已映射
 * PEB 就地重写，rootfs_data 一并清空。probe 返回 1 表示区里有健康卷表。 */
int ubi_reuse_probe(uint32_t *kern_res, uint32_t *rootfs_res);
int ubi_reuse_write(const uint8_t *kern, size_t kern_len,
		    const uint8_t *root, size_t root_len,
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
	int has_kernel_part;	/* 1=内核独立分区(委托引导可用) */
	int dts;		/* 0=包内 DTB 声明已解析 -1=声明违规(拒绝) 1=无声明 */
	uint32_t kern_start_blk, kern_blks;	/* 落点: DTB 声明或当前布局 */
	uint32_t ubi_start_blk, ubi_blks;
	uint32_t kern_mb, ubi_mb;		/* 包内内核 / UBI 部分大小 */
};
int fw_probe_image(const uint8_t *img, size_t img_len,
		   struct fw_probe *pr, char *msg_buf, size_t msg_sz);
int bootweb_self_update(const uint8_t *img, size_t img_len, char *msg_buf, size_t msg_sz);
/* mode: 0=自动(按文件大小) 1=padnand(整片等大补FF) 2=skipnand(紧凑跳坏块) */
int mtd_restore_partition(uint32_t mtd_idx, const uint8_t *img, size_t img_len,
			  int mode, char *msg_buf, size_t msg_sz);
int oem_k1_is_valid(void);
int bootweb_restore_boot_oem(char *msg_buf, size_t msg_sz);
int bootweb_restore_oem_boot(char *msg_buf, size_t msg_sz, int restore_saveenv);

/* Ethernet & HTTP recovery server (eth_httpd.c) */
void bootweb_server_run(const uint8_t mac[6], const char *sn);

#endif
