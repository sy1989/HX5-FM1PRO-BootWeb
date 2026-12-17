/* SPDX-License-Identifier: GPL-2.0 */
#include "hw.h"
#include <stdarg.h>

void *bw_memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	while (n--)
		*d++ = *s++;
	return dst;
}

void *bw_memset(void *s, int c, size_t n)
{
	uint8_t *p = (uint8_t *)s;
	while (n--)
		*p++ = (uint8_t)c;
	return s;
}

int bw_memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = (const uint8_t *)a;
	const uint8_t *y = (const uint8_t *)b;
	while (n--) {
		if (*x != *y)
			return (int)*x - (int)*y;
		x++;
		y++;
	}
	return 0;
}

size_t bw_strlen(const char *s)
{
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

int bw_strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int bw_strncmp(const char *a, const char *b, size_t n)
{
	while (n && *a && *a == *b) {
		a++;
		b++;
		n--;
	}
	if (!n)
		return 0;
	return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

void bw_strlcpy(char *dst, const char *src, size_t dstsz)
{
	size_t i = 0;
	if (!dstsz)
		return;
	while (i + 1 < dstsz && src[i]) {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

/* ---------- Timer ---------- */
static uint64_t g_cntfrq = 25000000ULL;

void timer_init(void)
{
	uint64_t f = read_cntfrq();
	if (f > 1000000ULL && f < 1000000000ULL)
		g_cntfrq = f;
}

void udelay(uint32_t us)
{
	uint64_t start = read_cntpct();
	uint64_t ticks = ((uint64_t)us * g_cntfrq) / 1000000ULL;
	if (!ticks)
		ticks = 1;
	while ((read_cntpct() - start) < ticks)
		;
}

void mdelay(uint32_t ms)
{
	while (ms--)
		udelay(1000);
}

uint64_t get_time_ms(void)
{
	return (read_cntpct() * 1000ULL) / g_cntfrq;
}

/* ---------- UART0 (ZTE PL011 offsets) ---------- */
#define UART_DR		0x04
#define UART_FR		0x14
#define UART_FR_TXFF	(1U << 5)
#define UART_FR_BUSY	(1U << 3)

void uart_putc(char c)
{
	if (c == '\n')
		uart_putc('\r');
	while (mmio_r32(UART0_BASE + UART_FR) & UART_FR_TXFF)
		;
	mmio_w32(UART0_BASE + UART_DR, (uint8_t)c);
}

void uart_puts(const char *s)
{
	while (*s)
		uart_putc(*s++);
}

void uart_flush(void)
{
	uint32_t i;
	for (i = 0; i < 100000; i++) {
		if (!(mmio_r32(UART0_BASE + UART_FR) & UART_FR_BUSY))
			break;
	}
}

struct out_ctx {
	char *buf;
	size_t cap;
	size_t len;
};

static void out_ch(struct out_ctx *ctx, char c)
{
	if (!ctx->buf) {
		uart_putc(c);
		ctx->len++;
	} else {
		if (ctx->len + 1 < ctx->cap)
			ctx->buf[ctx->len] = c;
		ctx->len++;
	}
}

static void fmt_uint(struct out_ctx *ctx, uint64_t val, unsigned base,
		     int width, char pad, int upper)
{
	char tmp[24];
	int i = 0;
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";

	if (val == 0) {
		tmp[i++] = '0';
	} else {
		while (val) {
			tmp[i++] = digits[val % base];
			val /= base;
		}
	}
	while (i < width)
		tmp[i++] = pad;
	while (i > 0)
		out_ch(ctx, tmp[--i]);
}

static void bvformat(struct out_ctx *ctx, const char *fmt, va_list ap)
{
	while (*fmt) {
		char pad = ' ';
		int width = 0;
		int lcnt = 0;

		if (*fmt != '%') {
			out_ch(ctx, *fmt++);
			continue;
		}
		fmt++;
		if (*fmt == '0') {
			pad = '0';
			fmt++;
		}
		while (*fmt >= '0' && *fmt <= '9') {
			width = width * 10 + (*fmt - '0');
			fmt++;
		}
		while (*fmt == 'l') {
			lcnt++;
			fmt++;
		}
		switch (*fmt) {
		case '\0':
			return;
		case '%':
			out_ch(ctx, '%');
			break;
		case 'c':
			out_ch(ctx, (char)va_arg(ap, int));
			break;
		case 's': {
			const char *s = va_arg(ap, const char *);
			size_t slen, k;
			if (!s)
				s = "(null)";
			slen = bw_strlen(s);
			for (k = slen; (int)k < width; k++)
				out_ch(ctx, ' ');
			while (*s)
				out_ch(ctx, *s++);
			break;
		}
		case 'd': {
			int64_t v = (lcnt >= 1) ? va_arg(ap, int64_t)
						: (int64_t)va_arg(ap, int);
			if (v < 0) {
				out_ch(ctx, '-');
				v = -v;
				if (width > 0)
					width--;
			}
			fmt_uint(ctx, (uint64_t)v, 10, width, pad, 0);
			break;
		}
		case 'u': {
			uint64_t v = (lcnt >= 1) ? va_arg(ap, uint64_t)
						 : (uint64_t)va_arg(ap, unsigned int);
			fmt_uint(ctx, v, 10, width, pad, 0);
			break;
		}
		case 'x':
		case 'X': {
			uint64_t v = (lcnt >= 1) ? va_arg(ap, uint64_t)
						 : (uint64_t)va_arg(ap, unsigned int);
			fmt_uint(ctx, v, 16, width, pad, *fmt == 'X');
			break;
		}
		case 'p': {
			uint64_t v = (uint64_t)(uintptr_t)va_arg(ap, void *);
			out_ch(ctx, '0');
			out_ch(ctx, 'x');
			fmt_uint(ctx, v, 16, 8, '0', 0);
			break;
		}
		default:
			out_ch(ctx, '%');
			out_ch(ctx, *fmt);
			break;
		}
		fmt++;
	}
}

void bprintf(const char *fmt, ...)
{
	struct out_ctx ctx = { NULL, 0, 0 };
	va_list ap;
	va_start(ap, fmt);
	bvformat(&ctx, fmt, ap);
	va_end(ap);
}

int bsnprintf(char *buf, size_t sz, const char *fmt, ...)
{
	struct out_ctx ctx = { buf, sz, 0 };
	va_list ap;
	va_start(ap, fmt);
	bvformat(&ctx, fmt, ap);
	va_end(ap);
	if (sz > 0) {
		size_t nul = (ctx.len < sz) ? ctx.len : (sz - 1);
		buf[nul] = '\0';
	}
	return (int)ctx.len;
}

/* ---------- GPIO & LEDs ---------- */
#define GPIO_DIR(b)		(GPIO_BASE + ((b) * 0x40U) + 0x00U)
#define GPIO_IN_VAL(b)		(GPIO_BASE + ((b) * 0x40U) + 0x14U)
#define GPIO_OUT_SET(b)		(GPIO_BASE + ((b) * 0x40U) + 0x18U)
#define GPIO_OUT_CLR(b)		(GPIO_BASE + ((b) * 0x40U) + 0x1cU)

void gpio_init(void)
{
	static const uint32_t btns[3] = {
		GPIO_BTN_RESET, GPIO_BTN_WLAN, GPIO_BTN_LED
	};
	size_t i;

#ifdef SOC_ZX279132
	/* Ensure PinMux1 GPIO/RGMII/MDIO pads match G7615/HX5-FM1Pro hardware before touching GPIOs */
	static const uint32_t pinmux1_init[6] = {
		0x1e00c8e7U, 0x096d8258U, 0x0007fbffU,
		0x5569b6dbU, 0x000007a5U, 0x000000fbU,
	};
	for (i = 0; i < 6U; i++)
		mmio_w32(PINMUX1_BASE + (i * 4U), pinmux1_init[i]);
	/* Ensure external/internal PHYs are out of reset */
	gpio_set_output(GPIO_PHY_RST, 1);
#else
	mmio_w32(LSP0CRPM_BASE + 0x40U, mmio_r32(LSP0CRPM_BASE + 0x40U) | 0x1U);
#endif
	for (i = 0; i < sizeof(btns) / sizeof(btns[0]); i++) {
		uint32_t b = btns[i] >> 4;
		uint32_t m = 1U << (btns[i] & 15U);
		mmio_w32(GPIO_DIR(b), mmio_r32(GPIO_DIR(b)) & ~m);
	}
}

int gpio_get(uint32_t pin)
{
	uint32_t b = pin >> 4;
	uint32_t m = 1U << (pin & 15U);
	return (mmio_r32(GPIO_IN_VAL(b)) & m) ? 1 : 0;
}

int recovery_button_pressed(void)
{
	if (gpio_get(GPIO_BTN_RESET) == 0)
		return GPIO_BTN_RESET;
	if (gpio_get(GPIO_BTN_WLAN) == 0)
		return GPIO_BTN_WLAN;
	if (gpio_get(GPIO_BTN_LED) == 0)
		return GPIO_BTN_LED;
	return 0;
}

void gpio_set_output(uint32_t pin, int high)
{
	uint32_t b = pin >> 4;
	uint32_t m = 1U << (pin & 15U);
	mmio_w32(GPIO_DIR(b), mmio_r32(GPIO_DIR(b)) | m);
	if (high)
		mmio_w32(GPIO_OUT_SET(b), m);
	else
		mmio_w32(GPIO_OUT_CLR(b), m);
}

void led_set(uint32_t pin, int on)
{
	/* All F7610U LEDs are active-low */
	gpio_set_output(pin, on ? 0 : 1);
}

void soc_reset(void)
{
	bprintf("[BootWeb] Rebooting SoC...\n");
	uart_flush();
	mdelay(20);
#ifdef SOC_ZX279132
	mmio_w32(TOPCRM_BASE + 0x204U, 1U);
#else
	mmio_w32(TOPCRM_BASE + 0x04U, 0x103U);
	mmio_w32(TOPCRM_BASE + 0x48U, 0x1U);
#endif
	for (;;)
		mdelay(100);
}

/* ---------- CRC32 ---------- */
uint32_t crc32_ubi_raw(uint32_t init, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = init;
	size_t i;
	int b;

	for (i = 0; i < len; i++) {
		crc ^= p[i];
		for (b = 0; b < 8; b++)
			crc = (crc & 1U) ? ((crc >> 1) ^ 0xedb88320U) : (crc >> 1);
	}
	return crc;
}

uint32_t crc32_ieee(const void *data, size_t len)
{
	return crc32_ubi_raw(0xffffffffU, data, len) ^ 0xffffffffU;
}

static inline uint32_t sha1_rol32(uint32_t v, unsigned n)
{
	return (v << n) | (v >> (32U - n));
}

static void sha1_transform(uint32_t state[5], const uint8_t block[64])
{
	uint32_t w[80];
	uint32_t a, b, c, d, e;
	unsigned i;

	for (i = 0; i < 16U; i++)
		w[i] = be32_r(block + i * 4U);
	for (i = 16U; i < 80U; i++)
		w[i] = sha1_rol32(w[i - 3U] ^ w[i - 8U] ^ w[i - 14U] ^ w[i - 16U], 1U);

	a = state[0];
	b = state[1];
	c = state[2];
	d = state[3];
	e = state[4];

	for (i = 0; i < 80U; i++) {
		uint32_t f, k, tmp;
		if (i < 20U) {
			f = (b & c) | ((~b) & d);
			k = 0x5a827999U;
		} else if (i < 40U) {
			f = b ^ c ^ d;
			k = 0x6ed9eba1U;
		} else if (i < 60U) {
			f = (b & c) | (b & d) | (c & d);
			k = 0x8f1bbcdcU;
		} else {
			f = b ^ c ^ d;
			k = 0xca62c1d6U;
		}
		tmp = sha1_rol32(a, 5U) + f + e + k + w[i];
		e = d;
		d = c;
		c = sha1_rol32(b, 30U);
		b = a;
		a = tmp;
	}

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
}

void sha1_sum(const void *data, size_t len, uint8_t out[20])
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t state[5] = {
		0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U, 0xc3d2e1f0U
	};
	uint8_t blk[64];
	size_t rem = len;
	uint64_t bitlen = (uint64_t)len * 8ULL;
	unsigned i;

	while (rem >= 64U) {
		sha1_transform(state, p);
		p += 64U;
		rem -= 64U;
	}

	bw_memset(blk, 0, sizeof(blk));
	if (rem)
		bw_memcpy(blk, p, rem);
	blk[rem] = 0x80U;
	if (rem >= 56U) {
		sha1_transform(state, blk);
		bw_memset(blk, 0, sizeof(blk));
	}
	for (i = 0; i < 8U; i++)
		blk[56U + i] = (uint8_t)(bitlen >> (56U - i * 8U));
	sha1_transform(state, blk);

	for (i = 0; i < 5U; i++)
		be32_w(out + i * 4U, state[i]);
}

/* ---------- SPIFC + SPI-NAND ---------- */
#define SPIFC_START		(SPIFC_BASE + 0x04U)
#define SPIFC_ENABLE		(SPIFC_BASE + 0x08U)
#define SPIFC_FIFO_CTRL		(SPIFC_BASE + 0x0cU)
#define SPIFC_CMD_CFG		(SPIFC_BASE + 0x10U)
#define SPIFC_CMD_ATTR		(SPIFC_BASE + 0x14U)
#define SPIFC_XFER_LEN		(SPIFC_BASE + 0x18U)
#define SPIFC_ADDR		(SPIFC_BASE + 0x1cU)
#define SPIFC_OPCODE		(SPIFC_BASE + 0x20U)
#define SPIFC_INT_RAW		(SPIFC_BASE + 0x2cU)
#define SPIFC_INT_CLR		(SPIFC_BASE + 0x30U)
#define SPIFC_FIFO_STAT		(SPIFC_BASE + 0x34U)
#define SPIFC_FIFO_DATA		(SPIFC_BASE + 0x38U)

#define SPIFC_FIFO_CLR		0x1c440U
#define SPIFC_RX_CNT_MASK	(0x1fU << 8)
#define SPIFC_TX_FREE_MASK	(0x1fU << 16)

static int spifc_exec(uint8_t opcode, uint8_t addr_nbytes, uint32_t addr,
		      uint8_t dummy_nbytes, int dir_tx, const uint8_t *tx_buf,
		      uint8_t *rx_buf, uint32_t len)
{
	uint32_t cfg = 0, attr = 0, stat, i;

	if (!(mmio_r32(SPIFC_ENABLE) & 0x2U))
		mmio_w32(SPIFC_ENABLE, mmio_r32(SPIFC_ENABLE) | 0x1U);

	if (addr_nbytes) {
		cfg |= (1U << 4);
		attr |= ((uint32_t)(addr_nbytes - 1U) & 0x3U) << 5;
	}
	if (dummy_nbytes) {
		cfg |= (1U << 2);
		attr |= ((uint32_t)dummy_nbytes & 0x3fU) << 12;
	}
	if (len)
		cfg |= dir_tx ? (1U << 0) : (1U << 1);

	mmio_w32(SPIFC_CMD_ATTR, attr);
	mmio_w32(SPIFC_XFER_LEN, len ? (len - 1U) : 0U);
	mmio_w32(SPIFC_ADDR, addr);
	mmio_w32(SPIFC_OPCODE, opcode);
	mmio_w32(SPIFC_CMD_CFG, cfg);

	mmio_w32(SPIFC_FIFO_CTRL, mmio_r32(SPIFC_FIFO_CTRL) | SPIFC_FIFO_CLR);
	mmio_w32(SPIFC_INT_CLR, 0x3fU);
	mmio_w32(SPIFC_START, mmio_r32(SPIFC_START) | 0x1U);

	if (len) {
		uint32_t words = len >> 2;
		uint32_t rem = len & 3U;
		if (!dir_tx) {
			for (i = 0; i < words; i++) {
				uint32_t t = 500000U;
				while (!(mmio_r32(SPIFC_FIFO_STAT) & SPIFC_RX_CNT_MASK)) {
					if (!--t)
						return -1;
				}
				le32_w(rx_buf + (i << 2), mmio_r32(SPIFC_FIFO_DATA));
			}
			if (rem) {
				uint32_t t = 500000U;
				uint32_t w;
				while (!(mmio_r32(SPIFC_FIFO_STAT) & SPIFC_RX_CNT_MASK)) {
					if (!--t)
						return -1;
				}
				w = mmio_r32(SPIFC_FIFO_DATA);
				bw_memcpy(rx_buf + (words << 2), &w, rem);
			}
		} else {
			for (i = 0; i < words; i++) {
				uint32_t t = 500000U;
				while (!(mmio_r32(SPIFC_FIFO_STAT) & SPIFC_TX_FREE_MASK)) {
					if (!--t)
						return -1;
				}
				mmio_w32(SPIFC_FIFO_DATA, le32_r(tx_buf + (i << 2)));
			}
			if (rem) {
				uint32_t t = 500000U;
				uint32_t w = 0xffffffffU;
				while (!(mmio_r32(SPIFC_FIFO_STAT) & SPIFC_TX_FREE_MASK)) {
					if (!--t)
						return -1;
				}
				bw_memcpy(&w, tx_buf + (words << 2), rem);
				mmio_w32(SPIFC_FIFO_DATA, w);
			}
		}
	}

	for (i = 0; i < 1000000U; i++) {
		stat = mmio_r32(SPIFC_INT_RAW);
		if (stat & 0x1U)
			return 0;
	}
	return -1;
}

static int spinand_get_feature(uint8_t reg, uint8_t *val)
{
	return spifc_exec(0x0f, 1, reg, 0, 0, NULL, val, 1);
}

static int spinand_set_feature(uint8_t reg, uint8_t val)
{
	return spifc_exec(0x1f, 1, reg, 0, 1, &val, NULL, 1);
}

static int spinand_write_enable(void)
{
	return spifc_exec(0x06, 0, 0, 0, 0, NULL, NULL, 0);
}

static int spinand_wait_ready(uint8_t *status_out)
{
	uint8_t st = 0;
	uint32_t i;
	for (i = 0; i < 200000U; i++) {
		if (spinand_get_feature(0xc0, &st) != 0)
			return -1;
		if (!(st & 0x01U)) {
			if (status_out)
				*status_out = st;
			return 0;
		}
		udelay(5);
	}
	return -1;
}

static int spinand_load_page_to_cache(uint32_t page_idx, uint8_t *status_out)
{
	if (spifc_exec(0x13, 3, page_idx, 0, 0, NULL, NULL, 0) != 0)
		return -1;
	return spinand_wait_ready(status_out);
}

static int g_allow_mtd_restore_write;

void nand_set_restore_unlock(int allow)
{
	g_allow_mtd_restore_write = allow ? 1 : 0;
}

/* Single-block write permits for the two red-line writers. Each is set only
 * for the one exact block about to be rewritten and cleared immediately after.
 * 0xffffffff = no block permitted.
 *  - g_s2hk_allow_blk: bootzpon-hook Stage 2 edits (blk3/blk4 data blocks).
 *  - g_bwimg_allow_blk: BootWeb self-update into mtd1 blk14..19 (the image
 *    window below the env area, inside U-Boot's reserved mtd1). Both stay
 *    strictly single-block exact matches; is_writable_block() still refuses
 *    every other block below MTD1_ENV_START_BLK. */
static uint32_t g_s2hk_allow_blk = 0xffffffffU;
static uint32_t g_bwimg_allow_blk = 0xffffffffU;

/* ---------- 运行时写入布局 ----------
 * 红线: 任何写入目标不得低于 KERNEL1_START_BLK (mtd6 及之前永不写)。
 * 内核区起点不再固定: 优先来自固件包 DTB 的 fixed-partitions 声明
 * (bw_layout_set, 刷写时应用)，开机后按 flash 现状探测找回。
 * OEM 兼容: ubi 从 504 起; 紧凑: ubi 从 280 起 (内核区 12MiB)。
 * 解析顺序: zxbw_state 手动锁 → flash 探测 (UBI 连续块 + 内核 FIT 魔数) → OEM 默认。 */
uint32_t g_kern_start_blk;
uint32_t g_ubi_start_blk;
uint32_t g_ubi_nr_blks;
uint32_t g_kern_nr_blks;
uint32_t g_ubi_min_good;

static void layout_apply(uint32_t kern_start, uint32_t ubi_start)
{
	if (kern_start < KERNEL1_START_BLK ||
	    ubi_start < kern_start + 8U ||
	    ubi_start > NAND_TOTAL_BLOCKS - 8U) {
		kern_start = KERNEL1_START_BLK;	/* 兜底: 红线边界 */
		ubi_start = UBI_PART_START_BLK;
	}
	g_kern_start_blk = kern_start;
	g_ubi_start_blk = ubi_start;
	g_ubi_nr_blks = NAND_TOTAL_BLOCKS - ubi_start;
	g_kern_nr_blks = ubi_start - kern_start;
#ifdef SOC_ZX279132
	g_ubi_min_good = g_ubi_nr_blks - 104U;
#else
	g_ubi_min_good = g_ubi_nr_blks - 112U;
#endif
}

/* 找第一个连续 ≥8 块 UBI# 的区域起点；没有返回 0。 */
static uint32_t layout_probe(void)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t blk, run;

	for (blk = KERNEL1_START_BLK; blk + 8U <= NAND_TOTAL_BLOCKS; blk++) {
		if (nand_block_is_bad(blk))
			continue;
		if (nand_read_page(blk, 0, pg) != 0 || be32_r(pg) != UBI_EC_MAGIC)
			continue;
		run = 1U;
		while (run < 8U) {
			uint32_t nb = blk + run;
			if (nb >= NAND_TOTAL_BLOCKS || nand_block_is_bad(nb))
				break;
			if (nand_read_page(nb, 0, pg) != 0 ||
			    be32_r(pg) != UBI_EC_MAGIC)
				break;
			run++;
		}
		if (run >= 8U)
			return blk;
	}
	return 0U;
}

/* 在 [KERNEL1_START_BLK, ubi_start) 里找内核区起点: 页 0 是 FDT 魔数
 * 且 totalsize 合理。用于找回 DTB 布局刷写后的内核区位置；找不到返回 0。 */
static uint32_t kern_fit_probe(uint32_t ubi_start)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t blk, tsz;

	for (blk = KERNEL1_START_BLK; blk + 8U <= ubi_start; blk++) {
		if (nand_block_is_bad(blk))
			continue;
		if (nand_read_page(blk, 0, pg) != 0)
			continue;
		if (be32_r(pg) != 0xd00dfeedU)
			continue;
		tsz = be32_r(pg + 4);
		if (tsz < 64U || tsz > 4U * 1024U * 1024U)
			continue;
		if (tsz > (ubi_start - blk) * NAND_BLOCK_SIZE)
			continue;
		return blk;
	}
	return 0U;
}

void bw_layout_init(void)
{
	struct zxbw_state st;
	uint32_t lay = BW_LAYOUT_AUTO, probe, kern;
	uint32_t rstart, rlen, rk, ru;

	layout_apply(KERNEL1_START_BLK, UBI_PART_START_BLK);
	if (zxbw_load_state(&st) == 0) {
		/* 最高优先: 刷写时固化的内核读法(类型 + 字节地址/长度)。
		 * 内核落点来自当时生效的布局, 其区长度已含 DTB 间隙, 故
		 *   rawfit: UBI 起点 = 内核起点 + 内核区长度
		 *   ubi:    内核区 OEM 默认, UBI 起点 = 记录的起点
		 * 这样所有依赖 g_* 的读取(UBI 扫描/裸 FIT/delegate bootcmd)
		 * 都自动按记录走, 无需每次开机重新探测猜内核在哪。 */
		rstart = st.kern_start;
		rlen = st.kern_len;
		if (st.recipe_magic == ZXBW_RECIPE_MAGIC &&
		    (rstart % NAND_BLOCK_SIZE) == 0U && rlen != 0U &&
		    (rlen % NAND_BLOCK_SIZE) == 0U &&
		    rstart >= (uint32_t)KERNEL1_START_BLK * NAND_BLOCK_SIZE &&
		    (uint64_t)rstart + (uint64_t)rlen <=
		        (uint64_t)NAND_TOTAL_BLOCKS * NAND_BLOCK_SIZE) {
			rk = rstart / NAND_BLOCK_SIZE;
			ru = (rstart + rlen) / NAND_BLOCK_SIZE;
			if (st.kern_read_mode == ZXBW_KREAD_RAW_FIT &&
			    ru >= rk + 8U && ru <= NAND_TOTAL_BLOCKS - 8U) {
				layout_apply(rk, ru);
				bprintf("[BootWeb] layout from kernel recipe (rawfit): "
					"kern@%u+%u ubi@%u\n",
					(unsigned)g_kern_start_blk,
					(unsigned)g_kern_nr_blks,
					(unsigned)g_ubi_start_blk);
				return;
			}
			if (st.kern_read_mode == ZXBW_KREAD_UBI_VOL &&
			    rk >= KERNEL1_START_BLK + 8U &&
			    rk <= NAND_TOTAL_BLOCKS - 8U) {
				layout_apply(KERNEL1_START_BLK, rk);
				bprintf("[BootWeb] layout from kernel recipe (ubi): "
					"kern@%u+%u ubi@%u\n",
					(unsigned)g_kern_start_blk,
					(unsigned)g_kern_nr_blks,
					(unsigned)g_ubi_start_blk);
				return;
			}
		}
		/* 次级: 手动布局锁 */
		{
			uint8_t b = (uint8_t)(st.reserved0 & ZXBW_LAYOUT_MASK) >> 1U;
			if (b == 1U)
				lay = BW_LAYOUT_OEM;
			else if (b == 2U)
				lay = BW_LAYOUT_COMPACT;
		}
	}
	if (lay == BW_LAYOUT_AUTO) {
		probe = layout_probe();
		if (probe == 280U)
			lay = BW_LAYOUT_COMPACT;
		else if (probe != 0U && probe != UBI_PART_START_BLK) {
			/* 自定义 UBI 起点(DTB 布局刷过) —— 内核起点一并探测 */
			kern = kern_fit_probe(probe);
			layout_apply(kern ? kern : KERNEL1_START_BLK, probe);
			bprintf("[BootWeb] layout: custom kern@%u+%u ubi@%u+%u\n",
				(unsigned)g_kern_start_blk,
				(unsigned)g_kern_nr_blks,
				(unsigned)g_ubi_start_blk,
				(unsigned)g_ubi_nr_blks);
			return;
		}
	}
	layout_apply(KERNEL1_START_BLK,
		     lay == BW_LAYOUT_COMPACT ? 280U : UBI_PART_START_BLK);
	if (lay == BW_LAYOUT_AUTO) {
		/* 无锁、预设 UBI 起点: 若内核区起点不在 184，说明按 DTB
		 * 布局刷写过且 UBI 落点与预设重合 —— 探测找回内核起点 */
		kern = kern_fit_probe(g_ubi_start_blk);
		if (kern != 0U && kern != KERNEL1_START_BLK) {
			layout_apply(kern, g_ubi_start_blk);
			bprintf("[BootWeb] layout: custom kern@%u (dts) ubi@%u\n",
				(unsigned)g_kern_start_blk,
				(unsigned)g_ubi_start_blk);
			return;
		}
	}
	bprintf("[BootWeb] layout: %s kern@%u+%u ubi@%u+%u\n",
		lay == BW_LAYOUT_COMPACT ? "compact" :
		lay == BW_LAYOUT_OEM ? "oem" : "auto",
		(unsigned)g_kern_start_blk, (unsigned)g_kern_nr_blks,
		(unsigned)g_ubi_start_blk, (unsigned)g_ubi_nr_blks);
}

int bw_layout_select(uint32_t which)
{
	struct zxbw_state st;
	uint32_t target;

	if (which == BW_LAYOUT_AUTO) {
		if (zxbw_load_state(&st) == 0) {
			st.reserved0 &= (uint8_t)~ZXBW_LAYOUT_MASK;
			zxbw_save_state(&st);
		}
		bw_layout_init();
		return 0;
	}
	if (which == BW_LAYOUT_OEM) {
		target = UBI_PART_START_BLK;
		which = ZXBW_LAYOUT_OEM;
	} else if (which == BW_LAYOUT_COMPACT) {
		target = 280U;
		which = ZXBW_LAYOUT_COMPACT;
	} else {
		return -1;
	}
	layout_apply(KERNEL1_START_BLK, target);
	if (zxbw_load_state(&st) == 0) {
		st.reserved0 = (uint8_t)((st.reserved0 & ~ZXBW_LAYOUT_MASK) |
					 (uint8_t)which);
		zxbw_save_state(&st);
	}
	ubi_invalidate_cache();
	bprintf("[BootWeb] layout locked: %s\n",
		target == 280U ? "compact" : "oem");
	return 0;
}

/* 固件包 DTB 声明的布局: 直接应用并清手动锁，下次开机按 flash 探测找回。
 * 红线校验(≥ KERNEL1_START_BLK)在 layout_apply 内兜底 + 调用方先行把关。 */
void bw_layout_set(uint32_t kern_start, uint32_t ubi_start)
{
	struct zxbw_state st;

	layout_apply(kern_start, ubi_start);
	if (zxbw_load_state(&st) == 0) {
		st.reserved0 &= (uint8_t)~ZXBW_LAYOUT_MASK;
		zxbw_save_state(&st);
	}
	ubi_invalidate_cache();
	bprintf("[BootWeb] layout from firmware DTB: kern@%u+%u ubi@%u+%u\n",
		(unsigned)g_kern_start_blk, (unsigned)g_kern_nr_blks,
		(unsigned)g_ubi_start_blk, (unsigned)g_ubi_nr_blks);
}

/* kernel1 裸 FIT 委托引导 (reserved0 bit3)。语义: 设置/刷写时由
 * ubi_flash.c 的 uboot_env_apply_boot_mode() 置位并把 env bootcmd 切为
 * 委托式(bootm 0x8c000000 前插入按内核分区固定长度的整区 nand read)。
 * 开机 bootweb 仍在最前面运行, 检测到位且 kernel1 FIT 头有效时不读内存
 * 加载, 直接 return —— 由 bootcmd 里的 nand read 完成装载。 */
int bw_bootdelegate_get(void)
{
	struct zxbw_state st;

	if (zxbw_load_state(&st) != 0)
		return 0;
	return (st.reserved0 & ZXBW_DELEGATE_MASK) ? 1 : 0;
}

static int is_writable_block(uint32_t block)
{
	/* Narrow exceptions: the bootzpon-hook owner and the BootWeb self-updater
	 * each temporarily permit exactly one block for their read-modify-write.
	 * These are the ONLY ways a block below MTD1_ENV_START_BLK can become
	 * writable, and each must match its permit byte-for-byte. */
	if (block == g_s2hk_allow_blk)
		return 1;
	if (block == g_bwimg_allow_blk)
		return 1;
	/* Bootrom + RSA-signed U-Boot code blocks (< MTD1_ENV_START_BLK) are NEVER writable */
	if (block < MTD1_ENV_START_BLK || block >= NAND_TOTAL_BLOCKS)
		return 0;
	if (block >= MTD1_ENV_START_BLK && block < MTD1_ENV_START_BLK + MTD1_ENV_NR_BLKS)
		return 1;
	if (block >= MTD6_MW_START_BLK && block < MTD6_MW_START_BLK + MTD6_MW_NR_BLKS)
		return 1;
	if (block >= g_ubi_start_blk && block < g_ubi_start_blk + g_ubi_nr_blks)
		return 1;
#ifdef SOC_ZX279132
/* HX5/G7615: 还原原厂分区时放开 mtd2..mtd7 (block 24..503:
   others/tags/wlan/usercfg/middle/kernel1)。上界固定为原厂 kernel2 起点(504)，
   不随运行时布局变化——即使紧凑布局把 UBI 放到 280，恢复原厂 kernel1
   (184..503) 也必须整段可写。BTL 与 U-Boot 代码段 (< MTD1_ENV_START_BLK=20)
   由上面的第一道检查始终拒绝，不受影响。mtd1 env 尾部(20..23) 仍按 env 规则。 */
	if (g_allow_mtd_restore_write &&
	    block >= (MTD1_ENV_START_BLK + MTD1_ENV_NR_BLKS) &&
	    block < MTD8_K2_START_BLK)
		return 1;
#else
	if (g_allow_mtd_restore_write &&
	    block >= (hw_is_f7610m0() ? 332U : g_ubi_start_blk))
		return 1;
#endif
	return 0;
}

/* Open a single-block permit for BootWeb self-update. The caller (the
 * runtime updater) runs inside the U-Boot-reserved mtd1 and must rewrite the
 * image window blk14..19, which is below MTD1_ENV_START_BLK and otherwise
 * refused by is_writable_block(). The permit is strictly one exact block and
 * is accepted ONLY if blk is inside [BOOTWEB_IMG_START_BLK,
 * BOOTWEB_IMG_END_BLK]; any other block is silently ignored and stays
 * protected. Caller MUST clear it with hw_bootweb_img_disallow() right after
 * finishing the block (normally in the same read-modify-write sequence). */
void hw_bootweb_img_allow(uint32_t blk)
{
	if (blk >= BOOTWEB_IMG_START_BLK && blk <= BOOTWEB_IMG_END_BLK)
		g_bwimg_allow_blk = blk;
}

void hw_bootweb_img_disallow(void)
{
	g_bwimg_allow_blk = 0xffffffffU;
}

static uint8_t g_nand_mfr;
static uint8_t g_nand_2plane;

static int is_two_plane_spinand(const uint8_t id[4])
{
	switch (id[0]) {
	case 0x2cU: /* Micron / ESMT M79A */
		return id[1] == 0x24U || id[1] == 0x25U ||
		       id[1] == 0x36U || id[1] == 0x9fU;
	case 0xc2U: /* Macronix */
		return id[1] == 0x20U || id[1] == 0x22U ||
		       id[1] == 0x24U || id[1] == 0xa0U ||
		       id[1] == 0xa4U;
	case 0x01U: /* SkyHigh */
		return id[1] == 0x25U || id[1] == 0x35U;
	case 0xe5U: /* Dosilicon */
		return id[1] == 0x72U || id[1] == 0x22U;
	case 0xbaU: /* Zetta */
		return id[1] == 0x72U;
	case 0xefU: /* Winbond W25N04KV */
		return id[1] == 0xaaU && id[2] == 0x23U;
	default:
		return 0;
	}
}

static inline uint32_t spinand_col(uint32_t block, uint32_t col)
{
	return g_nand_2plane ? (col | ((block & 1U) << 12)) : col;
}

int nand_init(uint8_t id_out[4])
{
	uint8_t cfg = 0;
	uint8_t need = 0x10U;

#ifdef SOC_ZX279132
	/* Enable SPIFC clocks and ensure CS0 is selected (bit 29 = 0) */
	mmio_w32(LSP0CRPM_BASE + 0x2cU, mmio_r32(LSP0CRPM_BASE + 0x2cU) | 0x13U);
	mmio_w32(LSP0CRPM_BASE + 0x3cU, mmio_r32(LSP0CRPM_BASE + 0x3cU) & ~0x20000000U);
#else
	/* Enable SPIFC wclk & pclk */
	mmio_w32(LSP0CRPM_BASE + 0x3cU, mmio_r32(LSP0CRPM_BASE + 0x3cU) | 0xc0U);
#endif
	udelay(10);

	bw_memset(id_out, 0, 4);
	if (spifc_exec(0x9f, 1, 0x00, 0, 0, NULL, id_out, 3) != 0)
		return -1;
	if (id_out[0] == 0x00U || id_out[0] == 0xffU) {
		if (spifc_exec(0x9f, 0, 0, 1, 0, NULL, id_out, 3) != 0)
			return -1;
	}
	g_nand_mfr = id_out[0];
	g_nand_2plane = (uint8_t)is_two_plane_spinand(id_out);
	if (g_nand_2plane)
		bprintf("[NAND] 2-plane SPI-NAND mode enabled (id=%02x %02x)\n",
			id_out[0], id_out[1]);

	/* Unlock all blocks & ensure internal ECC (and Winbond BUF=1) is enabled */
	if (id_out[0] == 0x01U && spinand_set_feature(0xa0, 0x02) != 0)
		return -1;
	if (spinand_set_feature(0xa0, 0x00) != 0)
		return -1;
	if (spinand_get_feature(0xb0, &cfg) != 0)
		return -1;
	if (id_out[0] == 0xefU)
		need = 0x18U;
	if ((cfg & need) != need)
		spinand_set_feature(0xb0, cfg | need);

	return 0;
}

int nand_block_is_bad(uint32_t block)
{
	uint8_t oob[4];
	uint32_t p;

	if (block >= NAND_TOTAL_BLOCKS)
		return 1;

	/* Check first 2 pages of the block for factory bad block marker */
	for (p = 0; p < 2; p++) {
		uint32_t page_idx = block * NAND_PAGES_PER_BLK + p;
		if (spinand_load_page_to_cache(page_idx, NULL) != 0)
			return 1;
		if (spifc_exec(0x03, 2, spinand_col(block, NAND_PAGE_SIZE), 1, 0, NULL, oob, 2) != 0)
			return 1;
		if (oob[0] != 0xffU)
			return 1;
	}
	return 0;
}

int nand_read_page(uint32_t block, uint32_t page, uint8_t *buf)
{
	uint8_t st = 0;
	uint32_t page_idx;

	if (block >= NAND_TOTAL_BLOCKS || page >= NAND_PAGES_PER_BLK)
		return -1;

	page_idx = block * NAND_PAGES_PER_BLK + page;
	if (spinand_load_page_to_cache(page_idx, &st) != 0)
		return -1;
	/* Micron 8-bit ECC (0x2c): bits[6:4] == 2 is uncorrectable; SkyHigh (0x01): bits[5:4] == 3 is uncorrectable */
	if (g_nand_mfr == 0x2cU) {
		if ((st & 0x70U) == 0x20U)
			bprintf("[NAND] warn: uncorrectable ECC blk=%u pg=%u st=0x%02x\n",
				block, page, st);
	} else if (g_nand_mfr == 0x01U) {
		if ((st & 0x30U) == 0x30U)
			bprintf("[NAND] warn: uncorrectable ECC blk=%u pg=%u st=0x%02x\n",
				block, page, st);
	} else if ((st & 0x30U) == 0x20U) {
		bprintf("[NAND] warn: uncorrectable ECC blk=%u pg=%u st=0x%02x\n",
			block, page, st);
	}

	return spifc_exec(0x03, 2, spinand_col(block, 0U), 1, 0, NULL, buf, NAND_PAGE_SIZE);
}

int nand_erase_block(uint32_t block)
{
	uint8_t st = 0;
	uint32_t row_addr;

	if (!is_writable_block(block)) {
		bprintf("[NAND] REFUSE erase on protected blk=%u!\n", block);
		return -1;
	}

	row_addr = block * NAND_PAGES_PER_BLK;
	if (spinand_write_enable() != 0)
		return -1;
	if (spifc_exec(0xd8, 3, row_addr, 0, 0, NULL, NULL, 0) != 0)
		return -1;
	if (spinand_wait_ready(&st) != 0)
		return -1;
	if (st & 0x04U) {
		bprintf("[NAND] E_FAIL blk=%u st=0x%02x\n", block, st);
		return -1;
	}
	return 0;
}

int nand_write_page(uint32_t block, uint32_t page, const uint8_t *buf)
{
	uint8_t st = 0;
	uint32_t row_addr;

	if (!is_writable_block(block) || page >= NAND_PAGES_PER_BLK) {
		bprintf("[NAND] REFUSE write on protected blk=%u pg=%u!\n", block, page);
		return -1;
	}

	row_addr = block * NAND_PAGES_PER_BLK + page;
	if (spinand_write_enable() != 0)
		return -1;
	if (spifc_exec(0x02, 2, spinand_col(block, 0U), 0, 1, buf, NULL, NAND_PAGE_SIZE) != 0)
		return -1;
	if (spifc_exec(0x10, 3, row_addr, 0, 0, NULL, NULL, 0) != 0)
		return -1;
	if (spinand_wait_ready(&st) != 0)
		return -1;
	if (st & 0x08U) {
		bprintf("[NAND] P_FAIL blk=%u pg=%u st=0x%02x\n", block, page, st);
		return -1;
	}
	return 0;
}

/* ---- Stage 2 "bootzpon" string-slot hook (bare-metal side) ---------------
 * Mirrors the installer patch so the hook can be applied/reverted from the
 * BootWeb console too. Three edits, all in the two writable data blocks
 * blk3/blk4 (mtd1 0x60000..0x9ffff), outside the RSA-verified prefix:
 *   1. 16-byte name slot: "bootzpon\0"+7*00 -> "run o;bootzpon\0\0"
 *   2. cmd_tbl.name u64:  slotVA -> slotVA+6
 *   3. Rela entry u64:    slotVA -> slotVA+6
 * +6 points at the embedded "bootzpon\0" copy inside the new slot, so the
 * fall-back command name still resolves. slotVA = file_off + 0x87fdf800.
 * Locate slot by strict context, require exactly two u64 pointers, and open
 * a single-block exact-match permit (g_s2hk_allow_blk) per edited block only
 * while rewriting it. */
#define BZP_SLOT_LEN	16U
#define BZP_MIN_OFF	0x60000U
#define BZP_SCAN_END	0xa0000U
#define BZP_VA_DELTA	0x87fdf800U
static const uint8_t bzp_orig[BZP_SLOT_LEN] = {
	'b','o','o','t','z','p','o','n', 0,0,0,0,0,0,0,0
};
static const uint8_t bzp_new[BZP_SLOT_LEN] = {
	'r','u','n',' ','o',';','b','o','o','t','z','p','o','n', 0,0
};
static const uint8_t bzp_after[8] = { 'B','o','o','t',' ','z','t','e' };
static uint8_t bzp_blk_buf[NAND_BLOCK_SIZE];
static uint8_t bzp_patch_buf[NAND_BLOCK_SIZE];

struct bzp_site {
	uint32_t slot_off;
	uint32_t ptr_off[2];
	int      applied;
};

static uint64_t bzp_rd64(const uint8_t *p)
{
	uint64_t v = 0U;
	int i;
	for (i = 7; i >= 0; i--)
		v = (v << 8) | (uint64_t)p[i];
	return v;
}
static void bzp_wr64(uint8_t *p, uint64_t v)
{
	int i;
	for (i = 0; i < 8; i++)
		p[i] = (uint8_t)(v >> (i * 8));
}

/* Scan blk3/blk4 page by page: unique 16-byte slot + exactly two aligned
 * u64 pointers to it. The slot context never crosses a page for known builds. */
static int bzp_scan_bm(struct bzp_site *site)
{
	uint32_t blk, pg, inpg, abs, base;
	int nslot = 0, nptr = 0, ap = 0;
	uint64_t want;
	uint32_t ptrs[2] = {0U, 0U};

	bw_memset(site, 0, sizeof(*site));
	for (blk = BZP_MIN_OFF / NAND_BLOCK_SIZE;
	     (blk + 1U) * NAND_BLOCK_SIZE <= BZP_SCAN_END; blk++) {
		if (nand_block_is_bad(blk))
			continue;
		for (pg = 0; pg < NAND_PAGES_PER_BLK; pg++) {
			if (nand_read_page(blk, pg, bzp_blk_buf) != 0)
				continue;
			base = blk * NAND_BLOCK_SIZE + pg * NAND_PAGE_SIZE;
			for (inpg = 1U;
			     inpg + BZP_SLOT_LEN + sizeof(bzp_after) <= NAND_PAGE_SIZE;
			     inpg++) {
				abs = base + inpg;
				if (abs < BZP_MIN_OFF || abs >= BZP_SCAN_END)
					continue;
				if (bzp_blk_buf[inpg - 1U] != 0U)
					continue;
				if (bw_memcmp(bzp_blk_buf + inpg, bzp_orig, BZP_SLOT_LEN) == 0 ||
				    bw_memcmp(bzp_blk_buf + inpg, bzp_new, BZP_SLOT_LEN) == 0) {
					if (bw_memcmp(bzp_blk_buf + inpg + BZP_SLOT_LEN,
						      bzp_after, sizeof(bzp_after)) != 0)
						continue;
					ap = (bw_memcmp(bzp_blk_buf + inpg, bzp_new,
							BZP_SLOT_LEN) == 0) ? 1 : 0;
					if (nslot == 0) {
						site->slot_off = abs;
						site->applied = ap;
					}
					nslot++;
				}
			}
			if (nslot > 0) { /* scan aligned u64 pointers in this page */
				want = (uint64_t)site->slot_off + BZP_VA_DELTA +
				       (site->applied ? 6U : 0U);
				for (inpg = 0U; inpg + 8U <= NAND_PAGE_SIZE; inpg += 8U) {
					if (bzp_rd64(bzp_blk_buf + inpg) == want) {
						if (nptr < 2)
							ptrs[nptr] = base + inpg;
						nptr++;
					}
				}
			}
		}
	}
	if (nslot != 1 || nptr != 2)
		return -1;
	site->ptr_off[0] = ptrs[0];
	site->ptr_off[1] = ptrs[1];
	return 0;
}

/* Rewrite one block applying the edits that fall in it. Verify no other byte
 * changed, else roll back. */
static int bzp_write_block_bm(uint32_t blk, uint32_t slot_off,
			      uint32_t p0, uint32_t p1, uint64_t pval, int apply)
{
	uint32_t page, base = blk * NAND_BLOCK_SIZE;
	uint32_t rels[3], lens[3];
	int n = 0, ok = 0, j;
	uint8_t vals[3][16];

	if ((slot_off & ~(NAND_BLOCK_SIZE - 1U)) == blk) {
		rels[n] = slot_off - base; lens[n] = BZP_SLOT_LEN;
		bw_memcpy(vals[n], apply ? bzp_new : bzp_orig, BZP_SLOT_LEN); n++;
	}
	if ((p0 & ~(NAND_BLOCK_SIZE - 1U)) == blk) {
		rels[n] = p0 - base; lens[n] = 8U; bzp_wr64(vals[n], pval); n++;
	}
	if ((p1 & ~(NAND_BLOCK_SIZE - 1U)) == blk) {
		rels[n] = p1 - base; lens[n] = 8U; bzp_wr64(vals[n], pval); n++;
	}
	if (n == 0 || nand_block_is_bad(blk))
		return -1;
	for (page = 0; page < NAND_PAGES_PER_BLK; page++)
		if (nand_read_page(blk, page, bzp_blk_buf + page * NAND_PAGE_SIZE) != 0)
			return -1;
	bw_memcpy(bzp_patch_buf, bzp_blk_buf, NAND_BLOCK_SIZE);
	for (j = 0; j < n; j++)
		bw_memcpy(bzp_patch_buf + rels[j], vals[j], lens[j]);
	g_s2hk_allow_blk = blk;
	ok = (nand_erase_block(blk) == 0);
	for (page = 0; ok && page < NAND_PAGES_PER_BLK; page++)
		if (nand_write_page(blk, page, bzp_patch_buf + page * NAND_PAGE_SIZE) != 0)
			ok = 0;
	if (ok) {
		for (page = 0; page < NAND_PAGES_PER_BLK; page++)
			if (nand_read_page(blk, page,
					   bzp_patch_buf + page * NAND_PAGE_SIZE) != 0) { ok = 0; break; }
	}
	if (ok) {
		for (j = 0; j < n; j++)
			bw_memcpy(bzp_patch_buf + rels[j], bzp_blk_buf + rels[j], lens[j]);
		if (bw_memcmp(bzp_blk_buf, bzp_patch_buf, NAND_BLOCK_SIZE) != 0)
			ok = 0;
	}
	if (!ok) {
		for (page = 0; page < NAND_PAGES_PER_BLK; page++)
			nand_write_page(blk, page, bzp_blk_buf + page * NAND_PAGE_SIZE);
		g_s2hk_allow_blk = 0xffffffffU;
		bprintf("[BZP] write/verify failed @blk%u; rolled back.\n", blk);
		return -1;
	}
	g_s2hk_allow_blk = 0xffffffffU;
	return 0;
}

/* action: 0=check, 1=apply, 2=revert. Returns 0 ok (check sets *state_out), -1 err. */
int bk_bootzpon_hook(int action, int *state_out)
{
	struct bzp_site site;
	uint32_t b0, b1, pval;
	int apply = (action == 1);

	if (bzp_scan_bm(&site) != 0) {
		bprintf("[BZP] bootzpon slot/pointers not found or not unique.\n");
		return -1;
	}
	if (action == 0) {
		if (state_out) *state_out = site.applied;
		bprintf("[BZP] state: %s (slot=0x%x)\n",
			site.applied ? "applied" : "original", site.slot_off);
		return 0;
	}
	if (site.applied == apply) {
		if (state_out) *state_out = site.applied;
		bprintf("[BZP] already in target state; no write.\n");
		return 0;
	}
	pval = site.slot_off + BZP_VA_DELTA + (apply ? 6U : 0U);
	b0 = site.slot_off & ~(NAND_BLOCK_SIZE - 1U);
	b1 = site.ptr_off[0] & ~(NAND_BLOCK_SIZE - 1U);
	if (bzp_write_block_bm(b0, site.slot_off, site.ptr_off[0], site.ptr_off[1],
			       pval, apply) != 0)
		return -1;
	if (b1 != b0 &&
	    bzp_write_block_bm(b1, site.slot_off, site.ptr_off[0], site.ptr_off[1],
			       pval, apply) != 0) {
		bprintf("[BZP] WARNING: blk%u rewritten, blk%u failed -> partial hook!\n", b0, b1);
		return -1;
	}
	if (state_out) *state_out = apply ? 1 : 0;
	bprintf("[BZP] %s OK (slot=0x%x).\n", apply ? "applied" : "reverted", site.slot_off);
	return 0;
}

#ifdef SOC_ZX279132
static const struct mtd_info_entry g_mtd_table_g7615[11] = {
	{ "u-boot",         0x0000000U, 0x0300000U },
	{ "others",         0x0300000U, 0x0200000U },
	{ "parameter_tags", 0x0500000U, 0x0200000U },
	{ "wlan",           0x0700000U, 0x0200000U },
	{ "usercfg",        0x0900000U, 0x0800000U },
	{ "middle",         0x1100000U, 0x0600000U },
	{ "kernel1",        0x1700000U, 0x2800000U },
	{ "kernel2",        0x3f00000U, 0x2800000U },
	{ "osgi1",          0x6700000U, 0x3200000U },
	{ "osgi2",          0x9900000U, 0x3200000U },
	{ "plugin_data",    0xcb00000U, 0x3500000U },
};

static int buf_contains_str(const void *hay, size_t hay_len, const char *needle)
{
	const uint8_t *h = (const uint8_t *)hay;
	size_t nlen = bw_strlen(needle);
	size_t i;

	if (nlen == 0U || hay_len < nlen)
		return 0;
	for (i = 0; i <= hay_len - nlen; i++) {
		if (bw_memcmp(h + i, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

int hw_is_f7610m0(void)
{
	return 0;
}

int hw_is_hx5_fm1pro(void)
{
	static int s_is_hx5 = -1;
	static uint8_t pg[NAND_PAGE_SIZE];
	struct zxbw_state st;
	uint32_t blk, p;

	if (s_is_hx5 >= 0)
		return s_is_hx5;

	/* 1. Detect OEM kernel1 product string in ZTE firmware header at 0x01700000+0x180 */
	for (blk = KERNEL1_START_BLK; blk < KERNEL1_START_BLK + 8U; blk++) {
		if (nand_block_is_bad(blk))
			continue;
		if (nand_read_page(blk, 0, pg) == 0 &&
		    le32_r(pg + 0) == 0x99999999U &&
		    le32_r(pg + 4) == 0x44444444U &&
		    le32_r(pg + 8) == 0x55555555U &&
		    le32_r(pg + 12) == 0xaaaaaaaaU) {
			if (buf_contains_str(pg + 0x180U, 0x40U, "HX5")) {
				s_is_hx5 = 1;
				return s_is_hx5;
			}
			if (buf_contains_str(pg + 0x180U, 0x40U, "G761")) {
				s_is_hx5 = 0;
				return s_is_hx5;
			}
		}
		break;
	}

	/* 2. Check persisted board flag in zxbw_state */
	if (zxbw_load_state(&st) == 0) {
		uint8_t bf = st.reserved0 & ZXBW_BOARD_MASK;
		if (bf == ZXBW_BOARD_HX5_FM1PRO) {
			s_is_hx5 = 1;
			return s_is_hx5;
		}
		if (bf == ZXBW_BOARD_G7615) {
			s_is_hx5 = 0;
			return s_is_hx5;
		}
	}

	/* 3. Fallback: scan U-Boot env for vid=155 */
	for (blk = MTD1_ENV_START_BLK; blk < MTD1_ENV_START_BLK + MTD1_ENV_NR_BLKS; blk++) {
		if (nand_block_is_bad(blk))
			continue;
		for (p = 0; p < 4U; p++) {
			if (nand_read_page(blk, p, pg) != 0)
				break;
			if (buf_contains_str(pg, NAND_PAGE_SIZE, "vid=155")) {
				s_is_hx5 = 1;
				return s_is_hx5;
			}
		}
		break;
	}

	s_is_hx5 = 0;
	return s_is_hx5;
}

const char *hw_get_model_name(void)
{
	return hw_is_hx5_fm1pro() ? "HX5-FM1Pro (256MB)" : "ZXHN G7615 (256MB)";
}

const struct mtd_info_entry *get_mtd_table(uint32_t *count)
{
	if (count)
		*count = 11U;
	return g_mtd_table_g7615;
}
#else
static const struct mtd_info_entry g_mtd_table_f7610u[13] = {
	{ "bootrom",        0x0000000U, 0x0020000U },
	{ "u-boot",         0x0020000U, 0x00e0000U },
	{ "others",         0x0100000U, 0x0080000U },
	{ "parameter-tags", 0x0180000U, 0x0100000U },
	{ "wlan",           0x0280000U, 0x0100000U },
	{ "usercfg",        0x0380000U, 0x0200000U },
	{ "middleware",     0x0580000U, 0x0100000U },
	{ "kernel1",        0x0680000U, 0x3000000U },
	{ "kernel2",        0x3680000U, 0x3000000U },
	{ "framework1",     0x6680000U, 0x1000000U },
	{ "framework2",     0x7680000U, 0x1000000U },
	{ "preplugin_data", 0x8680000U, 0x1800000U },
	{ "plugin_data",    0x9e80000U, 0x6180000U },
};

static const struct mtd_info_entry g_mtd_table_f7610m0[12] = {
	{ "bootrom",        0x0000000U, 0x0020000U },
	{ "u-boot",         0x0020000U, 0x00e0000U },
	{ "others",         0x0100000U, 0x0080000U },
	{ "parameter_tags", 0x0180000U, 0x0100000U },
	{ "wlan",           0x0280000U, 0x0100000U },
	{ "usercfg",        0x0380000U, 0x0200000U },
	{ "middle",         0x0580000U, 0x0100000U },
	{ "kernel1",        0x0680000U, 0x2300000U },
	{ "kernel2",        0x2980000U, 0x2300000U },
	{ "osgi1",          0x4c80000U, 0x3900000U },
	{ "osgi2",          0x8580000U, 0x3900000U },
	{ "plugin_data",    0xbe80000U, 0x4180000U },
};

int hw_is_f7610m0(void)
{
	static int s_is_m0 = -1;
	static uint8_t pg[NAND_PAGE_SIZE];
	struct zxbw_state st;
	uint32_t blk;

	if (s_is_m0 >= 0)
		return s_is_m0;

	/* Detect OEM kernel1 partition size in ZTE firmware header at 0x00680000 */
	for (blk = 52U; blk < 60U; blk++) {
		if (nand_block_is_bad(blk))
			continue;
		if (nand_read_page(blk, 0, pg) == 0 &&
		    le32_r(pg + 0) == 0x99999999U &&
		    le32_r(pg + 4) == 0x44444444U &&
		    le32_r(pg + 8) == 0x55555555U &&
		    le32_r(pg + 12) == 0xaaaaaaaaU &&
		    le32_r(pg + 0x160U) == 0x00680000U) {
			uint32_t k1_sz = le32_r(pg + 0x164U);
			if (k1_sz == 0x02300000U) {
				s_is_m0 = 1;
				return s_is_m0;
			}
			if (k1_sz == 0x03000000U) {
				s_is_m0 = 0;
				return s_is_m0;
			}
		}
		break;
	}

	if (zxbw_load_state(&st) == 0 &&
	    (st.reserved0 & ZXBW_BOARD_MASK) == ZXBW_BOARD_F7610M0) {
		s_is_m0 = 1;
	} else {
		s_is_m0 = 0;
	}
	return s_is_m0;
}

int hw_is_hx5_fm1pro(void)
{
	return 0;
}

const char *hw_get_model_name(void)
{
	return hw_is_f7610m0() ? "F7610 / F7610M0 (256MB)" : "F7610U / F4610U (256MB)";
}

const struct mtd_info_entry *get_mtd_table(uint32_t *count)
{
	if (hw_is_f7610m0()) {
		if (count)
			*count = 12U;
		return g_mtd_table_f7610m0;
	}
	if (count)
		*count = 13U;
	return g_mtd_table_f7610u;
}
#endif

int nand_read_mtd_range(uint32_t mtd_idx, uint32_t offset, uint8_t *out, uint32_t len)
{
	static uint8_t page_buf[NAND_PAGE_SIZE];
	uint32_t cnt = 0;
	const struct mtd_info_entry *tbl = get_mtd_table(&cnt);
	uint32_t start_blk, end_blk, cur_blk;
	uint32_t logical_off = 0, copied = 0;

	if (mtd_idx >= cnt)
		return -1;
	if (offset + len > tbl[mtd_idx].size)
		return -1;

	start_blk = tbl[mtd_idx].offset / NAND_BLOCK_SIZE;
	end_blk = (tbl[mtd_idx].offset + tbl[mtd_idx].size) / NAND_BLOCK_SIZE;

	for (cur_blk = start_blk; cur_blk < end_blk && copied < len; cur_blk++) {
		uint32_t pg;
		if (nand_block_is_bad(cur_blk))
			continue;
		if (logical_off + NAND_BLOCK_SIZE <= offset) {
			logical_off += NAND_BLOCK_SIZE;
			continue;
		}
		for (pg = 0; pg < NAND_PAGES_PER_BLK && copied < len; pg++) {
			uint32_t pg_off = logical_off + pg * NAND_PAGE_SIZE;
			uint32_t in_pg_start = 0, take;
			if (pg_off + NAND_PAGE_SIZE <= offset)
				continue;
			if (nand_read_page(cur_blk, pg, page_buf) != 0)
				return -1;
			if (offset > pg_off)
				in_pg_start = offset - pg_off;
			take = NAND_PAGE_SIZE - in_pg_start;
			if (take > len - copied)
				take = len - copied;
			bw_memcpy(out + copied, page_buf + in_pg_start, take);
			copied += take;
		}
		logical_off += NAND_BLOCK_SIZE;
	}

	return (copied == len) ? 0 : -1;
}
