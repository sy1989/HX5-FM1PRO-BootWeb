/* SPDX-License-Identifier: GPL-2.0 */
#include "hw.h"

#define FDT_MAGIC	0xd00dfeedU

static uint32_t g_bootm_magic_once = 0x4f4e4345U; /* in .data, reloaded once per bootm */

int bootweb_main(int argc, char *const argv[])
{
	uint8_t nand_id[4];
	uint8_t mac[6];
	char sn[32];
	struct zxbw_state st;
	int enter_web = 0;
	int i, syzygy_wps = 0;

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

	/* Syzygy 迁移触发器: 他家 o 链 `go 81000000 wps` 传入的 argv 是唯一
	 * 触发签名 (自家 o 链 plain bootm 不带该参数; RAM magic/env/按键另走
	 * 各自通道)。仅当 env 同时具备他的 m6_* 特征时改写 o 链并重启 ——
	 * 迁移后开机即纯我们的引导, 无已装系统则自动进 Web 恢复台。 */
	for (i = 0; i < argc; i++)
		if (argv[i] && bw_strcmp(argv[i], "wps") == 0) {
			syzygy_wps = 1;
			break;
		}

	/* 解析写入布局 (持久锁 → flash 探测 → OEM 默认)，引导链与刷写引擎都依赖它。
	 * env 的 bootcmd 不在开机时对账: 刷写/切换引导方式/自升级/启动已安装
	 * 系统这些「改变状态的操作」各自负责写入; 开机只做只读校验
	 * (uboot_env_delegate_chain_ok), env 未生效时由读内存兜底保证本次能启动。 */
	bw_layout_init();

	if (syzygy_wps) {
		char mig_msg[128];
		int rc = syzygy_env_migrate(mig_msg, sizeof(mig_msg));

		if (rc > 0) {
			/* 他的链在 `run o` 之后还跟着 `run m6_b` 引导 B 槽,
			 * 必须立即重启让新 env 生效, 不能继续跑。 */
			bprintf("[BootWeb] Migration done -> rebooting to apply.\n");
			mdelay(200);
			soc_reset();
		}
		if (rc < 0)
			bprintf("[BootWeb] Syzygy migrate failed: %s\n", mig_msg);
		/* rc == 0: env 已是我们的链, 照常走下面的正常流程 */
	}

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

	/* 委托链在启动 bootweb **之前**已把 kernel1 整区 nand read 到
	 * FIT_LOAD_ADDR(每次开机重新读, 刷写后的新内核自然被读到):
	 * RAM 里已是有效 FIT 时保留(交回后 bootm 直接用), 无预读
	 * (标准链/旧版委托链启动)时清零, 由 bootweb 自己读。 */
	if (mmio_r32(FIT_LOAD_ADDR) != FDT_MAGIC) {
		mmio_w32(FIT_LOAD_ADDR, 0U);
		dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
	}

	if (st.mode == ZXBW_MODE_OEM_ONCE) {
		/* 「启动已安装系统」+ 委托模式: env 委托链若还没生效(刚写入
		 * 未生效/env 写入失败), 本次开机 U-Boot 的 bootcmd 形态未知:
		 * 旧委托链已在 bootweb 前整区预读过 kernel1(RAM 已是有效
		 * FIT, 直接交回即可); 其他形态没有预读, bootweb 先把
		 * kernel1 已装内核读入 FIT_LOAD_ADDR (0x8c000000) 再交回,
		 * bootm 正好接到它。 */
		if (bw_bootdelegate_get() && kernel1_fit_header_ok() &&
		    !uboot_env_delegate_chain_ok() &&
		    mmio_r32(FIT_LOAD_ADDR) != FDT_MAGIC) {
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
		 * (启动 bootweb 前含整区 nand read) 三者齐备才交回。内核已由
		 * U-Boot 本次开机预读到 RAM(重刷后的新内核随重启重新读取),
		 * bootweb 不读不碰, 交回后 bootm 直接用它。U-Boot 本次开机
		 * 已把 env 读进 RAM —— 委托链刚写入还没生效(env 写入失败/
		 * 被外部改回/首次设置)时, 本次 bootcmd 形态未知: bootweb
		 * 自己整区读内核到 0x8c000000 再交回 —— 新委托链交回后只
		 * bootm 不再二次 nand read, 旧标准链也不依赖预读, 都能正确
		 * 引导。env 的补写由刷写等操作完成, 下次开机起才纯委托。 */
		if (bw_bootdelegate_get() && kernel1_fit_header_ok() &&
		    uboot_env_delegate_chain_ok()) {
			int ok;

			if (mmio_r32(FIT_LOAD_ADDR) == FDT_MAGIC) {
				bprintf("[BootWeb] delegate: kernel1 pre-read in RAM -> hand over to bootcmd\n");
				ok = 1;
			} else if (kernel1_load_fit_to_ram(FIT_LOAD_ADDR,
							   &fit_sz) == 0) {
				bprintf("[BootWeb] delegate: pre-read missing -> bootweb loaded %u bytes, hand over\n",
					fit_sz);
				ok = 1;
			} else {
				ok = 0;
			}
			if (ok) {
				led_set(GPIO_LED_POWER, 1);
				led_set(GPIO_LED_PON, 1);
				return 0;
			}
			mmio_w32(FIT_LOAD_ADDR, 0U);
			dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
			bprintf("[BootWeb] delegate: kernel read failed -> fallback to normal boot path\n");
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
