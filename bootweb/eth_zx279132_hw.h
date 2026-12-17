/* SPDX-License-Identifier: GPL-2.0 */
#ifndef BOOTWEB_ETH_ZX279132_HW_H
#define BOOTWEB_ETH_ZX279132_HW_H

#define BW_NR_PORTS		4

/*
 * Bare-metal IDM/BMU DDR memory map (0x9f000000 .. 0x9f838000, 8.22 MiB).
 * Matches U-Boot's EL3 uncached IDM window (AttrIdx=0) and stays strictly
 * within 0x9f000000..0x9f838000 while keeping ring base addresses distinct
 * from U-Boot's 0x9f000000..0x9f028000 for clean warm-handoff ring latching.
 */
#define ZX32_NORM_BUF_PA	0x9f000000UL	/* 1024 * 0x900  = 0x240000 */
#define ZX32_TX_BUF_PA		0x9f240000UL	/* 512  * 0x900  = 0x120000 */
#define ZX32_JUMBO_BUF_PA	0x9f360000UL	/* 256  * 0x3f00 = 0x3f0000 */
#define ZX32_BPPE0_PA		0x9f750000UL	/* 4096 * 4      = 0x004000 */
#define ZX32_BPPE1_PA		0x9f754000UL	/* 4096 * 4      = 0x004000 */
#define ZX32_TX_DESC_PA		0x9f758000UL	/* 4 * 1024 * 32 = 0x020000 */
#define ZX32_RX_DESC_PA		0x9f778000UL	/* 24* 1024 * 32 = 0x0c0000 */
#define ZX32_RING_BYTES		0x000e8000UL	/* 0x9f750000 .. 0x9f838000 */
#define ZX32_BUF_END_PA		0x9f750000UL

#define ZX32_NORM_CNT		1024U
#define ZX32_JUMBO_CNT		256U
#define ZX32_NORM_STRIDE	0x900U
#define ZX32_JUMBO_STRIDE	0x3f00U
#define ZX32_BP_RING_SIZE	4096U
#define ZX32_RX_RING_DEPTH	1024U
#define ZX32_TX_RING_DEPTH	1024U
#define ZX32_TX_BUF_SLOTS	512U
#define ZX32_RX_OFFSET		0x40U
#define ZX32_TX_OFFSET		0x80U

#define ZX32_MDIO_WDATA		0x04U
#define ZX32_MDIO_RDATA		0x08U
#define ZX32_MDIO_C45REG	0x0cU
#define ZX32_MDIO_STAT		0x10U
#define ZX32_MDIO_CMD		0x14U

#define ZX32_SMAC_BASE(p)	(NPPT_BASE + 0x40000UL + ((uintptr_t)(p) * 0x40000UL))
#define ZX32_SMAC_RESET_REG	(NPPT_BASE + 0x2c0004UL)

/* HX5-FM1Pro lan1: XMAC1 + XPCS1 + Uni-SerDes lane 1 + RTL8221B. */
#define ZX32_XMAC1_BASE		(NPPT_BASE + 0x180000UL)
#define ZX32_XPCS1_BASE		0x1b000000UL
#define ZX32_UNI_SERDES_BASE	0x16100000UL
#define ZX32_LOCAL_RESET_REG	0x10e10070UL
#define ZX32_SERDES_LANE_STRIDE	0x200UL
#define ZX32_SERDES_LANE_CTRL	0x400UL

static inline uint32_t nppt_r(uint32_t off)
{
	return mmio_r32(NPPT_BASE + off);
}

static inline void nppt_w(uint32_t off, uint32_t val)
{
	mmio_w32(NPPT_BASE + off, val);
}

static inline uint32_t idm_r(uint32_t off)
{
	return mmio_r32(IDM_BASE + off);
}

static inline void idm_w(uint32_t off, uint32_t val)
{
	mmio_w32(IDM_BASE + off, val);
}

static const uint8_t g_phy_addr[BW_NR_PORTS] = { 10, 11, 12, 13 };
/* IDM descriptor hardware port numbers.  Old port 0 (SMAC0/GEPHY addr 10)
 * is replaced by XMAC1 lan1 (hw port 6); lan2..lan4 keep hw ports 2..4. */
static const uint8_t g_hw_port[BW_NR_PORTS] = { 6, 2, 3, 4 };
static int g_phy_state[BW_NR_PORTS];
static uint32_t g_rx_idx[24];
static uint32_t g_tx_idx;
static uint32_t g_tx_inflight;
static uint16_t g_tx_done_last;
static uint32_t g_bp0_prod;
static uint32_t g_bp1_prod;
static uint8_t g_rx_bounce[2048];

static inline void zx32_dma_mb(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
}

static int mdio_read_reg(int addr, int reg)
{
	uint32_t i;
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 mmio_r32(MDIO_BASE + ZX32_MDIO_CMD) & ~0x4000U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_STAT, 0U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_C45REG, 0U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 0x5800U | (((uint32_t)addr & 0x1fU) << 5) | ((uint32_t)reg & 0x1fU));
	for (i = 0; i < 4000U; i++) {
		if (mmio_r32(MDIO_BASE + ZX32_MDIO_STAT) & 1U)
			break;
		udelay(5);
	}
	{
		uint32_t val = mmio_r32(MDIO_BASE + ZX32_MDIO_RDATA) & 0xffffU;
		mmio_w32(MDIO_BASE + ZX32_MDIO_STAT, 0U);
		mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
			 mmio_r32(MDIO_BASE + ZX32_MDIO_CMD) & ~0x4000U);
		return (i < 4000U) ? (int)val : -1;
	}
}

static int mdio_write_reg(int addr, int reg, uint16_t val)
{
	uint32_t i;
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 mmio_r32(MDIO_BASE + ZX32_MDIO_CMD) & ~0x4000U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_STAT, 0U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_C45REG, 0U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_WDATA, val);
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 0x5400U | (((uint32_t)addr & 0x1fU) << 5) | ((uint32_t)reg & 0x1fU));
	for (i = 0; i < 4000U; i++) {
		if (mmio_r32(MDIO_BASE + ZX32_MDIO_STAT) & 1U)
			break;
		udelay(5);
	}
	mmio_w32(MDIO_BASE + ZX32_MDIO_STAT, 0U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 mmio_r32(MDIO_BASE + ZX32_MDIO_CMD) & ~0x4000U);
	return (i < 4000U) ? 0 : -1;
}

/*
 * C45 MMD access for the external RTL8221B 2.5G PHY (MDIO0 addr 1).
 * Command encoding measured on the ZX279132 stock/Syzygy U-Boot:
 *   addr phase : 0x2000 | (phy<<5) | mmd   (C45REG holds the register number)
 *   data read  : 0x2c00 | (phy<<5) | mmd
 *   data write : 0x2400 | (phy<<5) | mmd
 * bit 0x4000 is the "go" strobe (cleared again after completion), matching
 * the C22 helpers above (0x1800 read / 0x1400 write already carry 0x4000).
 */
static int mdio_mmd_op(int phy, int mmd, int reg, int is_write, uint16_t val)
{
	uint32_t i;
	uint32_t cmdbase = ((uint32_t)(phy & 0x1fU) << 5) | (uint32_t)(mmd & 0xffU);

	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 mmio_r32(MDIO_BASE + ZX32_MDIO_CMD) & ~0x4000U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_STAT, 0U);
	/* address phase: select MMD register */
	mmio_w32(MDIO_BASE + ZX32_MDIO_C45REG, (uint32_t)(reg & 0xffffU));
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD, 0x4000U | 0x2000U | cmdbase);
	for (i = 0; i < 4000U; i++) {
		if (mmio_r32(MDIO_BASE + ZX32_MDIO_STAT) & 1U)
			break;
		udelay(5);
	}
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 0x2000U | cmdbase);
	if (i >= 4000U)
		return -1;

	mmio_w32(MDIO_BASE + ZX32_MDIO_STAT, 0U);
	if (is_write) {
		mmio_w32(MDIO_BASE + ZX32_MDIO_WDATA, (uint32_t)val);
		mmio_w32(MDIO_BASE + ZX32_MDIO_CMD, 0x4000U | 0x2400U | cmdbase);
		for (i = 0; i < 4000U; i++) {
			if (mmio_r32(MDIO_BASE + ZX32_MDIO_STAT) & 1U)
				break;
			udelay(5);
		}
		mmio_w32(MDIO_BASE + ZX32_MDIO_CMD, 0x2400U | cmdbase);
		return (i < 4000U) ? 0 : -1;
	}
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD, 0x4000U | 0x2c00U | cmdbase);
	for (i = 0; i < 4000U; i++) {
		if (mmio_r32(MDIO_BASE + ZX32_MDIO_STAT) & 1U)
			break;
		udelay(5);
	}
	{
		int rv = (int)(mmio_r32(MDIO_BASE + ZX32_MDIO_RDATA) & 0xffffU);
		mmio_w32(MDIO_BASE + ZX32_MDIO_CMD, 0x2c00U | cmdbase);
		return (i < 4000U) ? rv : -1;
	}
}

static inline int mdio_mmd_read(int phy, int mmd, int reg)
{
	return mdio_mmd_op(phy, mmd, reg, 0, 0U);
}

static inline int mdio_mmd_write(int phy, int mmd, int reg, uint16_t val)
{
	return mdio_mmd_op(phy, mmd, reg, 1, val);
}

/* ------------------------------------------------------------------------- *
 * HX5-FM1Pro lan1: RTL8221B (C45, MDIO addr 1) + XMAC1 + XPCS1 + Uni-SerDes
 * lane 1.  Sequences mirror the stock/Syzygy U-Boot network path for this
 * board; link status lives in C45 PMA/PMD register 1.1 bit 2 (read twice to
 * clear the latched-low link bit), not in the AN MMD.
 * ------------------------------------------------------------------------- */
#define RTL8221B_PHY_ADDR	1
#define RTL_MMD_PMAPMD		1
#define RTL_MMD_AN		7
#define RTL_MMD_VEND1		30
#define RTL_MMD_VEND2		31

static void rtl8221b_init(void)
{
	const int p = RTL8221B_PHY_ADDR;
	int v, i, id2, id3;

	id2 = mdio_mmd_read(p, RTL_MMD_PMAPMD, 2);
	id3 = mdio_mmd_read(p, RTL_MMD_PMAPMD, 3);
	bprintf("[BootWeb] RTL8221B: C45 ID 0x%04x/0x%04x\n",
		id2 >= 0 ? (unsigned)id2 : 0xffffU,
		id3 >= 0 ? (unsigned)id3 : 0xffffU);

	/* Prime/latch link status (two reads). */
	(void)mdio_mmd_read(p, RTL_MMD_PMAPMD, 1);
	(void)mdio_mmd_read(p, RTL_MMD_PMAPMD, 1);

	/* Clear 30.75f3 bit0 and 30.697a[5:0] before reset. */
	v = mdio_mmd_read(p, RTL_MMD_VEND1, 0x75f3);
	if (v >= 0 && v != 0xdead)
		mdio_mmd_write(p, RTL_MMD_VEND1, 0x75f3, (uint16_t)(v & ~1U));
	v = mdio_mmd_read(p, RTL_MMD_VEND1, 0x697a);
	if (v >= 0 && v != 0xdead)
		mdio_mmd_write(p, RTL_MMD_VEND1, 0x697a, (uint16_t)(v & ~0x3fU));

	/* Soft reset PMA/PMD (1.0 bit15), wait for self-clear. */
	v = mdio_mmd_read(p, RTL_MMD_PMAPMD, 0);
	if (v >= 0) {
		mdio_mmd_write(p, RTL_MMD_PMAPMD, 0, (uint16_t)(v | 0x8000U));
		for (i = 0; i < 100; i++) {
			udelay(5000);
			v = mdio_mmd_read(p, RTL_MMD_PMAPMD, 0);
			if (v >= 0 && !(v & 0x8000U))
				break;
		}
	}
	bprintf("[BootWeb] RTL8221B: reset done 1.0=0x%04x\n",
		v >= 0 ? (unsigned)v : 0xffffU);

	/* Clear 75f3/697a again after reset, then PHY_HOLD pulse. */
	v = mdio_mmd_read(p, RTL_MMD_VEND1, 0x75f3);
	if (v >= 0 && v != 0xdead)
		mdio_mmd_write(p, RTL_MMD_VEND1, 0x75f3, (uint16_t)(v & ~1U));
	v = mdio_mmd_read(p, RTL_MMD_VEND1, 0x697a);
	if (v >= 0 && v != 0xdead)
		mdio_mmd_write(p, RTL_MMD_VEND1, 0x697a, (uint16_t)(v & ~0x3fU));

	v = mdio_mmd_read(p, RTL_MMD_VEND2, 0xa400);
	if (v >= 0)
		mdio_mmd_write(p, RTL_MMD_VEND2, 0xa400, (uint16_t)(v | 0x4000U));
	for (i = 0; i < 200; i++) {
		v = mdio_mmd_read(p, RTL_MMD_VEND2, 0xa434);
		if (v >= 0 && (v & 0x0004U))
			break;
		udelay(10000);
	}
	bprintf("[BootWeb] RTL8221B: PHY_HOLD poll i=%d a434=0x%04x\n",
		i, v >= 0 ? (unsigned)v : 0xffffU);
	v = mdio_mmd_read(p, RTL_MMD_VEND2, 0xa400);
	if (v >= 0)
		mdio_mmd_write(p, RTL_MMD_VEND2, 0xa400,
			       (uint16_t)(v & ~0x4000U));

	/* AN restart (7.0 bit9), latch host SerDes mode 30.75b5[3:0]=8. */
	v = mdio_mmd_read(p, RTL_MMD_AN, 0);
	if (v >= 0)
		mdio_mmd_write(p, RTL_MMD_AN, 0, (uint16_t)(v | 0x0200U));
	v = mdio_mmd_read(p, RTL_MMD_VEND1, 0x75b5);
	if (v >= 0)
		mdio_mmd_write(p, RTL_MMD_VEND1, 0x75b5,
			       (uint16_t)((v & ~0x000fU) | 0x0008U));

	/* Gen2 SerDes tuning, re-applied after the PHY_HOLD latch handshake
	 * (ZTE/OpenWrt rtl822xb_zte_arm_serdes). */
	mdio_mmd_write(p, RTL_MMD_VEND1, 0x6a04, 0x0503U);
	mdio_mmd_write(p, RTL_MMD_VEND1, 0x6f10, 0xd455U);
	mdio_mmd_write(p, RTL_MMD_VEND1, 0x6f11, 0x8020U);

	/* Disable in-band AN on the host SerDes (SDS reg 0x02=0x71d0) so the
	 * PHY matches XPCS1's out-of-band 2500BASE-X/SGMII polarity. */
	mdio_mmd_write(p, RTL_MMD_VEND1, 0x7588, 0x0002U);
	mdio_mmd_write(p, RTL_MMD_VEND1, 0x7589, 0x71d0U);
	mdio_mmd_write(p, RTL_MMD_VEND1, 0x7587, 0x0003U);
	for (i = 0; i < 200; i++) {
		v = mdio_mmd_read(p, RTL_MMD_VEND1, 0x7587);
		if (v >= 0 && !(v & 0x0001U))
			break;
		udelay(500);
	}
	bprintf("[BootWeb] RTL8221B: SerDes option mode set (7587=0x%04x)\n",
		v >= 0 ? (unsigned)v : 0xffffU);

	/* Power up (clear 1.0 bit11) and apply vendor 31.d032..d044 block. */
	v = mdio_mmd_read(p, RTL_MMD_PMAPMD, 0);
	if (v >= 0)
		mdio_mmd_write(p, RTL_MMD_PMAPMD, 0, (uint16_t)(v & ~0x0800U));
	mdio_mmd_write(p, RTL_MMD_VEND2, 0xd032, 0x00a7U);
	mdio_mmd_write(p, RTL_MMD_VEND2, 0xd034, 0x0004U);
	mdio_mmd_write(p, RTL_MMD_VEND2, 0xd036, 0x0020U);
	mdio_mmd_write(p, RTL_MMD_VEND2, 0xd040, 0x001fU);
	mdio_mmd_write(p, RTL_MMD_VEND2, 0xd044, 0x00feU);

	/* U-Boot latches 0x10d10080 bit5 through 0x10d10098 bit5 if unset. */
	{
		volatile uint16_t *g80 =
			(volatile uint16_t *)(uintptr_t)0x10d10080UL;
		volatile uint16_t *g98 =
			(volatile uint16_t *)(uintptr_t)0x10d10098UL;
		uint16_t gv = *g80;

		if (!(gv & 0x0020U)) {
			*g98 = 0x0020U;
			*g80 = (uint16_t)(gv | 0x0020U);
			bprintf("[BootWeb] RTL8221B: latched strap 10d10080 bit5\n");
		}
	}

	{
		int r10 = mdio_mmd_read(p, RTL_MMD_PMAPMD, 0);
		int r11 = mdio_mmd_read(p, RTL_MMD_PMAPMD, 1);
		int r7b = mdio_mmd_read(p, RTL_MMD_VEND1, 0x75b5);
		int ra4 = mdio_mmd_read(p, RTL_MMD_VEND2, 0xa434);

		bprintf("[BootWeb] RTL8221B: status 1.0=0x%04x 1.1=0x%04x "
			"75b5=0x%04x a434=0x%04x\n",
			r10 >= 0 ? (unsigned)r10 : 0xffffU,
			r11 >= 0 ? (unsigned)r11 : 0xffffU,
			r7b >= 0 ? (unsigned)r7b : 0x7ffU,
			ra4 >= 0 ? (unsigned)ra4 : 0xffffU);
	}
}

static void zx32_serdes_wait_clear(uintptr_t addr, uint32_t mask)
{
	int i;

	for (i = 0; i < 200; i++) {
		if (!(mmio_r32(addr) & mask))
			return;
		udelay(1000);
	}
}

/* U-Boot helper: release XPCS1/SerDes resets and wait for ready. */
static void zx32_xpcs_reset_release(void)
{
	mmio_w32(0x1b0e0000UL, mmio_r32(0x1b0e0000UL) | 0x8000U);
	zx32_serdes_wait_clear(0x1b0e0000UL, 0x8000U);
	zx32_serdes_wait_clear(0x1b0c0000UL, 0x8000U);
	zx32_serdes_wait_clear(0x1b7c0000UL, 0x8000U);
	mmio_w32(0x1b7e0004UL, mmio_r32(0x1b7e0004UL) & ~0x0108U);
}

/* DW XPCS1 direct MMIO: addr = 0x1b000000 + (((dev << 16) | reg) << 2).
 * MMD numbers match Linux mdio.h: PMAPMD=1, PCS=3, VEND2=31. */
#define ZX_PCS_DEV_PMAPMD	1
#define ZX_PCS_DEV_PCS		3
#define ZX_PCS_DEV_VEND2	31

static inline uintptr_t zx32_xpcs1_reg(int dev, int reg)
{
	return ZX32_XPCS1_BASE +
	       ((((uint32_t)(dev & 0x1f) << 16) | ((uint32_t)reg & 0xffffU)) << 2);
}

static inline uint16_t zx32_xpcs1_read(int dev, int reg)
{
	return (uint16_t)(mmio_r32(zx32_xpcs1_reg(dev, reg)) & 0xffffU);
}

static inline void zx32_xpcs1_write(int dev, int reg, uint16_t val)
{
	mmio_w32(zx32_xpcs1_reg(dev, reg), (uint32_t)val);
}

static void zx32_xpcs1_modify(int dev, int reg, uint16_t mask, uint16_t set)
{
	uint16_t v = zx32_xpcs1_read(dev, reg);

	zx32_xpcs1_write(dev, reg, (uint16_t)((v & ~mask) | (set & mask)));
}

/* Vendor XPCS1 SGMII init (ZWRT zx279133_xpcs_sgmii_quirk, 330/728/734):
 *  - SGMII AN disabled on both sides (rtl8221b_init() programs SDS 0x02=0x71d0
 *    via 7588/7589/7587),
 *  - PCS mode 2 + SGMII_LINK_STS, MAC_AUTO_SW/2G5_EN cleared,
 *  - ZX279132 forces XPCS bypass off (PCS 0x8005 bit4=0),
 *  - static SR-MII speed is re-applied by xpcs1_sgmii_apply() before
 *    XMAC1 program and again after XMAC1/SOPC publish (C45 AN bits are
 *    otherwise lost). */
static void zx32_xpcs1_sgmii_quirk(void)
{
	int i;

	for (i = 0; i < 400; i++) {
		if (!(zx32_xpcs1_read(ZX_PCS_DEV_PCS, 0) & 0x8000U) &&
		    !(zx32_xpcs1_read(ZX_PCS_DEV_VEND2, 0) & 0x8000U))
			break;
		udelay(859);
	}

	/* xpcs_exit_sgmii_mode(): clear any previous SGMII/2.5G state */
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0, 0x1000U, 0);	/* !ANENABLE */
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0x8001U, 0x0011U, 0);
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0x8000U, 0x0204U, 0);
	zx32_xpcs1_modify(ZX_PCS_DEV_PCS, 0x8000U, 0x0004U, 0);

	/* xpcs_1g_mode_conf(): PCS type 1, clear XAUI/speed-select */
	zx32_xpcs1_write(ZX_PCS_DEV_PCS, 7, 1U);
	zx32_xpcs1_modify(ZX_PCS_DEV_PCS, 0x8004U, 0x0001U, 0);
	zx32_xpcs1_modify(ZX_PCS_DEV_PMAPMD, 0, 0x2000U, 0);
	zx32_xpcs1_modify(ZX_PCS_DEV_PCS, 0, 0x2000U, 0);

	/* SGMII SerDes stays 1.25G; SR-MII defaults 1G/full */
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0, 0x2060U, 0x0040U);
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0, 0x0100U, 0x0100U);

	/* pulse PCS low power and wait until PSEQ leaves idle */
	zx32_xpcs1_modify(ZX_PCS_DEV_PCS, 0, 0x0800U, 0x0800U);
	for (i = 0; i < 400; i++) {
		if ((zx32_xpcs1_read(ZX_PCS_DEV_PCS, 0x8010U) & 0x001cU) != 0x0010U)
			break;
		udelay(859);
	}
	zx32_xpcs1_modify(ZX_PCS_DEV_PCS, 0, 0x0800U, 0);

	/* PCS mode 2 (SGMII) + SGMII_LINK_STS, no AN_INTR/MAC_AUTO_SW */
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0x8001U, 0x0006U, 0x0004U);
	zx32_xpcs1_modify(ZX_PCS_DEV_PCS, 0x8005U, 0x0010U, 0);	/* bypass off */
	zx32_xpcs1_write(ZX_PCS_DEV_VEND2, 0x8001U, 0x0014U);
	zx32_xpcs1_write(ZX_PCS_DEV_VEND2, 0x8000U, 0x2000U);
	zx32_xpcs1_write(ZX_PCS_DEV_VEND2, 0, 0x0140U);
}

/* xpcs_apply_sgmii_vend2(sgmii_an=false): C45 AN/speed bits are lost after
 * XMAC1/SOPC publish on ZX279132, so re-write AN_CTRL/DIG_CTRL1/BMCR. */
static void zx32_xpcs1_sgmii_apply(int speed, int duplex)
{
	uint16_t bmcr = 0;

	if (speed == 1000)
		bmcr |= 0x0040U;	/* BMCR_SPEED1000 */
	else if (speed == 100)
		bmcr |= 0x2000U;	/* BMCR_SPEED100 */
	if (duplex)
		bmcr |= 0x0100U;	/* BMCR_FULLDPLX */

	zx32_xpcs1_write(ZX_PCS_DEV_VEND2, 0x8001U, 0x0014U);
	zx32_xpcs1_write(ZX_PCS_DEV_VEND2, 0x8000U, 0x2000U);
	zx32_xpcs1_write(ZX_PCS_DEV_VEND2, 0, bmcr);
}

/* Vendor XPCS1 2500BASE-X init for ZX279132 (ZWRT 330/734
 * zx279133_xpcs_2500basex_quirk + 723 ZX279132 PCS_MODE=0):
 *  - clear any previous SGMII/2.5G state on VEND2 and PCS,
 *  - PCS type 0x0e, PMAPMD low-power pulse until PSEQ idle,
 *  - VEND2 BMCR = 1G/full, DIG_CTRL1 bit13=1, AN_CTRL PCS_MODE=0. */
static void zx32_xpcs1_2500basex_quirk(void)
{
	int i;

	for (i = 0; i < 400; i++) {
		if (!(zx32_xpcs1_read(ZX_PCS_DEV_PCS, 0) & 0x8000U) &&
		    !(zx32_xpcs1_read(ZX_PCS_DEV_VEND2, 0) & 0x8000U))
			break;
		udelay(859);
	}

	/* xpcs_prepare_for_switch_mode()/exit_sgmii_mode() */
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0, 0x1000U, 0);
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0x8001U, 0x0011U, 0);
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0x8000U, 0x0204U, 0);
	zx32_xpcs1_modify(ZX_PCS_DEV_PCS, 0x8000U, 0x0004U, 0);

	/* xpcs_2p5gbase_x_conf(): PCS type 0x0e + PMAPMD low-power pulse */
	zx32_xpcs1_write(ZX_PCS_DEV_PCS, 7, 0x0eU);
	zx32_xpcs1_modify(ZX_PCS_DEV_PMAPMD, 0, 0x2000U, 0);
	zx32_xpcs1_modify(ZX_PCS_DEV_PMAPMD, 0, 0x0800U, 0x0800U);
	udelay(900);
	zx32_xpcs1_modify(ZX_PCS_DEV_PMAPMD, 0, 0x0800U, 0);
	for (i = 0; i < 30; i++) {
		if ((zx32_xpcs1_read(ZX_PCS_DEV_PCS, 0x8010U) & 0x001cU) == 0x0010U)
			break;
		udelay(859);
	}

	/* 1G/full + DIG_CTRL1 bit13; ZX279132 keeps PCS_MODE=0 */
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0, 0x3140U, 0x0140U);
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0x8000U, 0x2204U, 0x2000U);
	zx32_xpcs1_modify(ZX_PCS_DEV_VEND2, 0x8001U, 0x0017U, 0);
}

static void zx32_xmac1_enable(int enabled)
{
	uint32_t v;

	v = mmio_r32(ZX32_XMAC1_BASE + 0x10U);
	mmio_w32(ZX32_XMAC1_BASE + 0x10U, enabled ? (v | 1U) : (v & ~1U));
	v = mmio_r32(ZX32_XMAC1_BASE + 0x00U);
	mmio_w32(ZX32_XMAC1_BASE + 0x00U, enabled ? (v | 1U) : (v & ~1U));
}

static void zx32_xmac1_init(int speed, int duplex, int mode2p5)
{
	static const uint32_t profile_2500[27] = {
		0x04b25002U, 0x05368003U, 0x213a0b66U, 0x047ba080U,
		0x0000000fU, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x0c010000U, 0x00a07020U, 0x00000220U,
		0x00600000U, 0x00842108U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x08000000U, 0x00000030U, 0x00000000U,
		0x00800e00U, 0x40000142U, 0x08b80050U, 0x00000000U,
		0x00a0c800U, 0x00000000U, 0x0000e066U,
	};
	/* SGMII/1000BASE-X profile (U-Boot table for non-2500 mode). */
	static const uint32_t profile_sgmii[27] = {
		0x04b11002U, 0x05168003U, 0x212a0b66U, 0x047ba080U,
		0x0000000fU, 0x00000000U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x0c010000U, 0x00a07020U, 0x00000220U,
		0x00600000U, 0x00842108U, 0x00000000U, 0x00000000U,
		0x00000000U, 0x08000000U, 0x00000030U, 0x00000000U,
		0x00800e00U, 0x40000142U, 0x08b80050U, 0x00000000U,
		0x0080c800U, 0x00000000U, 0x0000e066U,
	};
	const uint32_t *prof;
	uint32_t v, gate;
	int i, speed_code, half = duplex ? 0 : 1;

	if (speed == 2500)
		speed_code = 6;
	else if (speed == 1000)
		speed_code = 3;
	else if (speed == 100)
		speed_code = 4;
	else
		speed_code = 7;

	bprintf("[BootWeb] XMAC1: init speed=%d duplex=%s mode=%s\n",
		speed, duplex ? "full" : "half",
		mode2p5 ? "2500BASE-X" : "SGMII");

	zx32_xmac1_enable(0);
	nppt_w(0x342c4U, 0U);

	/* Reset only XMAC1 (NPPT+0x2c0004 bit11). */
	v = mmio_r32(0x192c0004UL);
	mmio_w32(0x192c0004UL, v & ~0x0800U);
	udelay(1800);
	mmio_w32(0x192c0004UL, mmio_r32(0x192c0004UL) | 0x0800U);

	if (mode2p5) {
		/* ZX279132 2500BASE-X: C45 XPCS quirk (PCS type 0x0e, PCS
		 * mode 0, VEND2 BMCR 1G/full + DIG_CTRL1 bit13). */
		zx32_xpcs_reset_release();
		zx32_xpcs1_2500basex_quirk();
	} else {
		zx32_xpcs_reset_release();
		zx32_xpcs1_sgmii_quirk();
		/* 734 order: program C45 speed/AN before XMAC1 program so
		 * PCS/SerDes polarity matches the RTL8221B during attach. */
		zx32_xpcs1_sgmii_apply(speed, duplex);
	}

	/* XMAC1 control block. */
	mmio_w32(ZX32_XMAC1_BASE + 0x00U,
		 ((uint32_t)speed_code << 29) | 0x00010000U);
	mmio_w32(ZX32_XMAC1_BASE + 0x10U, 0x3e800086U);
	mmio_w32(ZX32_XMAC1_BASE + 0x20U, 0x80000001U);
	mmio_w32(ZX32_XMAC1_BASE + 0x0280U, 2U);
	v = mmio_r32(ZX32_XMAC1_BASE + 0x0500U);
	v &= ~0x01000000U;
	if (half)
		v |= 0x01000000U;
	mmio_w32(ZX32_XMAC1_BASE + 0x0500U, v);
	v = mmio_r32(ZX32_XMAC1_BASE + 0x3400U);
	mmio_w32(ZX32_XMAC1_BASE + 0x3400U, v | 0x0200U);
	v = nppt_r(0x343f0U);
	v &= ~0x0020U;
	if (half)
		v |= 0x0020U;
	nppt_w(0x343f0U, v);
	udelay(2000);

	/* SerDes ref/line clocks and lane 1 profile. */
	v = mmio_r32(0x10e10044UL);
	mmio_w32(0x10e10044UL, v | 0x0310U);

	v = mmio_r32(0x16100400UL);
	mmio_w32(0x16100400UL, v & ~0x00c0U);
	udelay(1200);

	prof = mode2p5 ? profile_2500 : profile_sgmii;
	for (i = 0; i < 27; i++) {
		if (i == 10)
			continue;	/* keep factory analog calib (+0x228) */
		mmio_w32(0x16100200UL + (uint32_t)i * 4U, prof[i]);
	}

	mmio_w32(0x16100400UL, (v & ~0x00c0U) | 0x0080U);
	udelay(1200);
	mmio_w32(0x16100200UL, prof[0] | 0x1000U);
	mmio_w32(0x16100400UL, v | 0x00c0U);

	for (i = 0; i < 500; i++) {
		if (mmio_r32(0x16100294UL) & 0x00800000U)
			break;
		udelay(2000);
	}
	bprintf("[BootWeb] SerDes lane1: lock=%s (16100294=0x%08x)\n",
		(mmio_r32(0x16100294UL) & 0x00800000U) ? "yes" : "NO",
		mmio_r32(0x16100294UL));

	for (i = 0; i < 100; i++) {
		if ((mmio_r32(0x1610026cUL) & 5U) == 5U)
			break;
		udelay(2000);
	}
	bprintf("[BootWeb] SerDes lane1: 1610026c=0x%08x\n",
		mmio_r32(0x1610026cUL));

	for (i = 0; i < 150; i++) {
		if (mmio_r32(0x19000084UL) & 2U)
			break;
		udelay(10000);
	}
	bprintf("[BootWeb] XPCS1: 19000084=0x%08x\n",
		mmio_r32(0x19000084UL));

	gate = mmio_r32(0x190300b8UL);
	if (gate & 0x10U)
		mmio_w32(0x190300b8UL, gate & ~0x10U);
	for (i = 0; i < 10000; i++) {
		if (mmio_r32(0x190342a8UL) & 1U)
			break;
		udelay(1);
	}
	udelay(4300);
	mmio_w32(0x190342c4UL, 1U);
	if (gate & 0x10U)
		mmio_w32(0x190300b8UL, gate);

	zx32_xmac1_enable(1);
	if (!mode2p5)
		zx32_xpcs1_sgmii_apply(speed, duplex);
	udelay(20000);
	bprintf("[BootWeb] XMAC1: attached hwport6 19180000=0x%08x "
		"glb=0x%08x vend2 bmcr=0x%04x dig=0x%04x an=0x%04x "
		"pcs 0=0x%04x 7=0x%04x 8005=0x%04x\n",
		mmio_r32(ZX32_XMAC1_BASE + 0x00U),
		mmio_r32(0x19000084UL),
		zx32_xpcs1_read(ZX_PCS_DEV_VEND2, 0),
		zx32_xpcs1_read(ZX_PCS_DEV_VEND2, 0x8000U),
		zx32_xpcs1_read(ZX_PCS_DEV_VEND2, 0x8001U),
		zx32_xpcs1_read(ZX_PCS_DEV_PCS, 0),
		zx32_xpcs1_read(ZX_PCS_DEV_PCS, 7),
		zx32_xpcs1_read(ZX_PCS_DEV_PCS, 0x8005U));
}

static void smac_reset(uint32_t mask)
{
	uint32_t v = mmio_r32(ZX32_SMAC_RESET_REG);
	mmio_w32(ZX32_SMAC_RESET_REG, v & ~mask);
	udelay(1800);
	mmio_w32(ZX32_SMAC_RESET_REG, v | mask);
	udelay(100);
}

static void smac_sopc_ack(int p)
{
	uint32_t i;
	uint32_t st_off = 0x34294U + (uint32_t)p * 4U;
	uint32_t wr_off = 0x342b0U + (uint32_t)p * 4U;

	for (i = 0; i < 200U; i++) {
		if (nppt_r(st_off) & 1U) {
			udelay(1000);
			nppt_w(wr_off, 1U);
			return;
		}
		udelay(100);
	}
}

static void smac_set_half_mode(int p, int full_duplex)
{
	uint32_t v = nppt_r(0x343f0U);
	if (full_duplex)
		v &= ~(1U << p);
	else
		v |= (1U << p);
	nppt_w(0x343f0U, v);
}

static void smac_init_port(int p, uint32_t cfg)
{
	uintptr_t base = ZX32_SMAC_BASE(p);

	nppt_w(0x0014U + (uint32_t)p * 4U, nppt_r(0x0014U + (uint32_t)p * 4U) & 0xfc7fffffU);
	nppt_w(0x342b0U + (uint32_t)p * 4U, 0U);
	mmio_w32(base + 0x00U, 0x00ba2200U);
	smac_reset(1U << p);
	mmio_w32(base + 0x00U, cfg & ~0x3U);
	mmio_w32(base + 0x04U, 0x3fffU);
	mmio_w32(base + 0x08U, 0x80000001U);
	mmio_w32(base + 0x18U, 0xffff0006U);
	mmio_w32(base + 0xe0U, 0x00011200U);
	mmio_w32(base + 0xb00U, mmio_r32(base + 0xb00U) | 0x200U);
	mmio_w32(base + 0xd00U, mmio_r32(base + 0xd00U) | 0x2U);
	mmio_w32(base + 0xd30U, mmio_r32(base + 0xd30U) | 0x20U);
	smac_set_half_mode(p, (cfg & (1U << 13)) ? 1 : 0);
	smac_sopc_ack(p);
}

static void smac_config_speed(int p, int speed, int duplex)
{
	uintptr_t base = ZX32_SMAC_BASE(p);
	uint32_t cfg = mmio_r32(base);
	uint32_t old_full = cfg & (1U << 13);

	if (speed == 2) {
		cfg &= ~(1U << 15);
		if (duplex)
			cfg |= (1U << 13);
		else
			cfg &= ~0xa000U;
	} else {
		cfg |= (1U << 15);
		if (speed == 1)
			cfg |= (1U << 14);
		else
			cfg &= ~(1U << 14);
		if (duplex)
			cfg |= (1U << 13);
		else
			cfg &= ~(1U << 13);
	}

	mmio_w32(base, cfg);
	smac_set_half_mode(p, duplex);

	if ((cfg & (1U << 13)) != old_full) {
		nppt_w(0x342b0U + (uint32_t)p * 4U, 0U);
		smac_reset(1U << p);
		mmio_w32(base + 0x00U, cfg);
		smac_set_half_mode(p, duplex);
		mmio_w32(base + 0x04U, 0x3fffU);
		mmio_w32(base + 0x08U, 0x80000001U);
		mmio_w32(base + 0x18U, 0xffff0006U);
		mmio_w32(base + 0xe0U, 0x00011200U);
		mmio_w32(base + 0xb00U, mmio_r32(base + 0xb00U) | 0x200U);
	}
	mmio_w32(base + 0xd00U, mmio_r32(base + 0xd00U) | 0x2U);
	mmio_w32(base + 0xd30U, mmio_r32(base + 0xd30U) | 0x20U);
	smac_sopc_ack(p);
	mmio_w32(base, mmio_r32(base) | 0x3U);
}

static void red_ind_write(uint32_t cmd, uint32_t d0)
{
	uint32_t i;
	for (i = 0; i < 5000U; i++) {
		if (nppt_r(0x20018U) & 1U)
			break;
		udelay(1);
	}
	nppt_w(0x20014U, cmd);
	nppt_w(0x20028U, 0U);
	nppt_w(0x20024U, 0U);
	nppt_w(0x20020U, 0U);
	nppt_w(0x2001cU, d0);
}

static void ppu_write_4row(uint32_t start_idx, const uint64_t *insns, uint32_t count)
{
	uint32_t i, k;

	for (i = 0; i < 2000U; i++) {
		if (mmio_r32(PPU_INS_BASE + 0xd04U) & 1U)
			break;
		udelay(1);
	}
	for (k = 0; k < 4U; k++) {
		uint32_t hi, lo;
		if (k < count) {
			uint64_t v = insns[k];
			hi = (uint32_t)(v >> 32);
			lo = (uint32_t)(v & 0xffffffffULL);
		} else {
			hi = 0xffffffffU;
			lo = 0x07ffffffU;
		}
		mmio_w32(PPU_INS_BASE + 0xd0cU + k * 8U, hi);
		mmio_w32(PPU_INS_BASE + 0xd10U + k * 8U, lo);
	}
	mmio_w32(PPU_INS_BASE + 0xd00U, start_idx >> 2);
	for (i = 0; i < 2000U; i++) {
		if (mmio_r32(PPU_INS_BASE + 0xd00U) & 1U)
			break;
		udelay(1);
	}
}

static void spa_set_port_attr(uint32_t entry)
{
	uint32_t port = entry >> 21;
	uint32_t b0 = (entry >> 20) & 1U;
	uint32_t b1 = (entry & 0xffffU) << 1;
	uint32_t b2 = ((entry >> 16) & 0xfU) << 15;
	uint32_t i, cur;

	nppt_w(0x8054U, (port << 20) | 0x08000000U);
	for (i = 0; i < 2000U; i++) {
		if (nppt_r(0x8058U) & 1U)
			break;
		udelay(1);
	}
	cur = nppt_r(0x805cU) & 0xff000000U;
	for (i = 0; i < 2000U; i++) {
		if (nppt_r(0x8058U) & 1U)
			break;
		udelay(1);
	}
	nppt_w(0x8054U, port << 20);
	nppt_w(0x805cU, cur | b0 | b1 | b2);
}

static void spa_set_pkt_filter(uint32_t port)
{
	uint32_t i, v;

	nppt_w(0x8054U, (port << 20) | 0x0800000aU);
	for (i = 0; i < 2000U; i++) {
		if (nppt_r(0x8058U) & 1U)
			break;
		udelay(1);
	}
	v = (nppt_r(0x805cU) & 0xf0000000U) | 0x0fffc00cU;
	for (i = 0; i < 2000U; i++) {
		if (nppt_r(0x8058U) & 1U)
			break;
		udelay(1);
	}
	nppt_w(0x8054U, (port << 20) | 0x0aU);
	nppt_w(0x805cU, v);
}

static void tx_reclaim(void)
{
	uint16_t done = (uint16_t)(idm_r(0x084U) & 0xffffU);
	uint16_t delta = (uint16_t)(done - g_tx_done_last);

	if (delta) {
		g_tx_done_last = done;
		if (delta <= g_tx_inflight)
			g_tx_inflight -= delta;
		else
			g_tx_inflight = 0U;
	}
}

static void phy_poll_once(void)
{
	int i;

	/* lan1: RTL8221B copper link (31.0xa402 bit2, latched-low: read twice).
	 * XMAC1/XPCS1/SerDes are attached only after the PHY reports link. */
	{
		int st, a434, r7580, speed, duplex, mode2p5, key;

		(void)mdio_mmd_read(RTL8221B_PHY_ADDR, RTL_MMD_VEND2, 0xa402);
		st = mdio_mmd_read(RTL8221B_PHY_ADDR, RTL_MMD_VEND2, 0xa402);
		if (st >= 0 && (st & 0x0004U)) {
			a434 = mdio_mmd_read(RTL8221B_PHY_ADDR,
					     RTL_MMD_VEND2, 0xa434);
			r7580 = mdio_mmd_read(RTL8221B_PHY_ADDR,
					      RTL_MMD_VEND1, 0x7580);
			/* 31.a434 PHYSR: bit3 duplex, bits 10:9 + 5:4 speed.
			 * 0x0000=10M, 0x0010=100M, 0x0020=1G, 0x0210=2.5G. */
			speed = 100;
			if (a434 >= 0) {
				switch (a434 & 0x630U) {
				case 0x0000U:
					speed = 10;
					break;
				case 0x0010U:
					speed = 100;
					break;
				case 0x0020U:
					speed = 1000;
					break;
				case 0x0210U:
				case 0x0230U:
					speed = 2500;
					break;
				default:
					speed = 100;
					break;
				}
			}
			duplex = (a434 >= 0) ? ((a434 >> 3) & 1) : 1;
			if (r7580 >= 0 && (r7580 & 0x3fU) == 0x16U)
				mode2p5 = 1;
			else if (r7580 >= 0 && (r7580 & 0x3fU) == 0x02U)
				mode2p5 = 0;
			else
				mode2p5 = (speed == 2500);

			key = 0x100 | (speed << 4) |
			      (duplex ? 0x8 : 0) | (mode2p5 ? 0x4 : 0);
			if (key != g_phy_state[0]) {
				int was_up = (g_phy_state[0] != -1);

				g_phy_state[0] = key;
				bprintf("[BootWeb] LAN1 PHY link: a402=0x%04x "
					"a434=0x%04x 7580=0x%04x -> %dM %s %s\n",
					(unsigned)st,
					a434 >= 0 ? (unsigned)a434 : 0xffffU,
					r7580 >= 0 ? (unsigned)r7580 : 0xffffU,
					speed, duplex ? "full" : "half",
					mode2p5 ? "2500BASE-X" : "SGMII");
				zx32_xmac1_init(speed, duplex, mode2p5);
				if (!was_up)
					bprintf("[BootWeb] LAN1 link up\n");
			} else {
				zx32_xmac1_enable(1);
			}
		} else {
			if (g_phy_state[0] != -1)
				zx32_xmac1_enable(0);
			g_phy_state[0] = -1;
		}
	}

	/* lan2..lan4: internal GEPHYs on C22 MDIO addresses 11/12/13. */
	for (i = 1; i < BW_NR_PORTS; i++) {
		int p1e, st;

		p1e = mdio_read_reg(g_phy_addr[i], 0x1e);
		mdio_write_reg(g_phy_addr[i], 0x1e, 0U);
		mdio_read_reg(g_phy_addr[i], 0x1a);
		udelay(50);
		st = mdio_read_reg(g_phy_addr[i], 0x1a);
		if (p1e >= 0)
			mdio_write_reg(g_phy_addr[i], 0x1e, (uint16_t)p1e);

		if (st < 0 || !(st & 0x40)) {
			if (g_phy_state[i] != -1) {
				g_phy_state[i] = -1;
				mmio_w32(ZX32_SMAC_BASE(i),
					 mmio_r32(ZX32_SMAC_BASE(i)) & ~0x3U);
			}
			continue;
		}
		{
			int key = st & 0x380;
			if (key != g_phy_state[i]) {
				int spd = (st >> 8) & 0x3;
				int dpx = (st >> 7) & 0x1;
				if (spd != 3) {
					smac_config_speed(i, spd, dpx);
					g_phy_state[i] = key;
					bprintf("[BootWeb] LAN%d link up (%s %s)\n",
						i + 1,
						spd == 2 ? "1000M" : (spd == 1 ? "100M" : "10M"),
						dpx ? "full" : "half");
				}
			} else {
				mmio_w32(ZX32_SMAC_BASE(i),
					 mmio_r32(ZX32_SMAC_BASE(i)) | 0x3U);
			}
		}
	}
}

static void zx_eth_hw_init(const uint8_t mac[6])
{
	static const uint64_t ppu_insns[23] = {
		0x0408061f00080000ULL, 0x0000041f00084000ULL,
		0x0000031904000004ULL, 0x0000000700180000ULL,
		0x8001bfe001080002ULL, 0x00000fd904000000ULL,
		0x0000000100180000ULL, 0x000002f804000008ULL,
		0x0000000000180000ULL, 0x1828052307000000ULL,
		0x1830052107004000ULL, 0x0000000000000000ULL,
		0x0000052505000408ULL, 0x0000000000000000ULL,
		0x0000029b04000000ULL, 0x0000000000180000ULL,
		0x1828052307000000ULL, 0x1810052307004000ULL,
		0x1e00052501000400ULL, 0x2600052801004e03ULL,
		0x0000029b04000000ULL, 0x0000011b04000008ULL,
		0x0000000000180000ULL,
	};
	static const uint32_t spa_ports[8] = {
		0x00310010U, 0x00520010U, 0x00730010U, 0x00940010U,
		0x00b50010U, 0x00d60010U, 0x00f70010U, 0x01f80000U,
	};
	uint32_t i, q, v, pair;
	uint8_t *bp0 = (uint8_t *)ZX32_BPPE0_PA;
	uint8_t *bp1 = (uint8_t *)ZX32_BPPE1_PA;

	/* Clocks & MDIO0 controller init (matching U-Boot np_init & mdio_init) */
	mmio_w32(TOPCRM_BASE + 0x0cU, mmio_r32(TOPCRM_BASE + 0x0cU) | 0x33U);
	mmio_w32(LSP1CRPM_BASE + 0x04U, 0x1381bU);
	mmio_w32(0x15600018UL, mmio_r32(0x15600018UL) | 0x1ffU);
	nppt_w(0x200018U, nppt_r(0x200018U) | (1U << 12));
	mdelay(2);
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 mmio_r32(MDIO_BASE + ZX32_MDIO_CMD) & ~0xc000U);
	(void)mmio_r32(MDIO_BASE + ZX32_MDIO_STAT);
	mmio_w32(MDIO_BASE + ZX32_MDIO_STAT, 0U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_CMD,
		 (mmio_r32(MDIO_BASE + ZX32_MDIO_CMD) | 0x1000U) & ~0x2000U);
	mmio_w32(MDIO_BASE + ZX32_MDIO_C45REG, 0U);

	/* Disable route clock before QMG/RED/PPU configuration */
	nppt_w(0x4000U, 2U);

	/* BMU disable & QMG init */
	nppt_w(0x3c000U, 0U);
	nppt_w(0x24060U, 0x5000U);
	nppt_w(0x24014U, 0x4bb84fa0U);
	nppt_w(0x24018U, 0U);
	nppt_w(0x24000U, 0xfU);
	for (i = 0; i < 400U; i++) {
		if ((nppt_r(0x24004U) & 0xfU) == 0xfU)
			break;
		udelay(10);
	}

	/* RED init */
	nppt_w(0x20004U, 4U);
	nppt_w(0x20084U, 0x4eff4effU);
	nppt_w(0x20088U, 0x4effU);
	for (q = 0U; q < 0x191U; q++)
		red_ind_write(q, 0U);
	for (q = 0U; q < 0x191U; q++)
		red_ind_write(0x00800000U | q, 0U);
	for (q = 0x140U; q < 0x178U; q++)
		red_ind_write(0x00800000U | q, 0x002000b0U);
	red_ind_write(0x00800178U, 0x002000b0U);
	nppt_w(0x20050U, 0x1fffU);
	nppt_w(0x20064U, 0x1fffU);
	nppt_w(0x20068U, 0x1fffU);

	/* SSCH & SOPC */
	nppt_w(0x2c000U, nppt_r(0x2c000U) | 0x3000U);
	nppt_w(0x343c4U, 0U);

	/* PPU 23-instruction microcode + 8 SPA port attributes */
	for (i = 0; i < 23U; i += 4U) {
		uint32_t take = (23U - i > 4U) ? 4U : (23U - i);
		ppu_write_4row(i, &ppu_insns[i], take);
	}
	for (i = 0; i < 8U; i++)
		spa_set_port_attr(spa_ports[i]);
	for (i = 0; i < 200U; i++) {
		if (mmio_r32(PPU_CFG_BASE + 0xd0U) & 1U)
			break;
		udelay(10);
	}
	mmio_w32(PPU_CFG_BASE + 0xd8U, 0x00c00241U);
	mmio_w32(PPU_CFG_BASE + 0xd4U, 0U);

	/* SMAC0..3 reset + init (keep RX/TX disabled until link up) */
	for (i = 0; i < BW_NR_PORTS; i++) {
		smac_init_port((int)i, 0x00ba2203U);
		mmio_w32(ZX32_SMAC_BASE(i), mmio_r32(ZX32_SMAC_BASE(i)) & ~0x3U);
		g_phy_state[i] = -1;
	}

	/* SDET & SPA TPID / pktlen filter */
	nppt_w(0x2040U, 0x0fa0000cU);
	nppt_w(0x2044U, 0x3e80000cU);
	nppt_w(0x8284U, 0x81008100U);
	nppt_w(0x8288U, 0x81008100U);
	nppt_w(0x828cU, 0x81008100U);
	nppt_w(0x8290U, 0x81008100U);
	for (i = 0; i < 8U; i++)
		spa_set_pkt_filter(i);
	spa_set_pkt_filter(15U);
	nppt_w(0xc008U, 0U);

	/* Drain any leftover pending RX descriptors from U-Boot */
	for (pair = 0; pair < 12U; pair++) {
		uint32_t reg = idm_r(0x0c4U + pair * 4U);
		uint32_t c1 = reg >> 16;
		uint32_t c0 = reg & 0xffffU;
		if (c1) {
			while (c1 > 0U) {
				uint32_t step = (c1 > 0x800U) ? 0x800U : c1;
				for (i = 0; i < 5000U; i++) {
					if (!(idm_r(0x088U) & 0x80000000U))
						break;
				}
				idm_w(0x088U, ((pair * 2U + 1U) << 12) | step);
				c1 -= step;
			}
		}
		if (c0) {
			while (c0 > 0U) {
				uint32_t step = (c0 > 0x800U) ? 0x800U : c0;
				for (i = 0; i < 5000U; i++) {
					if (!(idm_r(0x088U) & 0x80000000U))
						break;
				}
				idm_w(0x088U, ((pair * 2U) << 12) | step);
				c0 -= step;
			}
		}
	}

	/* Prepare IDM/BMU rings & buffer pools in uncached DDR (0x9f000000..0x9f838000) */
	bw_memset((void *)ZX32_BPPE0_PA, 0, ZX32_RING_BYTES);
	for (i = 0; i < ZX32_BP_RING_SIZE; i++)
		be32_w(bp0 + i * 4U,
		       (uint32_t)(ZX32_NORM_BUF_PA + (i & (ZX32_NORM_CNT - 1U)) * ZX32_NORM_STRIDE));
	for (i = 0; i < ZX32_BP_RING_SIZE; i++)
		be32_w(bp1 + i * 4U,
		       (uint32_t)(ZX32_JUMBO_BUF_PA + (i & (ZX32_JUMBO_CNT - 1U)) * ZX32_JUMBO_STRIDE));
	g_bp0_prod = ZX32_NORM_CNT;
	g_bp1_prod = ZX32_JUMBO_CNT;
	zx32_dma_mb();

	/* IDM & BMU register programming (ZX279132 full register set) */
	v = idm_r(0x000U) | 0x000f3007U;
	idm_w(0x000U, v);
	v = (idm_r(0x000U) & 0xf00fffffU) | 0x01f00000U;
	idm_w(0x000U, v);

	idm_w(0x054U, 0x06060606U);
	idm_w(0x058U, 0x00060606U);
	idm_w(0x05cU, 0x07070707U);
	idm_w(0x060U, 0x07070707U);
	idm_w(0x090U, 20U);
	idm_w(0x094U, 1U);
	idm_w(0x3fcU, 0x00000f49U);
	idm_w(0x074U, 0x00000210U);
	for (i = 0x014U; i <= 0x034U; i += 4U)
		idm_w(i, 0x00800080U);
	idm_w(0x038U, 50000U);
	idm_w(0x010U, 128U);
	idm_w(0x0bcU, 0U);
	idm_w(0x2c8U, (idm_r(0x2c8U) & 0xc0ffffffU) | 0x12000000U);
	idm_w(0x124U, ZX32_RX_OFFSET);
	idm_w(0x10cU, 0x100U);
	idm_w(0x110U, 0x100U);
	idm_w(0x104U, (uint32_t)ZX32_BPPE0_PA);
	idm_w(0x108U, (uint32_t)ZX32_BPPE1_PA);
	zx32_dma_mb();
	idm_w(0x100U, 0x400U);
	idm_w(0x100U, 0x01000000U);
	idm_w(0x0c0U, 0U);
	idm_w(0x000U, idm_r(0x000U) & 0x8fffffffU);
	idm_w(0x070U, ZX32_RX_RING_DEPTH - 1U);
	idm_w(0x00cU, 0x04000000U);
	idm_w(0x004U, (uint32_t)ZX32_TX_DESC_PA);
	idm_w(0x008U, (uint32_t)ZX32_RX_DESC_PA);
	zx32_dma_mb();

	/* Set ONU/SPA MAC */
	nppt_w(0x8300U, ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) |
			((uint32_t)mac[4] << 8) | mac[5]);
	nppt_w(0x8304U, ((uint32_t)mac[0] << 8) | mac[1]);

	for (q = 0; q < 24U; q++)
		g_rx_idx[q] = 0U;
	g_tx_done_last = (uint16_t)(idm_r(0x084U) & 0xffffU);
	g_tx_idx = (uint32_t)g_tx_done_last & (ZX32_TX_RING_DEPTH - 1U);
	g_tx_inflight = 0U;

	/* Enable route clock */
	nppt_w(0x4000U, 3U);

	/* Wake internal GEPHYs only if BMCR_PDOWN (0x0800) is set.
	 * Port0 (g_phy_addr[0]) is really the external RTL8221B 2.5G PHY on
	 * MDIO addr 10 in this header's legacy map; skip it here and arm it
	 * separately through its C45 interface. */
	for (i = 1; i < BW_NR_PORTS; i++) {
		int bmcr = mdio_read_reg(g_phy_addr[i], 0x00);
		if (bmcr >= 0 && (bmcr & 0x0800))
			mdio_write_reg(g_phy_addr[i], 0x00,
				       (uint16_t)(((uint32_t)bmcr & ~0x0800U) | 0x1200U));
	}

	/* Reset/arm RTL8221B (C45).  XMAC1 + XPCS1 + SerDes lane 1 are
	 * attached later by phy_poll_once() once the PHY reports link. */
	rtl8221b_init();
	phy_poll_once();
}

static void eth_tx_port(int port, const uint8_t *frame, uint32_t len)
{
	uint32_t pad_len = (len < 64U) ? 64U : len;
	int tries = 0;
	uint32_t slot;
	uintptr_t buf_base;
	uint8_t *dst, *d;
	uint16_t lf;

	if (len > 1536U || port < 0 || port >= BW_NR_PORTS)
		return;

	while (g_tx_inflight >= 64U && tries++ < 50000) {
		tx_reclaim();
		if (g_tx_inflight >= 64U)
			udelay(5);
	}
	tx_reclaim();
	if (g_tx_inflight >= 120U)
		return;

	slot = g_tx_idx & (ZX32_TX_BUF_SLOTS - 1U);
	buf_base = ZX32_TX_BUF_PA + (uintptr_t)slot * ZX32_NORM_STRIDE;
	dst = (uint8_t *)(buf_base + ZX32_TX_OFFSET);
	bw_memcpy(dst, frame, len);
	if (pad_len > len)
		bw_memset(dst + len, 0, pad_len - len);

	d = (uint8_t *)(ZX32_TX_DESC_PA + (uintptr_t)g_tx_idx * 32UL);
	bw_memset(d, 0, 32U);
	le32_w(d + 0, (uint32_t)buf_base);
	lf = (uint16_t)((pad_len & 0x3fffU) << 1); /* bit0=0: addr_type=0 (do not BMU-free) */
	d[4] = (uint8_t)(lf & 0xffU);
	d[5] = (uint8_t)(lf >> 8);
	d[6] = (uint8_t)ZX32_TX_OFFSET;
	d[7] = 0x0fU;
	/* IDM metadata[0] = 0x00400000 | (hwport << 16), U-Boot convention. */
	d[10] = (uint8_t)(0x40U | ((uint32_t)g_hw_port[port] & 0x3fU));
	zx32_dma_mb();

	g_tx_idx = (g_tx_idx + 1U) & (ZX32_TX_RING_DEPTH - 1U);
	idm_w(0x080U, 1U << 17);
	g_tx_inflight++;
}

static void eth_tx_send(int port, const uint8_t *frame, uint32_t len)
{
	if (port >= 0 && port < BW_NR_PORTS) {
		eth_tx_port(port, frame, len);
		return;
	}
	/* ppu_insns[0..8] floods CPU TX frames to all enabled SMAC ports. */
	{
		int p;
		for (p = 0; p < BW_NR_PORTS; p++) {
			if (g_phy_state[p] != -1) {
				eth_tx_port(p, frame, len);
				return;
			}
		}
		eth_tx_port(2, frame, len);
	}
}

static void idm_release_rx(uint32_t q, uint32_t cnt)
{
	while (cnt > 0U) {
		uint32_t step = (cnt > 0x800U) ? 0x800U : cnt;
		uint32_t i;
		for (i = 0; i < 5000U; i++) {
			if (!(idm_r(0x088U) & 0x80000000U))
				break;
		}
		idm_w(0x088U, (q << 12) | step);
		cnt -= step;
	}
}

static void eth_poll_rx_queue(uint32_t q, uint32_t cnt,
			      uint32_t *norm_cnt, uint32_t *jumbo_cnt)
{
	uint8_t *ring = (uint8_t *)(ZX32_RX_DESC_PA + (uintptr_t)q * 0x8000UL);
	uint32_t k;

	for (k = 0; k < cnt; k++) {
		uint8_t *d;
		uint32_t buf_pa, pkt_len;
		int is_jumbo, src_hw_port;

		zx32_dma_mb();
		d = ring + (size_t)g_rx_idx[q] * 32U;
		buf_pa = le32_r(d + 0);
		if (buf_pa == 0U) {
			uint32_t scan;
			for (scan = 1U; scan < ZX32_RX_RING_DEPTH; scan++) {
				uint32_t cand = (g_rx_idx[q] + scan) & (ZX32_RX_RING_DEPTH - 1U);
				uint8_t *dc = ring + (size_t)cand * 32U;
				uint32_t pa = le32_r(dc + 0);
				if (pa != 0U) {
					g_rx_idx[q] = cand;
					d = dc;
					buf_pa = pa;
					break;
				}
			}
		}
		g_rx_idx[q] = (g_rx_idx[q] + 1U) & (ZX32_RX_RING_DEPTH - 1U);
		pkt_len = le16_r(d + 4) & 0x3fffU;
		is_jumbo = (d[5] >> 6) & 1;
		src_hw_port = d[6] & 0x3f;
		le32_w(d + 0, 0U);

		if (!is_jumbo && pkt_len >= 14U && pkt_len <= 2048U &&
		    buf_pa >= ZX32_NORM_BUF_PA && buf_pa < ZX32_TX_BUF_PA) {
			int rx_port = -1;
			int p;

			for (p = 0; p < BW_NR_PORTS; p++) {
				if (src_hw_port == (int)g_hw_port[p]) {
					rx_port = p;
					break;
				}
			}
			bw_memcpy(g_rx_bounce,
				  (const void *)(uintptr_t)(buf_pa + ZX32_RX_OFFSET),
				  pkt_len);
			process_eth_frame(rx_port, g_rx_bounce, pkt_len);
		}

		if (buf_pa >= ZX32_NORM_BUF_PA && buf_pa < ZX32_BUF_END_PA) {
			if (!is_jumbo) {
				uint32_t idx = g_bp0_prod;
				uint8_t *slot = (uint8_t *)(ZX32_BPPE0_PA + (uintptr_t)idx * 4U);
				be32_w(slot, buf_pa);
				g_bp0_prod = (idx + 1U) & (ZX32_BP_RING_SIZE - 1U);
				(*norm_cnt)++;
			} else {
				uint32_t idx = g_bp1_prod;
				uint8_t *slot = (uint8_t *)(ZX32_BPPE1_PA + (uintptr_t)idx * 4U);
				be32_w(slot, buf_pa);
				g_bp1_prod = (idx + 1U) & (ZX32_BP_RING_SIZE - 1U);
				(*jumbo_cnt)++;
			}
		}
	}
	zx32_dma_mb();
	idm_release_rx(q, cnt);
}

static void eth_poll_rx(void)
{
	int pair;
	uint32_t norm_cnt = 0, jumbo_cnt = 0;

	for (pair = 11; pair >= 0; pair--) {
		uint32_t reg = idm_r(0x0c4U + (uint32_t)pair * 4U);
		uint32_t c1 = reg >> 16;
		uint32_t c0 = reg & 0xffffU;

		if (c1)
			eth_poll_rx_queue((uint32_t)pair * 2U + 1U, c1, &norm_cnt, &jumbo_cnt);
		if (c0)
			eth_poll_rx_queue((uint32_t)pair * 2U, c0, &norm_cnt, &jumbo_cnt);
	}

	if (norm_cnt || jumbo_cnt)
		zx32_dma_mb();
	while (norm_cnt >= 0x400U) {
		idm_w(0x100U, 0x400U);
		norm_cnt -= 0x400U;
	}
	while (jumbo_cnt >= 0x400U) {
		idm_w(0x100U, 0x04000000U);
		jumbo_cnt -= 0x400U;
	}
	if (norm_cnt || jumbo_cnt)
		idm_w(0x100U, (jumbo_cnt << 16) | norm_cnt);
}

#endif /* BOOTWEB_ETH_ZX279132_HW_H */
