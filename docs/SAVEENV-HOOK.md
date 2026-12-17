# saveenv → run sv 钩子（❌ 已废弃，请勿实施）

> **本方案已废弃，被 `docs/BOOTZPON-HOOK-PLAN.md` 的 bootzpon 字符串槽劫持取代。**
> 废弃原因：`saveenv` 改写字符串在部分真机（uE14）上导致变砖；且 `do_settings()` 是 `bootzpon` 的下游，
> 劫持更上游的 `bootzpon`（`run o;bootzpon`）更彻底——引导链放进 env `o`，`do_settings()` 永远碰不到，
> `bootcmd` 保持原厂，卸载也不再需要恢复 `saveenv`。
> 本文仅作历史记录保留。当前代码中的 `bootzpon-hook` 命令、`o`/`kstart`/`klen`/`kmode` env 变量均属于新方案。
>
> **当前实现速查（2026-12-17 更新，以代码为准）**：下文示例中的 `0x8c000000` 与 `run bootcmd_orig` 均为已废弃方案的原始记录，勿照抄。当前内核加载点为 `FIT_LOAD_ADDR = 0x88000000`、上限 `FIT_MAX_SIZE = 48 MiB`；引导链在 env `o`（`mw.l 0x88000000 0; nand read 0x88000000 $(kstart) $(klen); ...; bootm 0x8e000000; setenv bootargs; bootm 0x88000000`），BootWeb 在 `bootzpon` 之前启动、主链无 `run bootcmd_orig`。分区布局按 `vid` 自动识别、可在网页右上角手动切换。权威说明见 `README.md` 与 `docs/BOOTZPON-HOOK-PLAN.md`。

> 日期：2026-12-16
> 状态：**已废弃**（原实现已从 `bootweb/ctl/zx_bootweb_ctl.c` 与 `bootweb/hw.c` 移除）。
> 当前生效方案见 `docs/BOOTZPON-HOOK-PLAN.md`；废弃的 Stage 2 NOP 见 `docs/STAGE2-PATCH-NOTES.md`，砖化复盘见 `docs/BRICK-RECOVERY.md`。
> 原厂 Stage 2 `bootzpon` 预读 `kernel1` 的启动流程与本方案适用边界见 `docs/BOOT-FLOW-AND-SCOPE.md`。

## 1. 问题

原厂 Stage 2 的 `do_settings()` 每次启动把 env 的 `bootcmd` 与内置模板比较，不一致就：

```c
setenv("bootcmd", 模板);
run_command("saveenv", 0);
```

导致 BootWeb 写入的引导链两次重启后被改回原厂。`.flags` 护栏无效（saveenv 按 key 重排）；NOP `0x26264` 会砖（Stage 2 也在 RSA 验签区）。

## 2. 方案

不改验签区代码，只改一个**字符串常量**：

- mtd1 `0x69e78`（HX5/G7615 dump 实测，VA `0x88049678`）：

```text
"saveenv\0"        →  "run sv\0\0"
73 61 76 65 65 6e 76 00  →  72 75 6e 20 73 76 00 00
```

这块位于 Stage 2 第二个 128 KiB 区（mtd1 block 3，`0x60000..0x7ffff`），和 M6 安装器改 `bootzpon` 的块同类；**不在**触发 `uE14` 的验签前缀内。

env 里增加一个普通变量 `sv`，**其内容必须与 bootcmd 完全一致**（否则 do_settings 触发时会用旧 sv 覆盖回来）。初装写入的 bootcmd / sv 不含 `bootm 0x8c000000`：初装时原厂系统仍在，BootWeb 没有加载任何待引导镜像到 `0x8c000000`（或已清零），`bootm 0x8c000000` 对空镜像执行会出问题、走不到末尾的 `run bootcmd_orig`；原厂系统由 `run bootcmd_orig` 使用 Stage 2 预先读入 `0x88000240` 的原厂 FIT 引导。链保留 `bootm 0x8e000000` 启动 BootWeb（恢复台/刷机入口），BootWeb 返回后直接 `run bootcmd_orig` 回原厂：

```text
bootcmd=mw.l 0x8c000000 0; nand read 0x8e000000 0x1100000 0x40000; bootm 0x8e000000; setenv bootargs; run bootcmd_orig
sv=setenv bootcmd 'mw.l 0x8c000000 0; nand read 0x8e000000 0x1100000 0x40000; bootm 0x8e000000; setenv bootargs; run bootcmd_orig'
```

（旧 F7610 分支曾用 `0x580000` 版本，已随 ZX279131 支持移除；G7615 由 `cfg->bootcmd_val` 自动生成。通过网页刷好系统后，设备侧切到标准链/委托链时会重新生成含 `bootm 0x8c000000` 的 bootcmd（供 BootWeb 读入的 OpenWrt / 内核 FIT 引导）并同步 sv；委托链在 `bootm 0x8e000000` 前已整区读出内核，`bootm 0x8c000000` 同样有效。）

## 3. 效果

1. `do_settings()` 发现 bootcmd 不匹配，`setenv("bootcmd", 模板)` 改内存；
2. 原本的 `run_command("saveenv",0)` 现在是 `run sv`；
3. `sv` 执行 `setenv bootcmd '<BootWeb 链>'`，把内存里的 bootcmd 改回来；
4. **不写 flash**，env 区保持安装器写入的 BootWeb 链；
5. 调用方 `getenv("bootcmd")` 拿到 BootWeb 链，本次启动生效；下次启动重复同样过程。

## 4. 安全设计（ctl 实现）

- **模式搜索**：不硬编码偏移，按 `"saveenv\0"` + 后续 22 字节 `"lseek=0x%lx\n\0\0\0\0U-Boot"` 唯一定位；多个匹配即拒绝写入。
- **地址门禁**：补丁点必须 ≥ `0x60000`，整块落在 `[0x60000, env_off)`，Stage 1 与验签前缀绝不擦写。
- **读改写**：整块 128 KiB 读出 → 改 8 字节 → 校验上下文 → 擦除 → 写入 → 回读 → 校验除 8 字节外逐字节一致；失败自动回滚原块。
- **CRC 保护**：安装的 code 区 CRC 用 `code_crc_ex()` 把补丁 8 字节归一化后再算，因此打补丁不会被误判为篡改；其余字节任何变化仍会中止安装。
- **sv 始终与 bootcmd 一致**：saveenv 被劫持成 `run sv` 后，真正决定每次启动 bootcmd 的是 sv 而非 bootcmd 字段本身。因此所有仍在用 BootWeb 的写 bootcmd 路径都同步 sv：ctl 安装（`update_env_block`）、ctl 手动 `env set bootcmd`、网页 bootcmd 编辑器（`zxbw_env_set`）、设备侧标准链/委托链切换（`env_ensure_order_kv`）。网页「整区文本导入」是例外——它不做自动同步，UI 已提示用户手填 sv。
- **卸载时可选恢复 saveenv**：网页恢复台「卸载 BootWeb 并恢复原厂引导」旁有勾选框「卸载时同时恢复原厂 saveenv」（默认勾选）。勾选时先执行 `bk_saveenv_hook(2)` 还原原厂 `saveenv`（已是原厂则跳过；**失败不阻塞卸载**——仅提示补丁仍保留，随后继续还原 env，因 env 中已无 `sv` 且 `bootcmd` 为原厂模板，不影响启动），再还原原厂 env；取消勾选则保留 `run sv` 补丁，仅还原 env。卸载**不擦除 mtd6**（原厂 bootcmd 恢复后不会再从 mtd6 启动；一般用户已自行还原/清空 mtd6，且它通常是空的）。API：`POST /api/restore_oem_boot?restore_saveenv=1|0`（不带查询默认 1）。恢复 saveenv 后 BootWeb 即无法使用，因此网页不提供独立的补丁/恢复按钮（刷机工具仍保留检测/打补丁/撤销）。卸载后 bootcmd 已是原厂模板，`do_settings()` 比对一致不会触发；即便触发，`run sv` 遇到不存在的变量也无害（bootcmd 保持 do_settings 刚设的原厂模板）。若保留 BootWeb 链的旧 sv 反而会在 hook 存在时把 BootWeb 链写回来。
- `.flags` 已彻底移除，不再生成、不再作为护栏。

## 5. 命令

```text
zx_bootweb_ctl saveenv-hook check     # 只读探测补丁状态
zx_bootweb_ctl saveenv-hook apply     # 应用补丁（安装时自动执行）
zx_bootweb_ctl saveenv-hook revert    # 还原原厂字符串
zx_bootweb_ctl status                 # 输出 saveenv_hook: applied/original/not-applicable
```

## 6. 串口 U-Boot 下的保存

`saveenv` 命令名已被占用为 `run sv`，直接敲 `saveenv` 会报未知命令。需要保存时用：

```text
env save
```

`env save` 是 `env` 命令的 `save` 子命令，处理函数与 `saveenv` 相同（`0x88019aa0`），不受字符串替换影响。

## 7. 在刷机工具里检测 / 打补丁 / 撤销

Windows / Linux 刷机工具提供三个独立入口，**只改这 8 字节字符串，不动 bootcmd / sv env、不擦分区、不重启**：

| 功能 | Windows GUI | 一键刷机.bat / PowerShell | Linux CLI |
|---|---|---|---|
| 检测补丁状态 | 「检测补丁状态」 | `[4]` | `./flasher-linux-cli check-hook [host] [port]` |
| 单独打入补丁 | 「单独打补丁」 | `[5]` | `./flasher-linux-cli apply-hook` |
| 撤销补丁 | 「撤销补丁」 | `[6]` | `./flasher-linux-cli revert-hook` |

流程：Telnet 登录 → MTD 分区表安全校验 → 推送 `zx_recv` + `zx_bootweb_ctl` → `saveenv-hook check`（读当前状态）→ 视情况执行 `apply`/`revert` → 再次 `check` 回读验证 → 清理临时文件。`check` 只读不写；目标状态已满足时直接返回不写 flash；`not-applicable` 机型直接返回。

底层共用 `flasher_saveenv_hook()`（`windows-flasher/flasher_core.c`），它调用 ctl 的 `saveenv-hook {check|apply|revert}`；写操作自带地址门禁、上下文校验、失败回滚。

三个操作都需在**原厂系统 / OpenWrt** 的 Telnet 下执行；设备停在 BootWeb 控制台时工具会拒绝并提示先重启进原厂系统。

### 刷机时选择是否打补丁

- Windows GUI：勾选框「刷入时打入 saveenv 补丁」（默认勾选），确认框会显示本次是否打补丁。
- 一键刷机.bat / PowerShell：刷机前会问「是否打入 saveenv 补丁以保持引导跨重启？(Y/n，默认 Y)」。
- Linux CLI：`install` 默认打补丁；加 `--no-hook` 则不打。
- ctl 层：`zx_bootweb_ctl install <img> [--no-hook]`。

不打补丁时 `do_settings()` 会在下次启动把 bootcmd 恢复成原厂模板并真正 `saveenv`，BootWeb 引导会失效——仅用于排障或交还设备前不想要钩子的场景。

注意：撤销/不打补丁只恢复原厂保存动作，flash 里的 `bootcmd` / `sv` 未清；网页恢复台「卸载 BootWeb 并恢复原厂引导」会自动执行恢复原厂 saveenv + 还原原厂 env（不擦除 mtd6）。

## 8. 待验证 / 风险

- 真机验证：冷启动、重启 2 次以上确认 bootcmd 不再回写；串口无验错。
- 若某机型 U-Boot 构建中 `"saveenv"` 字符串上下文不同，`ctl` 返回 `not-applicable`，安装仍继续但 bootcmd 可能回写；`status` 会显示。
- 补丁块必须非坏块；坏块时拒绝并报错。
