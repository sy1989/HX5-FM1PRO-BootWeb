/* SPDX-License-Identifier: GPL-2.0 */
#include "hw.h"

#define FDT_MAGIC	0xd00dfeedU

static uint32_t g_bootm_magic_once = 0x4f4e4345U; /* in .data, reloaded once per bootm */

/* OEM handback: if this session's U-Boot script is still a stale third-party
 * o chain (with a trailing bootm), returning would resume that extra bootm
 * instead of booting OEM. Reboot so U-Boot reloads the restored env o. */
static void bootweb_oem_handback(int o_bootm_snapshot)
{
	if (o_bootm_snapshot) {
		bprintf("[BootWeb] OEM target but boot-time o chain has trailing bootm -> "
			"reboot to reload restored env o\n");
		mdelay(200);
		soc_reset();
	}
}

int bootweb_main(int argc, char *const argv[])
{
	uint8_t nand_id[4];
	uint8_t mac[6];
	char sn[32];
	struct zxbw_state st;
	int enter_web = 0;
	int from_web = 0;
	int o_bootm_snapshot = 0;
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

	/* U-Boot 的 `run o` 在进入 bootm 前已把整条脚本复制到其命令缓冲中,
	 * 本次开机后续在恢复台里更新 env `o` 不会改变当前正在执行的脚本。
	 * 是否交回后还有下一步 bootm 必须按开机时的 env `o` 快照判断; 否则
	 * 刷写刚补入的第二段 bootm 会让 BootWeb 误以为交回后 U-Boot 会引导
	 * 新内核, 实际却执行到旧脚本末尾落到 bootzpon 原厂兜底。 */
	o_bootm_snapshot = zxbw_env_o_boots_kernel();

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
		/* 开机恢复窗口: PON/LOS/WAN 跑马灯 + 按键检测, 并在网络可用时
		 * 并行监听 GET /recover 激活 Web 服务 (参考 SG350H 单窗口设计)。
		 * BOOTWEB_WINDOW_NET=0 时退回纯按键窗口, 不建网、不影响网口状态。 */
		static const uint32_t chase_leds[3] = {
			GPIO_LED_PON, GPIO_LED_FAULT, GPIO_LED_WAN
		};
		uint64_t t0 = get_time_ms();
		uint64_t link_t0 = 0ULL;	/* LAN 链路 up 时刻 */
		int link_seen = 0;		/* 链路是否曾 up (独立于时刻, 避免 0 时刻歧义) */
		uint32_t low_ms = 0;
		int pressed_btn = 0;
#if BOOTWEB_WINDOW_NET
		bootweb_gate_lock();
		bootweb_net_init(mac);
		bprintf("[BootWeb] Web window: %ums after LAN link up (hard cap %ums), "
			"GET http://192.168.1.1/recover or hold WiFi / LED / Reset...\n",
			(unsigned)BOOTWEB_WINDOW_LINK_MS, (unsigned)BOOTWEB_WINDOW_HARD_MS);
#else
		bprintf("[BootWeb] Hold WiFi / LED / Reset button within %ums for "
			"Web recovery...\n", (unsigned)BOOTWEB_WINDOW_MS);
#endif
		for (;;) {
			uint64_t now = get_time_ms();
			uint64_t elapsed = now - t0;
			int btn = recovery_button_pressed();
			uint32_t phase = (uint32_t)((elapsed / 100ULL) % 3ULL);
			for (i = 0; i < (int)(sizeof(chase_leds) / sizeof(chase_leds[0])); i++)
				led_set(chase_leds[i], (uint32_t)i == phase ? 1 : 0);
#if BOOTWEB_WINDOW_NET
			bootweb_net_poll_once();

			/* 链路 up 后才开始算访问窗口; 之前只受总硬上限约束 */
			if (!link_seen && bootweb_net_link_up()) {
				link_seen = 1;
				link_t0 = now;
				bprintf("[BootWeb] LAN link up -> %ums Web window starts\n",
					(unsigned)BOOTWEB_WINDOW_LINK_MS);
			}
			/* 超时: 链路 up 后满 LINK_MS, 或总共满 HARD_MS(没插网线兜底) */
			if ((link_seen &&
			     (now - link_t0) >= (uint64_t)BOOTWEB_WINDOW_LINK_MS) ||
			    elapsed >= (uint64_t)BOOTWEB_WINDOW_HARD_MS)
				break;

			if (bootweb_gate_is_open()) {
				bprintf("[BootWeb] Web recovery armed via /recover\n");
				enter_web = 1;
				break;
			}
#else
			if (elapsed >= (uint64_t)BOOTWEB_WINDOW_MS)
				break;
#endif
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
		for (i = 0; i < (int)(sizeof(chase_leds) / sizeof(chase_leds[0])); i++)
			led_set(chase_leds[i], 0);
#if BOOTWEB_WINDOW_NET
		if (enter_web) {
			bootweb_gate_unlock();	/* 按键触发时也要放开门禁 */
		} else {
			/* 超时未激活: 尽力清零网络硬件, 再交回原引导 */
			bootweb_net_quiesce();
			bprintf("[BootWeb] Window closed, continuing boot\n");
		}
#endif
		if (enter_web && st.mode != ZXBW_MODE_OWRT) {
			st.mode = ZXBW_MODE_OWRT;
			zxbw_save_state(&st);
		}
	}

	if (enter_web) {
		bootweb_server_run(mac, sn);
		/* 用户在恢复台点「启动已安装系统」: 不重启, 退出服务继续引导交接 */
		from_web = 1;
		bprintf("[BootWeb] Web service exited -> continue boot handover\n");
	}

handover:
	if (from_web) {
		/* 恢复台里可能改过 env/布局或刷过固件: 重新读取当前状态 */
		bw_layout_init();
		zxbw_load_state(&st);
		if (st.mode == ZXBW_MODE_OEM_ONCE) {
			st.mode = ZXBW_MODE_OWRT;
			zxbw_save_state(&st);
		}
	}

	/* 委托链在启动 bootweb **之前**已把 kernel1 整区 nand read 到
	 * FIT_LOAD_ADDR(每次开机重新读, 刷写后的新内核自然被读到):
	 * RAM 里已是有效 FIT 时保留(交回后 bootm 直接用), 无预读
	 * (标准链/旧版委托链启动)时清零, 由 bootweb 自己读。 */
	if (from_web || mmio_r32(FIT_LOAD_ADDR) != FDT_MAGIC) {
		/* 恢复台退出(可能刚刷写过)一律重新加载当前内核, 避免用旧 RAM
		 * 内容; 正常路径非 FIT 时清零后由下面重新读取。 */
		mmio_w32(FIT_LOAD_ADDR, 0U);
		dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
	}

	if (!from_web && st.mode == ZXBW_MODE_OEM_ONCE) {
		/* 「启动已安装系统」+ 委托模式: env 委托链若还没生效(刚写入
		 * 未生效/env 写入失败), 本次开机 U-Boot 的 bootcmd 形态未知:
		 * 旧委托链已在 bootweb 前整区预读过 kernel1(RAM 已是有效
		 * FIT, 直接交回即可); 其他形态没有预读, bootweb 先把
		 * kernel1 已装内核读入 FIT_LOAD_ADDR (0x88000000) 再交回,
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
		int tp;

		/* 委托引导: 委托位 + kernel1 裸 FIT 在位 + env 确实已是委托链
		 * (启动 bootweb 前含整区 nand read) 三者齐备才交回。内核已由
		 * U-Boot 本次开机预读到 RAM(重刷后的新内核随重启重新读取),
		 * bootweb 不读不碰, 交回后 bootm 直接用它。U-Boot 本次开机
		 * 已把 env 读进 RAM —— 委托链刚写入还没生效(env 写入失败/
		 * 被外部改回/首次设置)时, 本次 bootcmd 形态未知: bootweb
		 * 自己整区读内核到 0x88000000 再交回 —— 新委托链交回后只
		 * bootm 不再二次 nand read, 旧标准链也不依赖预读, 都能正确
		 * 引导。env 的补写由刷写等操作完成, 下次开机起才纯委托。 */
		if (!from_web && bw_bootdelegate_get() && kernel1_fit_header_ok() &&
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

		/* 是否已刷第三方系统: 只看 env 是否记录了内核读法
		 * (kstart/klen/kmode -> recipe)。没有记录 = 原厂系统, 直接
		 * 退出等原厂引导; 有记录 = 第三方, 按记录加载内核再 bootm。 */
		tp = (st.recipe_magic == ZXBW_RECIPE_MAGIC);

		if (tp) {
			int loaded = 0;

			/* 已刷第三方系统: 重新加载当前内核 (恢复台退出时可能刚
			 * 刷过固件, 必须读最新内容)。优先按记录的读法, 失败再
			 * 两种读法都试一遍。 */
			if (st.recipe_magic == ZXBW_RECIPE_MAGIC) {
				if (st.kern_read_mode == ZXBW_KREAD_UBI_VOL)
					loaded = (mtd8_load_fit_to_ram(FIT_LOAD_ADDR,
								       &fit_sz) == 0);
				else if (st.kern_read_mode == ZXBW_KREAD_RAW_FIT)
					loaded = (kernel1_load_fit_to_ram(FIT_LOAD_ADDR,
									  &fit_sz) == 0);
			}
			if (!loaded &&
			    mtd8_load_fit_to_ram(FIT_LOAD_ADDR, &fit_sz) == 0)
				loaded = 1;
			if (!loaded &&
			    kernel1_load_fit_to_ram(FIT_LOAD_ADDR, &fit_sz) == 0)
				loaded = 1;

			if (loaded) {
				bprintf("[BootWeb] Loaded installed OpenWrt FIT (%u bytes) to 0x%08x in %u ms\n",
					fit_sz, (unsigned)FIT_LOAD_ADDR,
					(unsigned)(get_time_ms() - t_start));
				led_set(GPIO_LED_POWER, 1);
				led_set(GPIO_LED_PON, 1);

				/* 开机时的 o 脚本里有后续 bootm: 交回 U-Boot 由下一步引导。
				 * 开机时的 o 脚本没有后续 bootm (安装期链/刷写前链): 自行 bootm。 */
				if (o_bootm_snapshot) {
					bprintf("[BootWeb] boot-time o chain has next bootm -> hand over to U-Boot\n");
					return 0;
				}
				{
					static char bmsg[200];
					bprintf("[BootWeb] boot-time o chain lacks kernel bootm -> bootm 0x%08x directly\n",
						(unsigned)FIT_LOAD_ADDR);
					if (bootweb_boot_installed_fit(
						    (const uint8_t *)FIT_LOAD_ADDR,
						    fit_sz, bmsg, sizeof(bmsg)) == 0)
						return 0;
					bprintf("[BootWeb] direct bootm rejected: %s\n", bmsg);
				}
			} else {
				bprintf("[BootWeb] Installed OpenWrt kernel load failed\n");
				if (oem_k1_is_valid()) {
					mmio_w32(FIT_LOAD_ADDR, 0U);
					dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
					bprintf("[BootWeb] fallback -> booting OEM\n");
					bootweb_oem_handback(o_bootm_snapshot);
					return 0;
				}
			}
		} else {
			/* 无 recipe = 原厂系统: 不校验 kernel1 头 (不同版本 kernel
			 * 分区位置/大小不同), 一律交回原厂 bootzpon 引导; 真引导
			 * 不了用户可自行再进 BootWeb。若本次启动走的还是带第二
			 * 段 bootm 的旧第三方 o 脚本 (例如刚在恢复台点过「恢复
			 * 原厂引导」), 直接返回会续跑旧脚本, 改为重启让 U-Boot
			 * 重新读到已恢复的 bootweb-only env o。 */
			mmio_w32(FIT_LOAD_ADDR, 0U);
			dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
			bprintf("[BootWeb] No kernel recipe (OEM) -> hand back to stock boot\n");
			bootweb_oem_handback(o_bootm_snapshot);
			return 0;
		}

		bprintf("[BootWeb] No valid bootable firmware -> entering Web recovery\n");
		mmio_w32(FIT_LOAD_ADDR, 0U);
		dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
		bootweb_server_run(mac, sn);
		from_web = 1;
		goto handover;
	}

	return 0;
}
