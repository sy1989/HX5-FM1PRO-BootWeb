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
	char o_snap[ZXBW_ENV_VALUE_MAX + 1];
	struct zxbw_state st;
	int enter_web = 0;
	int from_web = 0;
	int o_bootm_snapshot = 0;
	int read_mode = ZXBW_READ_WEB, web_bootm = 0;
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
	 * bootcmd 全程保持原厂值, 引导链只在 env `o` (自定义 o 链):
	 * 刷写/切换引导方式/自升级/启动已安装系统这些「改变状态的操作」各自
	 * 负责同步 env; 开机只做只读校验 (uboot_env_ochain_ok), env 未生效时
	 * 由 BootWeb 读内存兜底保证本次能启动。 */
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
	if (zxbw_env_get("o", o_snap, sizeof(o_snap)) != 0)
		o_snap[0] = '\0';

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
	/* 引导选项: read_mode = READ_PRE(启动前 o 链读) / READ_POST(交回后
	 * o 链读) / READ_WEB(BootWeb 读); web_bootm=1 时 BootWeb 读入后直接 bootm。 */
	uboot_env_o_mode(&read_mode, &web_bootm);

	/* 自定义 o 链(预读形态)在启动 bootweb **之前**已把内核读入
	 * FIT_LOAD_ADDR: RAM 里已是有效 FIT 时保留, 无预读时清零, 由 bootweb
	 * 自己读。FIT 头为 big-endian (0xd00dfeed)。 */
	if (from_web || be32_r((const void *)FIT_LOAD_ADDR) != FDT_MAGIC) {
		/* 恢复台退出(可能刚刷写过)一律重新加载当前内核, 避免用旧 RAM
		 * 内容; 正常路径非 FIT 时清零后由下面重新读取。 */
		mmio_w32(FIT_LOAD_ADDR, 0U);
		dcache_clean_range((void *)FIT_LOAD_ADDR, 64U);
	}

	if (!from_web && st.mode == ZXBW_MODE_OEM_ONCE) {
		/* zmode=oem 一次性标志: 本次交回 U-Boot 走原厂引导。
		 * 若当前开启 o 链预读(env o 末尾仍有内核 bootm / 或由 BootWeb
		 * 直读)且本次开机 o 链预读的 RAM 为空(env 刚写入未生效/写入
		 * 失败), BootWeb 先按预读法把 kernel1 裸 FIT 读入 0x88000000
		 * 再交回, 保证 bootm 有内核可接; 读不到就清空交回原厂。 */
		if (read_mode == ZXBW_READ_PRE && kernel1_fit_header_ok() &&
		    be32_r((const void *)FIT_LOAD_ADDR) != FDT_MAGIC) {
			uint32_t fit_sz = 0;
			if (kernel1_load_fit_to_ram(FIT_LOAD_ADDR, &fit_sz) == 0) {
				bprintf("[BootWeb] custom o-chain: bootweb preloaded kernel %u bytes before handover\n",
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

		/* 自定义 o 链快速交回 (仅独立 kernel 分区裸 FIT):
		 *  READ_PRE : 启动 BootWeb 前 o 链已预读内核, RAM 中已是 FIT +
		 *             env `o` 与选项一致 -> 交回 o 链末尾 bootm 或直接 bootm;
		 *  READ_POST: 开机执行的 o 脚本就是 post 模板, BootWeb 交回后
		 *             由 o 链 `nand read 内核分区; bootm` 读取并引导 ->
		 *             BootWeb 不读内核, 直接交回。
		 * env 未生效/RAM 非 FIT 时落到下面 recipe 分支由 BootWeb 读内核。 */
		if (!from_web && st.recipe_magic == ZXBW_RECIPE_MAGIC &&
		    st.kern_read_mode == ZXBW_KREAD_RAW_FIT &&
		    kernel1_fit_header_ok()) {
			if (read_mode == ZXBW_READ_PRE &&
			    uboot_env_ochain_ok(read_mode, web_bootm) &&
			    be32_r((const void *)FIT_LOAD_ADDR) == FDT_MAGIC) {
				if (!web_bootm) {
					bprintf("[BootWeb] pre-read FIT -> o chain\n");
					led_set(GPIO_LED_POWER, 1);
					led_set(GPIO_LED_PON, 1);
					return 0;
				}
				{
					static char bmsg[200];
					uint32_t ram_sz = be32_r((const void *)(FIT_LOAD_ADDR + 4));

					if (ram_sz >= 64U && ram_sz <= FIT_MAX_SIZE &&
					    bootweb_boot_installed_fit(
						    (const uint8_t *)FIT_LOAD_ADDR,
						    ram_sz, bmsg, sizeof(bmsg)) == 0)
						return 0;
					bprintf("[BootWeb] preloaded FIT direct bootm rejected: %s\n",
						bmsg);
				}
			} else if (read_mode == ZXBW_READ_POST && o_bootm_snapshot &&
				   uboot_ochain_is(o_snap, ZXBW_READ_POST, 0) &&
				   uboot_env_ochain_ok(ZXBW_READ_POST, 0)) {
				bprintf("[BootWeb] post-read -> o chain\n");
				led_set(GPIO_LED_POWER, 1);
				led_set(GPIO_LED_PON, 1);
				return 0;
			}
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
				 * 例外: READ_POST 且来自恢复台 (from_web) 时, 尾部脚本可能
				 * 会用旧的 kstart/klen 再 nand read 覆盖刚读好的内核, 不交回,
				 * 直接 bootm BootWeb 刚按最新 recipe 读入的内核。 */
				if (o_bootm_snapshot &&
				    !(read_mode == ZXBW_READ_POST && from_web)) {
					bprintf("[BootWeb] o-chain bootm next -> hand over\n");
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
