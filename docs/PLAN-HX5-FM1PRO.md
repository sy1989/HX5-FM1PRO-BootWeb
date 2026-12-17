# HX5-FM1Pro bootweb 规划（v2，替换上一版）

> 上一版基于「本地代码库是 SG350H 派生版」的假设已作废。当前工作区已用参考仓库重建，HX5 支持已在代码中，工作重心改为验证、补强和文档化。

> **注（2026-12-17）**：本文是早期规划快照，下文中的 HEAD、`zxbw_state`（mtd6）、`bootcmd_orig`、`saveenv`/`.flags` 护栏、bootweb 写 mtd6 等描述均为**当时的规划/假设**，后续方案已演进——现网方案为 bootzpon 字符串槽劫持 + env `o` 引导链、`zxbw_state` 整体删除（`kstart/klen/kmode` 进 env）、bootweb 写入 mtd1 blk14–19、内核加载点 `0x88000000`（上限 48 MiB）、分区布局按 `vid` 识别并可网页手动切换。当前权威方案见 `docs/BOOTZPON-HOOK-PLAN.md`、`docs/BOOT-FLOW-AND-SCOPE.md` 与 `README.md`。

## 当前基线（已核实）

- 仓库：`D:/work/7615/hx5-fm1pro-bootweb`
- `origin` = `https://github.com/sy1989/HX5-FM1PRO-BootWeb.git`
- `upstream` = `https://github.com/czghzh/ZTE-BootWeb.git`
- `HEAD = origin/main = upstream/main = 9721f9c`，工作区干净。
- HX5 支持已合入：
  - `2ecf54c`：加入 ZX279132 / G7615 支持与刷机工具自动识别。
  - `bc31375`：加入 HX5-FM1Pro 识别、`bootweb-g7615.uImage` 选择、HX5 原厂 bootcmd 回退串、Windows 工具界面。
  - `9721f9c`：术语中性化与 UI 截图更新。
- 原 SG350H 代码库改放到 `D:/work/sg350h/sg350h-bootweb`，HEAD `e5a3190`（0.2.4 后续），只作为**特性 donor**，不再作为主线基线。

## 结论

HX5 的硬件层不需要再从 SG350H 移植：当前仓库已有裸机 SPI-NAND、ZX279132 PP/IDM/PPU/SMAC/MDIO 网络、3 秒按键、env 护栏、`zxbw_state`、UBI 重建、FIT-FDT 修补、自升级和 Windows/Linux 安装器。

现在要做的是：**先把已有 HX5 代码在真机上验证清楚，再决定是否从 SG350H donor 引入增强特性**。不要重复实现已经存在的东西。

## 现状要点与潜在缺口

- 型号识别：
  - 设备侧 `hw_is_hx5_fm1pro()` 依次查 kernel1 产品串（`"HX5"` / `"G761"`）、`zxbw_state` board flag（`0x40` = HX5）、U-Boot env 里的 `vid=155`，都没有就按 G7615 处理。
  - 安装器 `install_from_telnet.py` 用 `uname -n; cat /proc/cmdline; cat /proc/mtd` 的结果判断 HX5，依赖 `"HX5"` 或 `vid=155` 出现在这些输出里。
  - 这一点必须在真机上确认；若识别不到 HX5，镜像仍然是同一个 `bootweb-g7615.uImage`，但 banner、SN 和原厂 bootcmd 回退串会走 G7615 分支。
- 分区覆盖：
  - 本地 HX5 `proc_mtd.txt` 有 `mtd1..mtd13`（含 `rootfs1`/`rootfs2`）。
  - 代码里 `g_mtd_table_g7615[11]` 只列出 `mtd1..mtd11`，网页「全部分区备份」也只覆盖这 11 个。需确认 `mtd12/mtd13` 是设计上不暴露，还是应该补上。
- 原厂 bootcmd 回退串（`ubi_flash.c`）：
  - HX5 分支写死了 `root=/dev/mtdblock12 ... jffs2 ... vid=155 ... bootm 0x88000240#conf@132SG`。恢复原厂/卸载前必须与真机 env 原文逐字核对。
- 构建链：
  - `bootweb/Makefile` 先找 `aarch64-linux-gnu-gcc`，找不到时回退到原作者硬编码的 `/home/wen/WorkBuddy/openwrt/...` staging 路径。本机需要显式设置交叉编译器，否则会找不到工具链。

## 阶段计划

### P0 基线与事实核对（不写设备）

- 记录 HEAD、origin/upstream、所有备份的 SHA256。
- 用 `hx5-fm1pro原厂备份/` 的 dump 核对代码常量：
  - `/proc/mtd` 14 分区与 `hw.c` 的 11 项表；
  - `mtd7 kernel1` 头 `+0x180` 是否含 `"HX5"`；
  - `mtd1+0x280000` env 是否含 `vid=155` 及 `bootcmd_orig`；
  - `ubi_flash.c` 的 HX5 bootcmd 回退串是否与真机一致。
- 验收：形成 `docs/HX5-FACT-CHECKS.md` 或同等清单，指出所有不一致项。

### P1 构建链打通

- 在 WSL/Linux 安装 `build-essential python3 gcc-aarch64-linux-gnu gcc-mingw-w64-x86-64`。
- 显式指定交叉编译器，例如 `make dist CROSS_COMPILE=aarch64-linux-gnu-`，避免 Makefile 回退到原作者路径；必要时把 Makefile 改成标准 `CROSS_COMPILE` 优先。
- 校验 `dist/bootweb-g7615.uImage`：64 字节 uImage 头、头/数据 CRC32、load=entry=`0x8f000000`、体积 ≤ `0x40000`；同时校验 `zx_bootweb_ctl`、`zx_recv` 和 Windows 工具包。
- 验收：构建可复现，所有产物记录 SHA256。

### P2 真机只读验证（不写 flash）

- 先确认 telnet：`root/Zte521`，执行 `uname -n; cat /proc/cmdline; cat /proc/mtd`，看 HX5 识别输入是否真实存在。
- 接 TTL 进 U-Boot：`tftpboot 0x8f000000 bootweb-g7615.uImage` → `bootm 0x8f000000`。
- 检查串口 banner 是否为 `HX5-FM1Pro (256MB)`、NAND ID、链路状态、3 秒按键进入；浏览器打开 `http://192.168.1.1/`，测试一个分区备份下载。
- 若 banner 显示 G7615，回到 P0 修 `hw_is_hx5_fm1pro()` 的识别路径；修好前不要安装。
- 验收：**只读跑通页面**，不改 env、不写 mtd6。

### P3 完整备份与安全边界

- 用页面或系统把 `mtd1..mtd13` 做**带 OOB** 的完整备份；现有 `hx5-fm1pro原厂备份/` 只有 mtd1–mtd11 的 skip dump，缺 mtd12/mtd13 且不含 OOB，不能直接回写。
- 明确保护范围：`0x0..0x280000` u-boot 代码、`0x280000..0x300000` env（仅精确修改 bootcmd/flags）、`0x300000..0x1100000` others/tags/wlan/usercfg 只读备份、`kernel1 0x1700000..0x3f00000` 只读。
- 决策是否把 `mtd12/mtd13` 加进网页备份表；若加，改 `hw.c` 的 `g_mtd_table_g7615[]` 后重跑 P1–P2。
- 验收：备份可回读校验，保护范围逐项确认。

### P4 安装与回退演练

- 用 Windows 一键工具或 `install_from_telnet.py --host 192.168.1.1` 安装；核对 `zx_bootweb_ctl status` 显示 `boot_mode: bootweb` 和 `bootweb: installed (mtd6)`。
- 核对 env 的 `.flags=bootcmd:sr` 与 bootcmd 链；冷启动、热重启、按键进入、网页自升级、卸载回原厂各做一轮。
- 验收：安装可重复、可卸载、可回退；这一阶段结束才算「HX5 bootweb 可用」。

### P5 可选：从 SG350H donor 移植特性

donor 路径：`D:/work/sg350h/sg350h-bootweb`。**只移植通用机制，不移植 donor 的硬件细节（XPCS/PHY/GPIO/分区布局）。**

值得移植：

- host/native 测试框架与离线验证报告（`tests/`、`tools/verify.py` 的组织方式）；
- env 查看、CRC 显示与写入前确认页；
- 分阶段自检页与「验证清单」文档结构；
- fail-closed 写门禁的测试覆盖；
- 如确有需求，补单分区恢复覆盖到 `mtd12/mtd13`。

不要移植：

- SG350H 的 BTL/U-Boot 运行时 attach、函数偏移和指纹；
- `0x93000000` 加载地址、`others 0x4300000` 槽位、GPY211C PHY revive、Reset GPIO 映射；
- SG350H donor 的分区表和 layout。

每移植一项，都重跑 P2–P4。

### P6 交付

- 新增 `docs/INSTALL-HX5-FM1PRO.md` 和 `docs/HARDWARE-TESTS-AND-ROLLBACK.md`。
- 记录镜像 SHA256、备份清单、真机验证结论与已知限制。
- 可选：给 `bootweb-g7615.uImage` 增加 HX5 别名说明，避免用户误以为需要另一个镜像。

## 安全红线

- 没有完整带 OOB 备份前，不点「重建 UBI」、不写 kernel1 与参数区。
- **绝不写 BTL/u-boot 代码段**：Stage 2 NOP 补丁经真机证实会触发 `uE14` 验签失败并变砖（见 `docs/BRICK-RECOVERY.md`），`.flags=bootcmd:sr` 护栏也无效，均已废弃。`bootcmd` 会被原厂 `do_settings` 改回是已知限制，只在引导链层面规避，不改 U-Boot 代码。
- 恢复原厂/卸载前，逐字核对 HX5 bootcmd 回退串。
- 任何写路径先只读探测，校验 magic/CRC/长度，失败即停。

## 待确认

1. 是否有 HX5 真机 + TTL？telnet 能否开？
2. `mtd12/mtd13` 是否需要纳入网页备份与还原？
3. 本轮目标是「验证现有 HX5 支持」（P0–P4），还是同时要 SG350H 特性（P5）？

## P5 进展（2026-12-15）

- 用户确认：`mtd12/mtd13` 是内核挂载出来的，不纳入 bootweb 备份/还原；跳过 P0–P4；直接做 P5，且要求「整个页面按 SG350H 参考重做」。
- 已确定移植范围为「整套页面 + 接口适配」：搬入 SG350H 的 `web/index.html`、`web/app.css` 作为页面骨架，新增 HX5 版 `web/core.js`、`web/app.js`，接入当前仓库现有 API。
- 新增 `tools/page.py`（把 HTML/CSS/JS 折叠成单文档）与 `tools/mk_webinc.py`（生成 `bootweb/web.inc`），`bootweb/Makefile` 在编译前自动生成内联页，`eth_httpd.c` 改用生成的 `BOOTWEB_HTML`。
- 页面保留 SG350H 的侧边导航/卡片风格，但隐藏当前 HX5 后端不支持的整片写、内存引导、自检、bootcmd/env 编辑器；分区备份/还原、系统刷写、BootWeb 更新、原厂引导/卸载均接到 HX5 现有接口。
- 原厂分区表按真实 `/proc/mtd` 编号显示（mtd1 u-boot … mtd11 plugin_data），并注明 mtd12/mtd13 为内核挂载、不备份。
- 渲染验证：单文件页面 41,688 字节，内联脚本通过 `node --check`；尚未做真机与交叉编译验证（用户已跳过 P0–P4）。
