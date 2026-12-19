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

	/* Ensure PinMux1 GPIO/RGMII/MDIO pads match G7615/HX5-FM1Pro hardware before touching GPIOs */
	static const uint32_t pinmux1_init[6] = {
		0x1e00c8e7U, 0x096d8258U, 0x0007fbffU,
		0x5569b6dbU, 0x000007a5U, 0x000000fbU,
	};
	for (i = 0; i < 6U; i++)
		mmio_w32(PINMUX1_BASE + (i * 4U), pinmux1_init[i]);
	/* Ensure external/internal PHYs are out of reset */
	gpio_set_output(GPIO_PHY_RST, 1);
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
	/* G7615/HX5-FM1Pro LEDs are active-low */
	gpio_set_output(pin, on ? 0 : 1);
}

void soc_reset(void)
{
	bprintf("[BootWeb] Rebooting SoC...\n");
	uart_flush();
	mdelay(20);
	mmio_w32(TOPCRM_BASE + 0x204U, 1U);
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

/* ---------- 原厂分区布局按 vid + 产品串识别 ----------
 * 同一颗 ZX279132 的运营商版本分区表不同。以 U-Boot env 的 bootcmd 里
 * "vid=NNN" 为首判据(155=HX5, 91=电信, 141=移动/标准);
 * vid=141 里混有兩種机型, 再读 kernel1/kernel2 ZTE 包头 +0x180 的产品串:
 *   "ZXHN G7610" -> 联通 G7615 布局(48MiB 内核, 11 分区)
 *   (G7610 是 ZTE 通用产品串代号, 非机型名; 电信版包头也是它)
 *   "ZXHN G761x" -> 标准布局(40MiB 内核)
 * 读不到(第三方内核覆盖)按标准兜底, 可在网页右上角手动切联通。
 * vid 缓存, 首次使用时探测; 无法识别按标准布局(向后兼容)。 */
static int s_part_layout = -1;	/* -1=未探测, BW_PT_STD/BW_PT_TELECOM/BW_PT_UNICOM */
static uint32_t s_part_vid;
/* 分区刷写页手动覆盖: -1=按 vid 自动, 否则 BW_PT_STD/BW_PT_TELECOM/BW_PT_UNICOM。
 * 仅内存态, 重启后清空回到自动识别; 让用户在识别不准时人工指定表。 */
static int s_part_layout_manual = -1;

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

/* vid=141 时区分联通版与标准 G7615(产品串 G7610 vs G761x): 读 kernel1 的 ZTE 头
 * +0x180 产品串; kernel1 被第三方覆盖时回退扫 kernel2 的两个候选起点
 * (标准 504 / 48M 布局 568)。返回 1=联通, 0=标准/未识别。 */
static int unicom_probe_product(void)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	static const uint32_t probe_blks[3] = {
		KERNEL1_START_BLK,	/* 184: kernel1 起点 */
		568U,			/* 48M 布局 kernel2 起点 */
		MTD8_K2_START_BLK,	/* 504: 标准 kernel2 起点 */
	};
	uint32_t i;

	for (i = 0U; i < 3U; i++) {
		uint32_t blk = probe_blks[i];
		if (nand_block_is_bad(blk))
			continue;
		if (nand_read_page(blk, 0, pg) != 0)
			continue;
		if (le32_r(pg + 0) != 0x99999999U ||
		    le32_r(pg + 4) != 0x44444444U ||
		    le32_r(pg + 8) != 0x55555555U ||
		    le32_r(pg + 12) != 0xaaaaaaaaU)
			continue;
		if (buf_contains_str(pg + 0x180U, 0x40U, "G7610"))
			return 1;
		if (buf_contains_str(pg + 0x180U, 0x40U, "G761"))
			return 0;
	}
	return 0;
}

void hw_set_part_layout_manual(int layout)
{
	s_part_layout_manual = (layout == (int)BW_PT_TELECOM ||
				layout == (int)BW_PT_UNICOM ||
				layout == (int)BW_PT_STD) ? layout : -1;
}

int hw_get_part_layout_manual(void)
{
	return s_part_layout_manual;
}

uint32_t hw_partition_vid(void)
{
	char bc[ZXBW_ENV_VALUE_MAX + 1];
	const char *p;

	if (s_part_layout >= 0)
		return s_part_vid;
	s_part_layout = BW_PT_STD;
	s_part_vid = 0U;
	if (zxbw_env_get("bootcmd", bc, sizeof(bc)) != 0)
		return 0U;
	p = bc;
	while (*p) {
		if (p[0] == 'v' && p[1] == 'i' && p[2] == 'd' && p[3] == '=' &&
		    p[4] >= '0' && p[4] <= '9') {
			uint32_t v = 0U;
			const char *q = p + 4;
			while (*q >= '0' && *q <= '9' && v < 10000U) {
				v = v * 10U + (uint32_t)(*q - '0');
				q++;
			}
			s_part_vid = v;
			if (v == BW_VID_TELECOM)
				s_part_layout = BW_PT_TELECOM;
			else if (v == BW_VID_CMCC && unicom_probe_product())
				s_part_layout = BW_PT_UNICOM;
			return v;
		}
		p++;
	}
	return 0U;
}

int hw_is_telecom_layout(void)
{
	/* 手动覆盖优先(分区刷写页右上角切换); 否则按 vid 自动识别。 */
	if (s_part_layout_manual >= 0)
		return s_part_layout_manual == (int)BW_PT_TELECOM;
	(void)hw_partition_vid();
	return s_part_layout == BW_PT_TELECOM;
}

int hw_is_unicom_layout(void)
{
	if (s_part_layout_manual >= 0)
		return s_part_layout_manual == (int)BW_PT_UNICOM;
	(void)hw_partition_vid();
	return s_part_layout == BW_PT_UNICOM;
}

static int hw_is_48m_kernel_layout(void)
{
	return hw_is_telecom_layout() || hw_is_unicom_layout();
}

uint32_t hw_oem_kernel1_blk(void)
{
	/* 各版 kernel1 都从 blk184 (0x1700000) 起 */
	return KERNEL1_START_BLK;
}

uint32_t hw_oem_kernel1_nr_blks(void)
{
	/* 标准 mtd7 kernel1 40MiB=320块; 电信/联通 48MiB=384块 */
	return hw_is_48m_kernel_layout() ? 384U : (MTD8_K2_START_BLK - KERNEL1_START_BLK);
}

uint32_t hw_oem_kernel2_blk(void)
{
	/* 标准 kernel2=mtd8@blk504; 电信 mtd10 / 联通 mtd8 @0x4700000=blk568 */
	return hw_is_48m_kernel_layout() ? 568U : MTD8_K2_START_BLK;
}

/* OEM 默认 UBI 起点: 标准 blk504 / 电信 blk568 (kernel2 起点)。
 * 刷 OpenWrt 后统一 UBI 从这里开始, 是布局探测的 OEM 基准。 */
static uint32_t oem_ubi_start_blk(void)
{
	return hw_oem_kernel2_blk();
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
 * 固件作者可自定义分区表; 布局在运行时自动识别:
 *   固件包 DTB fixed-partitions 声明(刷写时解析) > env recipe > flash 探测
 *   > 老 OEM 默认 (kernel1@184 + kernel2 起 UBI).
 * 任何写入目标不得低于 FLASH_WRITE_FLOOR_OFF(块24, mtd1 U-Boot 段尾);
 * 写入范围严格取 DTB 声明的目标分区(不重叠其他分区), 上限为 flash 末尾.
 * env 记录(kstart/klen/ustart/ulen/rsize)在刷写后持久化. */
uint32_t g_kern_start_blk;
uint32_t g_kern_nr_blks;
uint32_t g_ubi_start_blk;
uint32_t g_ubi_nr_blks;
uint32_t g_rootfs_start_blk;
uint32_t g_rootfs_nr_blks;
uint32_t g_rdata_start_blk;
uint32_t g_rdata_nr_blks;
uint32_t g_ubi_min_good;

static void layout_apply(uint32_t kern_start, uint32_t kern_nr,
			 uint32_t ubi_start, uint32_t ubi_nr,
			 uint32_t rootfs_nr)
{
	/* 块索引版校验: 非法布局回落到运行时老 OEM 默认布局
	 * (kernel1@184+320 块, UBI 从 kernel2@504 起到可用区末). */
	if (kern_start < FLASH_WRITE_FLOOR_OFF / NAND_BLOCK_SIZE ||
	    kern_nr == 0U ||
	    ubi_start < FLASH_WRITE_FLOOR_OFF / NAND_BLOCK_SIZE ||
	    ubi_nr == 0U ||
	    kern_start + kern_nr > ubi_start ||
	    ubi_start + ubi_nr > NAND_TOTAL_BLOCKS ||
	    ubi_nr > UBI_PART_MAX_BLKS ||
	    (rootfs_nr != 0U &&
	     (rootfs_nr >= ubi_nr || ubi_start + rootfs_nr > NAND_TOTAL_BLOCKS))) {
		kern_start = KERNEL1_START_BLK;
		kern_nr = hw_oem_kernel1_nr_blks();
		ubi_start = oem_ubi_start_blk();
		ubi_nr = NAND_TOTAL_BLOCKS - ubi_start;
		rootfs_nr = 0U;
	}
	g_kern_start_blk = kern_start;
	g_kern_nr_blks = kern_nr;
	g_ubi_start_blk = ubi_start;
	g_ubi_nr_blks = ubi_nr;
	if (rootfs_nr != 0U && rootfs_nr < ubi_nr) {
		g_rootfs_start_blk = ubi_start;
		g_rootfs_nr_blks = rootfs_nr;
		g_rdata_start_blk = ubi_start + rootfs_nr;
		g_rdata_nr_blks = ubi_nr - rootfs_nr;
	} else {
		g_rootfs_start_blk = ubi_start;
		g_rootfs_nr_blks = ubi_nr;
		g_rdata_start_blk = 0U;
		g_rdata_nr_blks = 0U;
	}
	g_ubi_min_good = ubi_nr > 104U ? ubi_nr - 104U : 1U;
	ubi_invalidate_cache();
}

/* 环境变量里的十六进制 u32; 0=读到, -1=缺失/格式错。 */
static int layout_env_hex_u32(const char *key, uint32_t *out)
{
	char val[ZXBW_ENV_VALUE_MAX];
	const char *s;
	uint32_t v = 0U;
	int i = 0;

	if (zxbw_env_get(key, val, sizeof(val)) != 0)
		return -1;
	s = val;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		s += 2;
	if (s[0] == '\0')
		return -1;
	while (s[i] != '\0') {
		char c = s[i];
		uint32_t nib;
		if (i >= 8)
			return -1;
		if (c >= '0' && c <= '9')
			nib = (uint32_t)(c - '0');
		else if (c >= 'a' && c <= 'f')
			nib = (uint32_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			nib = (uint32_t)(c - 'A' + 10);
		else
			return -1;
		v = (v << 4) | nib;
		i++;
	}
	*out = v;
	return 0;
}

/* 找第一个连续 ≥8 块 UBI# 的区域起点；没有返回 0。 */
static uint32_t layout_probe(void)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t blk, run;

	for (blk = FLASH_WRITE_FLOOR_OFF / NAND_BLOCK_SIZE;
	     blk + 8U <= NAND_TOTAL_BLOCKS; blk++) {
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

/* 在 [floor, ubi_start) 里找内核区起点: 页 0 是 FDT 魔数且 totalsize 合理。
 * 用于找回旧/自定义 DTB 布局刷写后的内核区位置；找不到返回 0。 */
static uint32_t kern_fit_probe(uint32_t ubi_start)
{
	static uint8_t pg[NAND_PAGE_SIZE];
	uint32_t blk, tsz;

	for (blk = FLASH_WRITE_FLOOR_OFF / NAND_BLOCK_SIZE;
	     blk + 8U <= ubi_start; blk++) {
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
	uint32_t ks = 0U, kl = 0U, us = 0U, ul = 0U, rs = 0U;
	uint32_t floor_blk = FLASH_WRITE_FLOOR_OFF / NAND_BLOCK_SIZE;
	int kmode_ubi = 0;

	layout_apply(KERNEL1_START_BLK, hw_oem_kernel1_nr_blks(),
		     oem_ubi_start_blk(), NAND_TOTAL_BLOCKS - oem_ubi_start_blk(),
		     0U);

	if (zxbw_load_state(&st) == 0) {
		if (st.recipe_magic == ZXBW_RECIPE_MAGIC) {
			ks = st.kern_start;
			kl = st.kern_len;
			kmode_ubi = (st.kern_read_mode == ZXBW_KREAD_UBI_VOL);

			/* 新格式: env 完整记录 kernel 分区 + UBI 区几何
			 * (kstart/klen = kernel 分区, ustart/ulen = rootfs+
			 * rootfs_data, rsize = rootfs 拆叠大小). */
			if (layout_env_hex_u32("ustart", &us) == 0 &&
			    layout_env_hex_u32("ulen", &ul) == 0) {
				uint32_t rnb = 0U;

				(void)layout_env_hex_u32("rsize", &rs);
				if ((ks % NAND_BLOCK_SIZE) == 0U &&
				    (kl % NAND_BLOCK_SIZE) == 0U &&
				    (us % NAND_BLOCK_SIZE) == 0U &&
				    (ul % NAND_BLOCK_SIZE) == 0U &&
				    kl != 0U && ul != 0U &&
				    ks / NAND_BLOCK_SIZE >= floor_blk &&
				    us / NAND_BLOCK_SIZE >= floor_blk &&
				    (rs % NAND_BLOCK_SIZE) == 0U) {
					if (rs != 0U &&
					    rs / NAND_BLOCK_SIZE < ul / NAND_BLOCK_SIZE)
						rnb = rs / NAND_BLOCK_SIZE;
					layout_apply(ks / NAND_BLOCK_SIZE,
						     kl / NAND_BLOCK_SIZE,
						     us / NAND_BLOCK_SIZE,
						     ul / NAND_BLOCK_SIZE,
						     rnb);
					bprintf("[BootWeb] layout from env recipe (%s): "
						"kern@%u+%u ubi@%u+%u\n",
						kmode_ubi ? "ubi" : "rawfit",
						(unsigned)g_kern_start_blk,
						(unsigned)g_kern_nr_blks,
						(unsigned)g_ubi_start_blk,
						(unsigned)g_ubi_nr_blks);
					return;
				}
			}

			/* 旧格式兼容: 无 ustart/ulen:
			 *   rawfit: kstart/klen = 内核写区(kernel 起点..UBI 起点,
			 *           旧版含 bootmeta 间隙), UBI 从末尾起到 flash 尾;
			 *   ubi:    kstart/klen = UBI 区(内核在 UBI 卷内),
			 *           内核分区用编译期板级 DTS 默认。 */
			if ((ks % NAND_BLOCK_SIZE) == 0U &&
			    (kl % NAND_BLOCK_SIZE) == 0U && kl != 0U &&
			    ks >= floor_blk * NAND_BLOCK_SIZE &&
			    (uint64_t)ks + (uint64_t)kl <=
				(uint64_t)NAND_TOTAL_BLOCKS * NAND_BLOCK_SIZE) {
				if (!kmode_ubi) {
					uint32_t rk = ks / NAND_BLOCK_SIZE;
					uint32_t rn = kl / NAND_BLOCK_SIZE;
					uint32_t uk = rk + rn;
					if (uk >= floor_blk + 8U &&
					    uk < NAND_TOTAL_BLOCKS) {
						layout_apply(rk, rn, uk,
							     NAND_TOTAL_BLOCKS - uk,
							     0U);
						bprintf("[BootWeb] layout from legacy recipe "
							"(rawfit): kern@%u+%u ubi@%u+%u\n",
							(unsigned)g_kern_start_blk,
							(unsigned)g_kern_nr_blks,
							(unsigned)g_ubi_start_blk,
							(unsigned)g_ubi_nr_blks);
						return;
					}
				} else {
					uint32_t uk = ks / NAND_BLOCK_SIZE;
					uint32_t un = kl / NAND_BLOCK_SIZE;
					if (uk >= floor_blk + 8U &&
					    uk < NAND_TOTAL_BLOCKS) {
						if (uk + un > NAND_TOTAL_BLOCKS)
							un = NAND_TOTAL_BLOCKS - uk;
						layout_apply(KERNEL1_START_BLK,
							     hw_oem_kernel1_nr_blks(),
							     uk, un, 0U);
						bprintf("[BootWeb] layout from legacy recipe "
							"(ubi): kern@%u+%u ubi@%u+%u\n",
							(unsigned)g_kern_start_blk,
							(unsigned)g_kern_nr_blks,
							(unsigned)g_ubi_start_blk,
							(unsigned)g_ubi_nr_blks);
						return;
					}
				}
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
		if (probe != 0U && probe != oem_ubi_start_blk() &&
		    probe < NAND_TOTAL_BLOCKS &&
		    NAND_TOTAL_BLOCKS - probe <= UBI_PART_MAX_BLKS) {
			kern = kern_fit_probe(probe);
			if (kern == 0U || kern < FLASH_WRITE_FLOOR_OFF / NAND_BLOCK_SIZE ||
			    kern >= probe)
				kern = KERNEL1_START_BLK;
			layout_apply(kern, probe - kern,
				     probe, NAND_TOTAL_BLOCKS - probe, 0U);
			bprintf("[BootWeb] layout: probed kern@%u+%u ubi@%u+%u\n",
				(unsigned)g_kern_start_blk,
				(unsigned)g_kern_nr_blks,
				(unsigned)g_ubi_start_blk,
				(unsigned)g_ubi_nr_blks);
			return;
		}
		layout_apply(KERNEL1_START_BLK, hw_oem_kernel1_nr_blks(),
			     oem_ubi_start_blk(),
			     NAND_TOTAL_BLOCKS - oem_ubi_start_blk(), 0U);
		bprintf("[BootWeb] layout: OEM default kern@%u+%u ubi@%u+%u\n",
			(unsigned)g_kern_start_blk, (unsigned)g_kern_nr_blks,
			(unsigned)g_ubi_start_blk, (unsigned)g_ubi_nr_blks);
		return;
	}

	if (lay == BW_LAYOUT_COMPACT) {
		/* 旧紧凑锁: 内核 12MiB @184, UBI 280..flash 尾 */
		layout_apply(KERNEL1_START_BLK, 96U, 280U,
			     NAND_TOTAL_BLOCKS - 280U, 0U);
	} else {
		/* 旧 OEM 锁: kernel1 @184 (40M/48M), UBI 从 kernel2 起到 flash 尾 */
		uint32_t k1n = hw_oem_kernel1_nr_blks();
		uint32_t k2 = oem_ubi_start_blk();
		layout_apply(KERNEL1_START_BLK, k1n, k2,
			     NAND_TOTAL_BLOCKS - k2, 0U);
	}
	bprintf("[BootWeb] layout locked (%s): kern@%u+%u ubi@%u+%u \n",
		lay == BW_LAYOUT_COMPACT ? "compact" : "oem",
		(unsigned)g_kern_start_blk, (unsigned)g_kern_nr_blks,
		(unsigned)g_ubi_start_blk, (unsigned)g_ubi_nr_blks);
}

int bw_layout_select(uint32_t which)
{
	struct zxbw_state st;
	uint32_t which_save;

	if (which == BW_LAYOUT_AUTO) {
		if (zxbw_load_state(&st) == 0) {
			st.reserved0 &= (uint8_t)~ZXBW_LAYOUT_MASK;
			zxbw_save_state(&st);
		}
		bw_layout_init();
		return 0;
	}
	if (which == BW_LAYOUT_OEM) {
		uint32_t k1n = hw_oem_kernel1_nr_blks();
		uint32_t k2 = oem_ubi_start_blk();
		layout_apply(KERNEL1_START_BLK, k1n, k2,
			     NAND_TOTAL_BLOCKS - k2, 0U);
		which_save = ZXBW_LAYOUT_OEM;
	} else if (which == BW_LAYOUT_COMPACT) {
		layout_apply(KERNEL1_START_BLK, 96U, 280U,
			     NAND_TOTAL_BLOCKS - 280U, 0U);
		which_save = ZXBW_LAYOUT_COMPACT;
	} else {
		return -1;
	}
	if (zxbw_load_state(&st) == 0) {
		st.reserved0 = (uint8_t)((st.reserved0 & ~ZXBW_LAYOUT_MASK) |
					 (uint8_t)which_save);
		zxbw_save_state(&st);
	}
	ubi_invalidate_cache();
	bprintf("[BootWeb] layout locked: %s\n",
		which == BW_LAYOUT_COMPACT ? "compact" : "oem");
	return 0;
}

/* 固件包 DTB 声明的布局: 直接应用并清手动锁。
 * 写入区严格为 kernel 分区 + 统一 UBI 区(rootfs+rootfs_data), 不含
 * bootmeta / bbt_reserved; 红线与越界由调用方先行校验后这里再兜底。 */
void bw_layout_set(uint32_t kern_start, uint32_t kern_nr,
		   uint32_t ubi_start, uint32_t ubi_nr, uint32_t rootfs_nr)
{
	struct zxbw_state st;

	layout_apply(kern_start, kern_nr, ubi_start, ubi_nr, rootfs_nr);
	if (zxbw_load_state(&st) == 0) {
		st.reserved0 &= (uint8_t)~ZXBW_LAYOUT_MASK;
		zxbw_save_state(&st);
	}
	ubi_invalidate_cache();
	bprintf("[BootWeb] layout from firmware DTB: kern@%u+%u "
		"rootfs@%u+%u rdata@%u+%u\n",
		(unsigned)g_kern_start_blk, (unsigned)g_kern_nr_blks,
		(unsigned)g_rootfs_start_blk, (unsigned)g_rootfs_nr_blks,
		(unsigned)g_rdata_start_blk, (unsigned)g_rdata_nr_blks);
}

/* 自定义 o 链引导 (reserved0 bit3)。语义: 刷写/切换时由 ubi_flash.c 的
 * uboot_env_apply_boot_mode() 置位并把 env `o` 写成预读内核分区的自定义链
 * (启动 BootWeb 前 `nand read 0x88000000 $(kstart) $(klen)`, 末尾
 * bootm 0x88000000); 开机 BootWeb 若发现本次开机 RAM 已是 o 链预读的
 * FIT, 可直接交回由 o 链末尾 bootm 引导。bootcmd 始终不动。 */
int bw_bootochain_get(void)
{
	struct zxbw_state st;

	if (zxbw_load_state(&st) != 0)
		return 0;
	return (st.reserved0 & ZXBW_OCHAIN_MASK) ? 1 : 0;
}

static int is_writable_block(uint32_t block)
{
	/* 写保护策略(简化): 只保护 U-Boot 代码段, 其余分区全部解锁。
	 * 唯一禁写区是 block < MTD1_ENV_START_BLK(20) 的 Bootrom + RSA 签名的
	 * U-Boot 代码段 (0x0..0x280000), 由下面两处单块例外做读改写:
	 *   - bootzpon hook: blk3/blk4 命令名槽与指针
	 *   - BootWeb 自升级: blk14..19 镜像窗口
	 * 从 blk20(mtd1 env) 到 flash 末尾均可写(具体范围由布局限定), 不再区分
	 * middle / UBI / kernel1 分区, 也不再依赖 nand_set_restore_unlock 的
	 * 全局开关. */
	if (block == g_s2hk_allow_blk)
		return 1;
	if (block == g_bwimg_allow_blk)
		return 1;
	if (block >= MTD1_ENV_START_BLK && block < NAND_TOTAL_BLOCKS)
		return 1;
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

	/* Enable SPIFC clocks and ensure CS0 is selected (bit 29 = 0) */
	mmio_w32(LSP0CRPM_BASE + 0x2cU, mmio_r32(LSP0CRPM_BASE + 0x2cU) | 0x13U);
	mmio_w32(LSP0CRPM_BASE + 0x3cU, mmio_r32(LSP0CRPM_BASE + 0x3cU) & ~0x20000000U);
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

/* 标准布局 (vid=155 HX5 / vid=141 移动): 11 分区 */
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

/* 电信布局 (vid=91 ZXHN G7615 V1 CT): 11 裸分区, 分区号序≠地址序。
 * 顺序按 mtd 编号排列(网页卡片按 mtd1..mtd11 显示), offset 为实际地址。
 * mtd12=rootfs1(0x1be0000)/mtd13=rootfs2(0x4700000) 是 kernel 内子分区,
 * 无独立 flash 区域, 不列入。bbt_reserved=blk2040 1MiB 不列入。 */
static const struct mtd_info_entry g_mtd_table_telecom[11] = {
	{ "u-boot",         0x0000000U, 0x0300000U },	/* mtd1 */
	{ "others",         0x0300000U, 0x0200000U },	/* mtd2 */
	{ "parameter_tags", 0x0500000U, 0x0400000U },	/* mtd3 */
	{ "wlan",           0x0900000U, 0x0400000U },	/* mtd4 */
	{ "usercfg",        0x0d00000U, 0x0800000U },	/* mtd5 */
	{ "framework",      0x7700000U, 0x1000000U },	/* mtd6 */
	{ "framework1",     0x8700000U, 0x1000000U },	/* mtd7 */
	{ "dbus",           0x1500000U, 0x0200000U },	/* mtd8 */
	{ "kernel1",        0x1700000U, 0x3000000U },	/* mtd9 */
	{ "kernel2",        0x4700000U, 0x3000000U },	/* mtd10 */
	{ "plugin_data",    0x9700000U, 0x6800000U },	/* mtd11 */
};

/* 联通布局 (vid=141, 产品串 ZXHN G7610 UNI): mtd 号序=地址序, 11 裸分区。
 * 前 6 项与标准一致, 后 5 项与电信相同尺寸但编号不同:
 * kernel1=mtd7 48MiB, kernel2=mtd8 48MiB, framework=mtd9/framework1=mtd10
 * 各16MiB, plugin_data=mtd11 104MiB。mtd12/13 是 kernel 内虚拟 rootfs。 */
static const struct mtd_info_entry g_mtd_table_unicom[11] = {
	{ "u-boot",         0x0000000U, 0x0300000U },	/* mtd1 */
	{ "others",         0x0300000U, 0x0200000U },	/* mtd2 */
	{ "parameter_tags", 0x0500000U, 0x0200000U },	/* mtd3 */
	{ "wlan",           0x0700000U, 0x0200000U },	/* mtd4 */
	{ "usercfg",        0x0900000U, 0x0800000U },	/* mtd5 */
	{ "middle",         0x1100000U, 0x0600000U },	/* mtd6 */
	{ "kernel1",        0x1700000U, 0x3000000U },	/* mtd7 */
	{ "kernel2",        0x4700000U, 0x3000000U },	/* mtd8 */
	{ "framework",      0x7700000U, 0x1000000U },	/* mtd9 */
	{ "framework1",     0x8700000U, 0x1000000U },	/* mtd10 */
	{ "plugin_data",    0x9700000U, 0x6800000U },	/* mtd11 */
};

int hw_is_hx5_fm1pro(void)
{
	static int s_is_hx5 = -1;
	static uint8_t pg[NAND_PAGE_SIZE];
	struct zxbw_state st;
	uint32_t blk, p;

	if (s_is_hx5 >= 0)
		return s_is_hx5;

	/* 0. vid 优先(最可靠, 不受 kernel1 是否被刷覆盖影响):
	 *    vid=155=HX5, vid=141=移动G7615, vid=91=电信G7615 -> 均非 HX5。 */
	{
		uint32_t vid = hw_partition_vid();
		if (vid == BW_VID_HX5) {
			s_is_hx5 = 1;
			return s_is_hx5;
		}
		if (vid == BW_VID_CMCC || vid == BW_VID_TELECOM) {
			s_is_hx5 = 0;
			return s_is_hx5;
		}
	}

	/* 1. Detect OEM kernel1 product string in ZTE firmware header +0x180
	 *    起始块按当前布局(标准 184 / 电信 440)。 */
	for (blk = hw_oem_kernel1_blk(); blk < hw_oem_kernel1_blk() + 8U; blk++) {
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
	if (hw_is_hx5_fm1pro())
		return "HX5-FM1Pro (256MB)";
	if (hw_is_unicom_layout())
		return "ZXHN G7615 联通版 (256MB)";
	if (hw_is_telecom_layout())
		return "ZXHN G7615 电信版 (256MB)";
	return "ZXHN G7615 (256MB)";
}

const struct mtd_info_entry *get_mtd_table(uint32_t *count)
{
	if (count)
		*count = 11U;
	if (hw_is_unicom_layout())
		return g_mtd_table_unicom;
	return hw_is_telecom_layout() ? g_mtd_table_telecom : g_mtd_table_g7615;
}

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
