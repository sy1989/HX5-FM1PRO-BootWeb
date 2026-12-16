# 原厂 Stage 2 启动链与本方案的适用边界

> 日期：2026-12-16
> 分析样本：G7615 / HX5-FM1Pro `mtd1` 原厂 dump（3 MiB，Stage 2 映射基址 `VA = 文件偏移 + 0x87fdf800`）。
> 结论适用于当前 BootWeb 方案：**保留原厂 Stage 2，只改 saveenv 字符串 + env bootcmd/sv**。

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
- `0x880039c8` 任一环节返回负值，`bootzpon` 直接返回，**不会 `getenv("bootcmd")`、不会执行 `bootcmd`**；重试后串口打印 `Failture: boot kernel`。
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

## 3. 当前方案的适用范围

**适用（原厂 Stage 2 + kernel1 共存路线）**

- `mtd1` 原厂 Stage 2（含 `bootzpon`、env 区）保留，只改 block3 里 `saveenv -> run sv` 这 8 字节字符串；
- `mtd7 kernel1` **原样保留**，保持原厂 ZTE 容器格式与 `+0x240` FIT；
- 分区布局继续遵循原厂 mtd 表：BootWeb 在 `middle/middleware`（mtd6），OpenWrt 统一 UBI 从 `mtd8` 起；
- OpenWrt 内核放在 BootWeb 支持的 UBI kernel 卷（或委托链已预先读入内存的内核），由 BootWeb 自己读取后交 `bootm 0x8c000000` 引导；
- 原厂后端分区（如 mtd9 ~ mtd11）被 UBI 覆盖时，BootWeb 启动 OpenWrt 不受影响；但此时原厂系统不完整，要回原厂必须先刷回原厂分区备份。

**不适用 / 不支持**

- 替换 `mtd1` 的第三方 U-Boot（例如 Syzygy 方案：自建双槽 U-Boot、`bootmeta`、`kernel` 分区 `0xd00000`、Web 恢复中心）——它不从原厂 `bootzpon` 启动，属于另一套布局，代价是抛弃原厂引导与原厂分区布局；
- 擦除/覆盖 `mtd7 kernel1`，或把裸 FIT / 第三方内核直接写进 `kernel1`：`bootzpon` 预读失败 -> `bootcmd` 不执行，BootWeb 也起不来；
- 任意重分区 / 修改引导加载地址的固件布局；
- 期望卸载 BootWeb 时自动还原已被覆盖的原厂后端分区（卸载只还原原厂 env，可选恢复原厂 `saveenv`，**不擦除 mtd6**）。

## 4. 今天 BootWeb 侧的最终行为（与代码一致）

- 初装 `bootcmd` 链：`mw.l 0x8c000000 0; nand read 0x8e000000 0x1100000 0x40000; bootm 0x8e000000; setenv bootargs; run bootcmd_orig`（F7610 分支长度 `0x580000`）；**保留 `bootm 0x8e000000`，去掉 `bootm 0x8c000000`**，原厂系统由末尾 `run bootcmd_orig` 使用 `bootzpon` 预读的 `0x88000240` FIT 引导。
- 网页刷好 OpenWrt 后，设备侧切到标准链/委托链时再生成含 `bootm 0x8c000000` 的链并同步 `sv`。
- 所有写 `bootcmd` 的路径（ctl 安装、ctl `env set`、网页 bootcmd 编辑器、设备侧链切换）同步 `sv`；网页「整区文本导入」例外，不自动改 `sv`，仅 UI 提醒。
- 网页已移除「引导进入原厂系统（保留 BootWeb）」按钮及 `/api/boot_oem` 路由；侧栏「启动已安装系统」走 `/api/reboot`。
- 卸载「卸载 BootWeb 并恢复原厂引导」：
  - 先校验原厂 `kernel1` 头有效；
  - 勾选框「卸载时同时恢复原厂 saveenv」（默认勾选）决定是否执行 `bk_saveenv_hook(2)`；失败不阻塞卸载；
  - 还原原厂 env（删除 `sv`），**不擦除 mtd6**，随后重启；
  - 确认框先提醒：卸载后 BootWeb 无法使用、也无法再启动第三方系统，请先确认原厂其他分区已刷回。
