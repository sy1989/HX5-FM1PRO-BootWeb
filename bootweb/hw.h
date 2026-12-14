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

#define KERNEL1_START_BLK	184U	/* 0x01700000 */
#define FIRST_RESTORABLE_MTD_IDX 7U	/* kernel2..plugin_data in g_mtd_table_g7615 */

#define MTD8_K2_START_BLK	504U	/* 0x03f00000 */
#define MTD8_K2_NR_BLKS		320U	/* 0x02800000 = 40 MiB */

#define UBI_PART_START_BLK	504U	/* 0x03f00000 */
#define UBI_PART_NR_BLKS	1544U	/* 0x0c100000 = 193 MiB (blocks 504..2047) */
#else
#define BOOTWEB_IH_NAME		"F7610U BootWeb"
#define BOOTWEB_IH_NAME_LEN	14U

#define MTD1_UBOOT_START_BLK	1U
#define MTD1_UBOOT_NR_BLKS	7U
#define MTD1_ENV_START_BLK	6U	/* 0x0c0000 = mtd1 + 0xa0000 */
#define MTD1_ENV_NR_BLKS	2U	/* block 6 + bad-block spare block 7 */

#define MTD3_PTAG_START_BLK	12U
#define MTD3_PTAG_NR_BLKS	8U

#define MTD6_MW_START_BLK	44U	/* 0x580000 */
#define MTD6_MW_NR_BLKS		8U	/* 0x100000 = 1 MiB */

#define KERNEL1_START_BLK	52U	/* 0x00680000 */
#define FIRST_RESTORABLE_MTD_IDX 8U	/* kernel2..end in g_mtd_table_f7610u/f7610m0 */

#define MTD8_K2_START_BLK	436U	/* 0x3680000 */
#define MTD8_K2_NR_BLKS		384U	/* 0x3000000 = 48 MiB */

#define UBI_PART_START_BLK	436U	/* 0x03680000 */
#define UBI_PART_NR_BLKS	1612U	/* 0x0c980000 = 201.5 MiB (blocks 436..2047) */
#endif
#define UBI_DEFAULT_SEQ		0x5a584257U

#define BOOTWEB_VERSION		"v2.0"
#define BOOTWEB_MAX_UIMAGE_SIZE	0x40000U /* 256 KiB (matches U-Boot nand read 0x40000) */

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

struct zxbw_state {
	uint32_t magic;
	uint32_t version;
	uint32_t mode;
	uint8_t  mac[6];
	uint8_t  mac_valid;
	uint8_t  reserved0;
	char     sn[32];
	uint32_t crc32; /* standard IEEE 802.3 CRC32 over bytes [0..51] */
};

struct mtd_info_entry {
	const char *name;
	uint32_t offset;
	uint32_t size;
};

/* Assembly helpers (start.S) */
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
const struct mtd_info_entry *get_mtd_table(uint32_t *count);
int hw_is_f7610m0(void);
int hw_is_hx5_fm1pro(void);
const char *hw_get_model_name(void);

/* UBI & Flash manager (ubi_flash.c) */
int uboot_env_ensure_order(void);
int zxbw_load_state(struct zxbw_state *st);
int zxbw_save_state(const struct zxbw_state *st);
void zxbw_get_identity(uint8_t mac[6], char sn[32]);
void ubi_invalidate_cache(void);
void ubi_get_status(int *ubi_ready, int *fw_ok, uint32_t *bad_cnt,
		    uint32_t *kernel_bytes, uint32_t *avg_ec);
int ubi_rebuild_partition(char *msg_buf, size_t msg_sz);
int mtd8_check_ubi(uint32_t *bad_cnt, uint32_t *kernel_bytes, uint32_t *avg_ec);
int mtd8_load_fit_to_ram(uintptr_t dst_addr, uint32_t *out_size);
int mtd8_flash_image(const uint8_t *img, size_t img_len, char *msg_buf, size_t msg_sz);
int bootweb_self_update(const uint8_t *img, size_t img_len, char *msg_buf, size_t msg_sz);
int mtd_restore_partition(uint32_t mtd_idx, const uint8_t *img, size_t img_len,
			  char *msg_buf, size_t msg_sz);
int oem_k1_is_valid(void);
int bootweb_boot_oem_once(char *msg_buf, size_t msg_sz);
int bootweb_restore_oem_boot(char *msg_buf, size_t msg_sz);

/* Ethernet & HTTP recovery server (eth_httpd.c) */
void bootweb_server_run(const uint8_t mac[6], const char *sn);

#endif
