/* SPDX-License-Identifier: GPL-2.0 */
#include "hw.h"

static uint32_t g_bootm_magic_once = 0x4f4e4345U; /* in .data, reloaded once per bootm */

int bootweb_main(int argc, char *const argv[])
{
	uint8_t nand_id[4];
	uint8_t mac[6];
	char sn[32];
	struct zxbw_state st;
	int enter_web = 0;

	(void)argc;
	(void)argv;

	/* U-Boot 2016.01 bootm calls standalone ep twice (FAKE_GO then GO) */
	if (g_bootm_magic_once != 0x4f4e4345U)
		return 0;
	g_bootm_magic_once = 0U;

	timer_init();
	gpio_init();

	if (nand_init(nand_id) != 0) {
		bprintf("[BootWeb] SPI-NAND init failed!\n");
		return -1;
	}

	bprintf("\n[BootWeb] ZTE %s BootWeb %s (NAND ID=%02x %02x %02x)\n",
		hw_get_model_name(), BOOTWEB_VERSION, nand_id[0], nand_id[1], nand_id[2]);

	/* 解析写入布局 (持久锁 → flash 探测 → OEM 默认)，引导链与刷写引擎都依赖它。
	 * env 的 bootcmd 不在开机时对账: 刷写/切换引导方式/自升级/启动已安装
	 * 系统这些「改变状态的操作」各自负责写入; 开机只做只读校验
	 * (uboot_env_delegate_chain_ok), env 未生效时由读内存兜底保证本次能启动。 */
	bw_layout_init();

	zxbw_load_state(&st);
	zxbw_get_identity(mac, sn);

	if (mmio_r32(FORCE_WEB_MAGIC_ADDR) == FORCE_WEB_MAGIC) {
		mmio_w32(FORCE_WEB_MAGIC_ADDR, 0U);
		dcache_clean_range((void *)FORCE_WEB_MAGIC_ADDR, 64U);
		bprintf("[BootWeb] RAM magic detected -> entering Web recovery\n");
		enter_web = 1;
	} else if (st.mode == ZXBW_MODE_BOOTWEB) {
		bprintf("[BootWeb] One-shot BootWeb flag detected -> resetting to OWRT\n");
		st.mode = ZXBW_MODE_OWRT;
		zxbw_save_state(&st);
		enter_web = 1;
	} else {
		/* 3000ms WiFi / LED / Reset button window (active-low GPIO 40/42/44) */
		uint64_t t0 = get_time_ms();
		uint32_t low_ms = 0;
		int pressed_btn = 0;
		bprintf("[BootWeb] Hold WiFi / LED / Reset button within 3s for Web recovery...\n");
		while ((get_time_ms() - t0) < 3000ULL) {
			uint64_t elapsed = get_time_ms() - t0;
			int btn = recovery_button_pressed();
			led_set(GPIO_LED_FAULT, ((elapsed / 80ULL) & 1ULL) ? 1 : 0);
			if (btn != 0) {
				low_ms += 10U;
				pressed_btn = btn;
				if (low_ms >= 50U) {
					bprintf("[BootWeb] Button GPIO %d pressed -> entering Web recovery\n",
						pressed_btn);
					enter_web = 1;
					break;
				}
			} else {
				low_ms = 0;
				pressed_btn = 0;
			}
			mdelay(10);
		}
		led_set(GPIO_LED_FAULT, 0);
		if (enter_web && st.mode != ZXBW_MODE_OWRT) {
			st.mode = ZXBW_MODE_OWRT;
			zxbw_save_state(&st);
		}
	}

	if (enter_web) {
		bootweb_server_run(mac, sn);
		return 0;
	}

	/* Ensure FIT buffer starts invalid unless loaded */
	mmio_w32(FIT_LOAD_ADDR, 0U);
	dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);

	if (st.mode == ZXBW_MODE_OEM_ONCE) {
		/* 「启动已安装系统」+ 委托模式: env 委托链若还没生效(刚写入
		 * 未生效/env 写入失败), 交回后 U-Boot 旧 bootcmd 没有 bootm
		 * 前的整区 nand read, bootm 0x8c000000 撞空地址落到
		 * bootcmd_orig -> 这次启动进的是原厂系统而不是已安装系统。
		 * 此时 bootweb 先把 kernel1 已装内核读入 FIT_LOAD_ADDR
		 * (0x8c000000) 再交回, 旧链的 bootm 正好接到它。 */
		if (bw_bootdelegate_get() && kernel1_fit_header_ok() &&
		    !uboot_env_delegate_chain_ok()) {
			uint32_t fit_sz = 0;
			if (kernel1_load_fit_to_ram(FIT_LOAD_ADDR, &fit_sz) == 0) {
				bprintf("[BootWeb] delegate env 未生效 -> bootweb 先读内核 %u 字节交回\n",
					fit_sz);
			} else {
				mmio_w32(FIT_LOAD_ADDR, 0U);
				dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
			}
		}
		bprintf("[BootWeb] One-shot OEM boot flag detected -> clearing to OWRT and booting OEM\n");
		st.mode = ZXBW_MODE_OWRT;
		zxbw_save_state(&st);
		return 0;
	}

	{
		uint32_t fit_sz = 0;
		uint64_t t_start = get_time_ms();

		/* 委托引导: 委托位 + kernel1 裸 FIT 在位 + env 确实已是委托链
		 * (bootm 前含整区 nand read) 三者齐备才交回。U-Boot 本次开机
		 * 已把 env 读进 RAM —— 委托链刚写入还没生效(env 写入失败/被
		 * 外部改回/首次设置)时交回, bootm 0x8c000000 撞空地址只能落
		 * 到 bootcmd_orig 兜底, 已装系统可能起不来; 此时 bootweb 本次
		 * 不交回, 照旧自己整区读内核引导。env 的补写由刷写/切换引导
		 * 方式等操作完成, 下次开机起才真正委托。 */
		if (bw_bootdelegate_get() && kernel1_fit_header_ok() &&
		    uboot_env_delegate_chain_ok()) {
			bprintf("[BootWeb] delegate: kernel1 FIT ok -> not loading, hand over to bootcmd_orig\n");
			led_set(GPIO_LED_POWER, 1);
			led_set(GPIO_LED_PON, 1);
			return 0;
		}

		if (mtd8_load_fit_to_ram(FIT_LOAD_ADDR, &fit_sz) == 0) {
			bprintf("[BootWeb] Loaded OpenWrt FIT (%u bytes) to 0x%08x in %u ms\n",
				fit_sz, (unsigned)FIT_LOAD_ADDR,
				(unsigned)(get_time_ms() - t_start));
			led_set(GPIO_LED_POWER, 1);
			led_set(GPIO_LED_PON, 1);
		} else if (kernel1_load_fit_to_ram(FIT_LOAD_ADDR, &fit_sz) == 0) {
			bprintf("[BootWeb] Loaded combo kernel FIT (%u bytes) from kernel1 to 0x%08x in %u ms\n",
				fit_sz, (unsigned)FIT_LOAD_ADDR,
				(unsigned)(get_time_ms() - t_start));
			led_set(GPIO_LED_POWER, 1);
			led_set(GPIO_LED_PON, 1);
		} else if (oem_k1_is_valid()) {
			mmio_w32(FIT_LOAD_ADDR, 0U);
			dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
			bprintf("[BootWeb] No OpenWrt firmware & OEM kernel1 valid -> booting OEM\n");
			return 0;
		} else {
			bprintf("[BootWeb] No valid OpenWrt firmware -> entering Web recovery\n");
			mmio_w32(FIT_LOAD_ADDR, 0U);
			dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
			bootweb_server_run(mac, sn);
			return 0;
		}
	}

	return 0;
}
