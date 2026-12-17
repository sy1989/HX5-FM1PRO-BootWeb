# 原厂 Stage 2 启动链与本方案的适用边界

> 日期：2026-12-16
> 分析样本：G7615 / HX5-FM1Pro `mtd1` 原厂 dump（3 MiB，Stage 2 映射基址 `VA = 文件偏移 + 0x87fdf800`）。
> 结论适用于当前 BootWeb 方案：**保留原厂 Stage 2，只劫持 bootzpon 字符串槽（`run o;bootzpon`）+ 引导链放 env `o`**。旧 saveenv→run sv 方案已废弃，详见 `docs/BOOTZPON-HOOK-PLAN.md`。

## 1. 原厂开机做了什么

原厂 Stage 2 开机入口**不是**直接解析 `bootcmd`，而是先执行 `bootzpon` 命令；`bootzpon` 在内部完成 kernel1 的读取/解析/解密，再运行 `do_settings` 与 `bootcmd`：

```text
Stage 2 主流程
  └─ run_command("bootzpon", 0)             调用点 VA 0x88011724
       └─ bootzpon 命令处理函数 0x88003b18   cmd_tbl @0x8806f530
            └─ 0x88003a28
                 ├─ 0x880039c8
                 │    ├─ 0x88005170          读 flash（失败日志 "Erro: do_search failed"）
                 │    ├─ 0x880053f0          装载/解析 kernel 到 0x88000000，
                 │    │                      必要时 0x88005068 解密（"decry kernel..."）
                 │    └─ 0x880056c8          do_settings（解析 flash patch / 对账 env）
                 ├─ getenv("bootcmd")        字符串 @0x88048b18
                 └─ run_command(bootcmd)     0x880208c8
                      └─ bootm 0x88000240#conf@132SG
```

- `bootm 0x88000240#conf@132SG` 只是启动**已经放到 `0x88000000`** 的 FIT（FIT 偏移 `+0x240`），它本身不读 `kernel1` 分区。
- `0x880039c8` 任一环节返回负值，`0x88003a28` 直接返回 `1`（**不会 `getenv("bootcmd")`、不会执行 `bootcmd`**）；`bootzpon` 重试一次后仍失败则串口打印 `Failture: boot kernel` 并返回 `1`，外层（`0x880113d8 → 0x880209a8 → 0x88020810`）进入控制台循环，**不会补跑 bootcmd**。
- 单独在串口执行 `run bootcmd` / `bootm 0x88000240...` 而没有先经过 `bootzpon`，`0x88000000` 中没有预装镜像，无法启动。

## 2. 原厂预读认的格式

`kernel1`（mtd7）不是“裸 FIT 随便放”。原厂 dump 实测：

| 偏移 | 内容 |
|---|---|
| `0x00` | `0x99999999` 魔数 1 |
| `0x04` | `0x44444444` 魔数 2 |
| `0x08` | `0x55555555` 魔数 3 |
| `0x0C` | `0xAAAAAAAA` 魔数 4 |
| `0x10` | 扩展头偏移 `0x100`（扩展头实际在 `0x114`） |
| `0x114+0x14` | 版本串（如 `V2.0.0P1N53` / `V2.0.6P1N2`） |
| `0x148` | 镜像长度（G7615 `0x022bfdc0`，HX5 `0x026bfdc0`） |
| `0x14C` | FIT 偏移 `0x240` |
| `0x240` | FIT 魔数（小端 `0xedfe0dd0`） |

`0x880053f0` 在 `0x8800567c` 检查 `0x88000000 + 偏移` 处是否 FIT 魔数：命中则跳过解密；否则调用 `0x88005068` 解密后再继续。

## 3. `bootzpon` 的返回值与失败分支（是否可能忽略错误继续）

各层返回码：

| 函数 | 返回值 |
|---|---|
| `0x880039c8`（预读总入口） | 仅 `0` / `-1`（`0x880056c8` `do_settings` 的返回值被忽略） |
| `0x88005170`（封装 `S[0]` 头搜索） | 仅 `0` / `-1`（`S[0]` `<0` 才 `-1`） |
| `0x880053f0`（选槽/读入/校验/解密） | 成功返回候选下标 `0/1`（非负），失败 `-1` |
| `0x88003a28`（预读 → do_settings → bootcmd） | 仅 `0` / `1` |
| `bootzpon` 命令处理函数 `0x88003b18` | 仅 `0` / `1` |

**确定失败、没有忽略路径（硬失败）**

- 初始头搜索 `S[0] = 0x88006268`（经 `0x88005170`）：按 `0x20000` 步进扫描，只校验 4 个 ZTE 魔数 + 头 CRC（`S[2] = 0x880064a8`）；候选上下文 56 字节最多容纳 2 个槽。**一个合法头都没找到就返回 `-1`**，`0x88003a28` 返回 `1`，`bootcmd` 不执行。
- 因此 `kernel1` 被擦除/全 FF/全 0、写入裸 FIT（`d0 0d fe ed` 开头）或第三方镜像、ZTE 头魔数或头 CRC 损坏 → **一定失败**，连 BootWeb 也拉不起来。

**存在“忽略错误继续”的软分支（都在 `0x880053f0` 内）**

只要已找到至少一个带合法 ZTE 头和头 CRC 的候选，后续可能出现：

1. **读失败 fail-open**：`0x88005484` / `0x880055bc` 两处 `0x88025050` 分区读返回非 0 时，直接跳到 `0x880055c0` 收尾并返回候选下标 `w19`（非负），**跳过 `S[4]` 的整镜像校验**；结果 `0x880039c8` 返回 `0`，`do_settings` + `bootcmd` 照常执行。此时 `0x88000000` 里可能没有有效原厂内核，但 BootWeb 链仍会被拉起（BootWeb 自己从 UBI 读 OpenWrt 不受影响）。
2. **双候选回退**：`ctx[0] == 2` 时，`S[4]` 校验失败、`0x88004410` 返回 `-1`（`GetRootfsOffset failed!`）或 `S[5]`（`0x880060f0`，FIT CRC + RSA）失败，会切换另一个候选重试；两个都失败才返回 `-1`。只有一个候选时这些失败都是硬失败。
3. **`ext+0x40 == 0` 跳过单独的 RSA 校验路径**：仅检查 `+0x240` 处 FIT 魔数，不像 FIT 就调用 `0x88005068` 解密后收尾。
4. 其它分支（`0x88002c28 == 0` 时 `downver version` → `reset`、`bootzpon debug`、`0x12345678`/`tempthreshold` 等待）最终都仍经过 `0x88003a28` 的预读门禁，没有任何分支绕过 `0x880039c8`。

**结论**：预读门禁前置于 `bootcmd`，且运行在 `mtd1` 原厂 Stage 2 内部。若想绕开或不受 `bootzpon` 约束，只有把代码放到它**之前**运行（例如替换 `mtd1` 的第三方 U-Boot），这也正是本方案把代码挂到 `bootzpon` 之上（`run o;bootzpon`）、只在 blk3/blk4 改 bootzpon 字符串槽与指针、并把 `kernel1` 列为只读保护区的原因。

## 4. 当前方案的适用范围

**适用（原厂 Stage 2 + kernel1 共存路线）**

- `mtd1` 原厂 Stage 2（含 `bootzpon`、env 区）保留，只改 blk3 的 `bootzpon` 16 字节字符串槽 + blk4 的两处 u64 指针（按机型实测偏移）；
- `mtd7 kernel1` **原样保留**，保持原厂 ZTE 容器格式与 `+0x240` FIT；
- 分区布局继续遵循原厂 mtd 表：BootWeb 在 `mtd1` 的 blk14–19（首个好块），OpenWrt 统一 UBI 从 `mtd8` 起；
- OpenWrt 内核放在 BootWeb 支持的 UBI kernel 卷（或委托链已预先读入内存的内核），由 BootWeb 自己读取后交 `bootm 0x88000000` 引导（内核加载点 `FIT_LOAD_ADDR = 0x88000000`，上限 `FIT_MAX_SIZE = 48 MiB`，即 `0x03000000`；详见 `README.md` 内存表）；
- 原厂后端分区（如 mtd9 ~ mtd11）被 UBI 覆盖时，BootWeb 启动 OpenWrt 不受影响；但此时原厂系统不完整，要回原厂必须先刷回原厂分区备份。

**不适用 / 不支持**

- 替换 `mtd1` 的第三方 U-Boot（例如 Syzygy 方案：自建双槽 U-Boot、`bootmeta`、`kernel` 分区 `0xd00000`、Web 恢复中心）——它不从原厂 `bootzpon` 启动，属于另一套布局，代价是抛弃原厂引导与原厂分区布局；
- 擦除/覆盖 `mtd7 kernel1`，或把裸 FIT / 第三方内核直接写进 `kernel1`：`bootzpon` 预读失败 -> `bootcmd` 不执行，BootWeb 也起不来；
- 任意重分区 / 修改引导加载地址的固件布局；
- 期望卸载 BootWeb 时自动还原已被覆盖的原厂后端分区（卸载只还原原厂 env 并可选撤销 bootzpon 劫持，**不擦除 mtd6**）。

## 5. 今天 BootWeb 侧的最终行为（与代码一致）

- 初装 env `o` 链：`nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000`（**只启 bootweb，不读/启 kernel**）；bootweb 镜像写 mtd1 blk14–19 首个好块，从固定起点 blk14 `0x1c0000` 按好块紧凑写入，`nand_read_skip_bad` 读写两侧对称跳坏块，无需 boff 变量。
- 网页刷好 OpenWrt 后，bootweb 按内核类型补全 `o`：rawfit 加 `mw.l 0x88000000 0; nand read 0x88000000 $(kstart) $(klen)`，末尾 `bootm 0x88000000`；ubi 则由 bootweb 自己读内核交回。同时写 `kstart`/`klen`/`kmode` 到 env（env 自带 CRC）。
- `bootcmd` 全程保持原厂值，不写 `sv`；`do_settings()` 即使回写 bootcmd 也不影响 `o` 引导链。BootWeb 在 `bootzpon` **之前**（`run o;bootzpon`）启动，主引导链里没有 `run bootcmd_orig`；交回内核由 `o` 链末尾的 `bootm 0x88000000` 接手。
- 分区布局按 env `vid` + kernel 产品串自动识别（`155`=HX5 / `91`=电信 / `141`=移动标准或联通：再读 kernel1/kernel2 ZTE 头 +0x180 产品串，`ZXHN G7610`=联通 48M 布局、`ZXHN G761x`=标准 40M；产品串 G7610 为 ZTE 通用代号非机型名）。电信版 kernel1=mtd9、kernel2=mtd10 且 mtd 号序≠地址序；联通版 kernel1=mtd7 48M、kernel2=mtd8 48M、framework/framework1=mtd9/10 各16M、plugin_data=mtd11 104M，mtd 号序=地址序；卡片按物理地址升序显示；刷第三方后识别不到时可在「分区刷写」页右上角手动切换 自动/标准/电信/联通（仅本次运行有效）。
- 网页已移除「引导进入原厂系统（保留 BootWeb）」按钮及 `/api/boot_oem` 路由；侧栏「启动已安装系统」走 `/api/reboot`。
- 卸载「卸载 BootWeb 并恢复原厂引导」：
  - 先校验原厂 `kernel1` 头有效；
  - 勾选框「卸载时同时还原 bootzpon 劫持」（默认勾选）决定是否执行 `bk_bootzpon_hook(2)`；失败不阻塞卸载；
  - 还原原厂 env（删除 `o`/`boff`/`kstart`/`klen`/`kmode`/`zmode`/`zflags`），**不擦除 mtd6**，随后重启；
  - 确认框先提醒：卸载后 BootWeb 无法使用、也无法再启动第三方系统，请先确认原厂其他分区已刷回。
