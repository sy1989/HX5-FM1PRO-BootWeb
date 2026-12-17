# HX5-FM1Pro mtd1 Stage 补丁分析记录

> ✅ **当前生效方案**：不 NOP 验签区代码，而是劫持 Stage 2 的 `bootzpon` 字符串槽（`run o;bootzpon`），引导链放 env `o`，详见 `docs/BOOTZPON-HOOK-PLAN.md`。旧的 `saveenv`→`run sv` 方案已废弃（见 `docs/SAVEENV-HOOK.md`）。本文保留的 NOP 与字符串分析仅作研究背景。

> ⚠️ **警示（2026-12-16 更新）**：本文的 Stage 2 NOP 补丁方案经真机证实**会触发 `uE14` 验签失败并变砖**（Stage 2 也在 RSA 验签覆盖范围内）。该方案**已从代码中彻底撤销，禁止实施**。救砖过程与根因见 `docs/BRICK-RECOVERY.md`。本文仅保留作为静态分析研究记录。
>
> **当前实现速查（2026-12-17 更新，以代码为准）**：第 5 节方案 B 示例中的 `0x8c000000` / `run bootcmd_orig` 为当时的原始记录。当前内核加载点 `FIT_LOAD_ADDR = 0x88000000`、上限 `FIT_MAX_SIZE = 48 MiB`，引导链在 env `o`、末尾 `bootm 0x88000000`，BootWeb 在 `bootzpon` 之前启动、主链无 `run bootcmd_orig`。权威说明见 `README.md` 与 `docs/BOOTZPON-HOOK-PLAN.md`。

> 日期：2026-12-15
> 状态：静态分析完成（方案已废弃，勿实施）。
> 分析样本：`hx5-fm1pro/mtd1_skip.bin`（HX5-FM1Pro 原厂 mtd1 dump）、`mtd1_stage2.bin`、`g7615-install-uboot-20261214`（M6.17-OPEN 安装器，991,224 B，SHA-256 `43c70f02b90fef147cc1d910771c6a7b99264c7f58e7103ffbca5bc3c4589aa8`）。

## 1. 背景

原厂 Stage 2 的 `do_settings` 每次启动都会把 env 里的 `bootcmd` 与内置模板做比较；不一致就 `setenv("bootcmd", 模板)` + `saveenv` 写回原厂。

此前尝试过用 `.flags=bootcmd:sr/sc` 保护 `bootcmd`，但 `.flags` 的保护效果受 env 条目顺序影响，而 U-Boot 任何一次 `saveenv` 都会按 key 字母序重排 env（`hexport_r()` + `qsort(cmpkey)`，`.` = 0x2E 最小），两次重启后仍可能被 `do_settings` 改回原厂。结论：靠 env/`.flags` 无法根治，需要在 Stage 2 层处理。

## 2. mtd1 布局（本 dump 实测）

| mtd1 偏移 | 内容 |
|---|---|
| `0x000000..0x020000` | Stage 1（`132s` 头 @0，+0x14 镜像长度 `0x14000`，代码约 `0x800..0x13000`）；**前 128 KiB** |
| `0x020000..` | Stage 2（`132s` 头 @`0x20000`，+0x14 = `0x7a000`，代码从 `0x20800` 到约 `0x9a800`） |
| `0x280000..0x2a0000` | 原厂 U-Boot env（128 KiB，CRC OK，21 项） |

- 以下 VA 换算按本 dump 的 Stage 2 加载映射：**VA = 文件偏移 + `0x87fdf800`**。
- 已知前提（用户确认）：mtd1 只校验前 128 KiB，`0x20000` 之后可改。
- 注意：M6 安装器只改 blk3 (`0x60000..0x80000`) / blk4 (`0x80000..0xa0000`)，没碰过 blk1 (`0x20000..0x40000`)；若要改 `0x26264` 需第一次在真机上确认 Stage 1 不会对 Stage 2 代码做额外校验（观察串口有无 verify/hash 报错）。

## 3. `do_settings` 关键地址

| 项 | 文件偏移 | VA | 说明 |
|---|---|---|---|
| `do_settings` 入口 | `0x25ec8` | `0x880056c8` | 函数主体至约 `0x5e00` |
| 调用点 | `0x24208` | `0x88003a08` | `bl do_settings`（位于 bootzpon 执行链） |
| `"bootcmd"` 字符串 | `0x69318` | `0x88048b18` | `getenv("bootcmd")` 用 |
| `getenv("bootcmd")` | `0x2623c` | `0x88005a3c` | `x20=0x88048000`，`add x0,x20,#0xb18` |
| 比较调用 | `0x26260` | `0x88005a60` | `bl 0x8803b8f0`（`strncmp(env bootcmd, 栈上模板, len)`） |
| 不一致分支 | `0x26264` | `0x88005a64` | `cbnz w0, 0x88005c54`，字节 `80 0f 00 35` |
| 一致后继 | `0x26268` | `0x88005a68` | `tbnz w21,#31,...`；`0x2626c cbnz x23, 0x88005c64` |
| 回写块 | `0x26454` | `0x88005c54` | `setenv("bootcmd", 模板)`（`0x5c5c bl 0x8801a018`） |
| `"saveenv"` 字符串 | `0x69e78` | `0x88049678` | 回写块随后 `run_command("saveenv", 0)` |
| `saveenv` 执行块 | `0x26464..0x26478` | `0x88005c64..0x88005c78` | 置 `x23=1`，`bl 0x880208c8`，再 `b 0x88005a70` |
| 汇合点 | `0x26270` | `0x88005a70` | 匹配/回写两条路径都从这里继续 bootargs 等逻辑 |
| 脏标志 `x23` | `0x25758` / `0x25d34` | `0x88005758` / `0x88005d34` | 函数开头若改过别的 env 置 1；匹配路径清 0 |

补充：

- `do_settings` 内共有 3 处 `setenv` 调用：`0x575c`（另一个变量）、`0x5c5c`（**bootcmd**）、`0x5ce4`（另一个变量）。**bootcmd 只有 `0x5c54` 这一条回写路径**。
- `bootcmd` 为空（`getenv` 返回 NULL）时，`0x26248 cbz x0, 0x88005c54` 也会走回写块；正常 env 里有 bootcmd，不影响。
- `0x2626c cbnz x23, 0x88005c64`：只有前面别的变量被改过才会再跑一次 `saveenv`，该分支**不会**执行 `setenv("bootcmd")`。

## 4. 方案 A（优先，最小改动）：NOP `0x26264`

把文件偏移 `0x26264` 的 4 字节从 `80 0f 00 35`（`cbnz w0, 0x88005c54`）改为 `1f 20 03 d5`（NOP）。

### 效果

| 情况 | 原逻辑 | NOP 后 |
|---|---|---|
| `bootcmd` 与模板一致（w0=0） | 落到 `0x5a68` | 不变 |
| `bootcmd` 与模板不一致（w0!=0） | 跳 `0x5c54`：`setenv bootcmd 模板` + `saveenv` | 不跳，直接落到 `0x5a68`，按一致路径继续 |

- `w0` 非零在 `0x5a68` 之后不再被使用（`0x5a70` 会重设 `x19`），无副作用。
- 若函数开头别的变量被改过（`x23=1`），`0x2626c` 会跳到 `0x5c64` 执行一次 `saveenv`；保存的是当前 env（含我们写入的 bootcmd），不会改 bootcmd 内容。
- 函数返回后，调用方照常 `getenv("bootcmd") → run_command(bootcmd)`，执行我们写入的 BootWeb 链。
- 不再依赖 `.flags` 顺序；即使 `saveenv` 把 env 重排也不影响 bootcmd。
- 不需要改 `bootzpon` 字符串、不需要 env 注入 `o=...`、不需要修 `cmd_tbl`/Rela。

### 写入注意

- NOP 需要把 bit 从 0 置 1（`0x35000f80 → 0xd503201f`），NAND 不能只做 1→0 编程；需按擦除块处理：读 `0x20000..0x40000` 整块 128 KiB，验原始 4 字节为 `80 0f 00 35`，改 4 字节，擦除该块，写回。
- 待真机验证 Stage 1 是否放行 Stage 2 该区域改动。

## 5. 方案 B（备选/参考）：`bootzpon` 字符串劫持 + env `o=` 链

来自 M6.17-OPEN 安装器（`g7615-install-uboot-20261214`）的思路，适用于不改 Stage 2 代码或兼容其他版本。

关键数据（本 dump）：

- `bootzpon` 字符串区域：文件 `0x69360` / VA `0x88048b60`：
  - `0x69360..0x6936f`：16 字节，`"bootzpon\0"` + 7 个 `0x00`（name + 对齐填充）
  - `0x69370`：usage 字符串 `"Boot zte pon img from flash device\0"`（VA `0x88048b70`）
  - `0x69398`：help 字符串 `"bootzpon [debug] - Load image(s) ..."`（VA `0x88048b98`）
- Stage 2 调用点：文件 `0x31f24` / VA `0x88011724`，`adrp x0, 0x88048000; add x0, x0, #0xb60` → `x0=0x88048b60`，随后以 `x0`、`w1=0` 调用 `run_command`（即 `run_command("bootzpon", 0)`）。
- 原地改写：前 16 字节替换为 `run o;bootzpon\0\0`（14 字符 + 2 NUL = 16 字节，刚好放满；`0x69370` usage 不动；安装器 24 字节搜索模式 `"bootzpon\0*8Boot zte"` 的后 8 字节只是匹配锚点）。
- `cmd_tbl` 条目：文件 `0x8fd30` / VA `0x8806f530`：
  - `+0x00` name = `0x88048b60`
  - `+0x08` maxargs/repeatable = `2`
  - `+0x10` cmd = `0x88003b18`
  - `+0x18` usage = `0x88048b70`
  - `+0x20` help = `0x88048b98`
- 关联指针/重定位数据：文件 `0x97c70` 起有 `3×u64` 条目 `{0x88048b60, 0x8806f540, 0x403}` 等（安装器会定位并修补 `ADRP`、`cmd_tbl`、`Rela` 三处，日志 `[S2] bootzpon @... | ADRP @... | cmd_tbl @... | Rela @...`）。
- 两种落点：
  1. 照安装器：原地写 16 字节，为 `bootzpon` 命令名在空闲处复制一份 `"bootzpon\0"`，改 `cmd_tbl.name` 指针及 Rela。
  2. 自选：保留 `0x69360` 原串不动，把 `run o;bootzpon\0\0` 放到 Stage 2 空闲区，只改调用点 `0x31f24` 的 ADRP+ADD 目标；零表修补，但需找 16 字节安全空闲区。
- env 需注入（安装器值，供参考）：
  - `m6_ra/m6_rb/m6_v/m6_l/m6_go/m6_a/m6_b`，`o=run m6_a; run m6_b` 等；
  - 对 BootWeb 可直接把 `o=` 设成 BootWeb 引导链（`nand read` + `bootm` 到 `0x8e000000`），失败时 `;bootzpon` 继续走原厂。
- 命令字符串空间：`run o;bootzpon` 14 字节 + NUL 在 16 字节槽内放得下；`run_command` 的命令行缓冲对 14 字节无压力。
- 语义：`;` 分隔的命令逐条执行，某条失败不会阻断后面的 `bootzpon`（只有 `&&` 才短路），`o` 未定义/失败都能回落到原厂 bootzpon。

## 6. 其他备注

- `run_command("bootzpon", 0)` 是 Stage 2 代码里一条普通调用，`run o;bootzpon` 不是额外函数；不需要在 Stage 2 里找空间塞新代码。
- BootWeb 引导链（`bootweb/ctl/zx_bootweb_ctl.c` 约 262/298 行）示例：`mw.l 0x8c000000 0; nand read 0x8e000000 0x1100000 0x40000; bootm 0x8e000000; setenv bootargs; bootm 0x8c000000; run bootcmd_orig`；BootWeb uImage 为 standalone，load/entry=`0x8f000000`、`ih_size=0x1a230`、128 KiB pad 到 `0x20000`。
- `middle` 分区偏移 `0x1100000/0x600000`（旧 F7610 布局的 `middleware 0x580000/0x100000` 已随 ZX279131 支持移除）；改 BootWeb 位置（如 +1 MiB）需同步改 ctl 写入与 BootWeb 自身查找逻辑，当前未采用。

## 7. 下一步

1. 真机验证方案 A：只写 `0x26264` 4 字节 NOP（擦除块 `0x20000..0x40000` 读改写），保留现有 bootcmd BootWeb 链，观察跨重启（含 2 次以上）是否稳定不再回原厂、串口无校验报错。
2. 若方案 A 通过：把 patch 集成进 `bootweb/ctl/zx_bootweb_ctl.c` 的安装/更新流程（写前校验原字节、失败回滚/提示），重新编译 ctl、exe，打包 dist。
3. 若方案 A 被 Stage 1 校验拦截：转方案 B（`bootzpon` 字符串劫持 + `o=` 链）。
