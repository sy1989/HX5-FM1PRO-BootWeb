# 分区布局、启动链与写保护细节

本文是 [README](../README.md) 的实现细节补充，覆盖三套原厂分区布局、启动链与内存布局、写保护与镜像窗口、固件刷写范围及已知限制。启动链更底层的反汇编分析见 [`BOOT-FLOW-AND-SCOPE.md`](BOOT-FLOW-AND-SCOPE.md)。

## 1. 三套原厂分区布局

| 分区 | 标准（vid=155 / 141） | 电信（vid=91） | 联通（vid=141，48M 内核） |
|---|---|---|---|
| mtd1 `u-boot` | `0x0000000` 3M（env @ `+0x280000` 512K） | 同左 | 同左 |
| mtd2 `others` | `0x0300000` 2M | 同左 | 同左 |
| mtd3 `parameter tags` | `0x0500000` 2M | `0x0500000` 4M | `0x0500000` 2M |
| mtd4 `wlan` | `0x0700000` 2M | `0x0900000` 4M | `0x0700000` 2M |
| mtd5 `usercfg` | `0x0900000` 8M | `0x0d00000` 8M | `0x0900000` 8M |
| mtd6 | `middle` `0x1100000` 6M | `framework` `0x7700000` 16M | `middle` `0x1100000` 6M |
| mtd7 | `kernel1` `0x1700000` 40M | `framework1` `0x8700000` 16M | `kernel1` `0x1700000` 48M |
| mtd8 | `kernel2` `0x3f00000` 40M | `dbus` `0x1500000` 2M | `kernel2` `0x4700000` 48M |
| mtd9 | `osgi1` `0x6700000` 50M | `kernel1` `0x1700000` 48M | `framework` `0x7700000` 16M |
| mtd10 | `osgi2` `0x9900000` 50M | `kernel2` `0x4700000` 48M | `framework1` `0x8700000` 16M |
| mtd11 | `plugin_data` `0xcb00000` 53M | `plugin_data` `0x9700000` 104M | `plugin_data` `0x9700000` 104M |

- `vid` 从 `mtd1` env 的 `bootcmd` 中读取；`vid=141` 同时命中移动版与联通版，再读 `kernel1`（`blk184`）或 `kernel2`（`blk568`/`blk504`）ZTE 包头 `+0x180` 的产品串：`ZXHN G7610` → 联通 48M 布局，否则 → 标准布局；
- 电信布局的 `mtd` 编号顺序与物理地址顺序不一致（`framework`/`framework1` 是 mtd6/7 却在 `0x7700000` 之后；`dbus` 是 mtd8 却在 `0x1500000`）；页面按地址排序显示、按真实 `mtd` 号读写；
- 48M 布局（电信 / 联通）UBI 起点为 `blk568`（`0x4700000`），标准布局为 `blk504`（`0x3f00000`）。

## 2. 启动链与内存布局

```
上电 → Bootrom → 原厂 Stage 2（bootzpon 已被改成 run o; bootzpon）
  → env o：nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000; [setenv bootargs;] bootm 0x88000000
      ├─ 0x8e000000：uImage 暂存，bootm 读取后按镜像头 load=0x8f000000 运行 BootWeb
      ├─ BootWeb 运行：开窗口 / 网页恢复台 / 加载已装内核到 0x88000000 后返回到 o 链
      └─ 末尾 bootm 0x88000000：启动已装内核 FIT（内核实际 load/entry 为 0x80200000）
```

| 地址 | 用途 |
|---|---|
| `0x88000000` | `FIT_LOAD_ADDR`：内核 FIT 暂存 / `bootm` 参数；上限 48 MiB（`0x8b000000`） |
| `0x8df00000` | 强制进恢复台 magic `ZXBW` |
| `0x8e000000` | BootWeb uImage 暂存区 |
| `0x8f000000` | BootWeb 标准版链接 / 运行地址 |
| `0x90000000` | 上传缓冲（96 MiB） |
| `0x96000000` | 合成 UBI 缓冲（108 MiB） |
| `0x80200000` | 内核实际 `load`/`entry`（固件 FIT 内写死，与上面互不重叠） |

- 原厂 `bootcmd` 始终是 `bootm 0x88000240#conf@132SG` 一类的原厂值，不参与本引导链；`run o` 失败会自然落回原厂 `bootzpon` 路径；
- 刷第三方系统后 BootWeb 在 env 记录内核读法：`kern_read_mode = UBI_VOL`（从 UBI 卷读 FIT）或 `RAW_FIT`（直接从 `kernel1` 固定起点读裸 FIT），并同步更新 `o` 链；无记录 = 原厂系统，直接交回原厂引导；
- `bootm` 入口定位：先匹配内置指纹表（标准 HX5/G7615 原厂 U-Boot），未命中时扫描 `cmd_tbl` 命令表（校验 `bootm` 名称、usage 字符串、maxargs 与处理函数落在代码窗口）动态确定入口，校验失败拒绝引导。

## 3. 写保护与镜像窗口

- 写保护只覆盖 `mtd1` 的 block 0–19（`0x0–0x280000`），即 bootrom 与原厂 U-Boot 代码；
- 写入白名单：`bootzpon` 补丁授权单块（blk3 或 blk4，仅限补丁上下文）、BootWeb 升级授权单块（仅限 blk14–19 内当前块）；
- BootWeb 镜像固定写在 `mtd1` blk14–19（`0x1c0000` 起，6 块 768 KiB），单镜像上限 256 KiB；`nand_read_skip_bad` 语义下读写两侧对称跳坏块，坏块只损失自身 128 KiB，不移动镜像位置；
- 无暂存副本：BootWeb 自升级或安装过程中写坏 / 断电，需通过串口 + TFTP 恢复 `mtd1` 镜像窗口。

## 4. 固件刷写范围

- 系统刷写没有「分区白名单」，唯一禁写的是 `mtd1` 的 U-Boot 代码段；
- 实际覆盖哪些原厂分区由固件包内 DTB 的 `fixed-partitions` 声明决定，确认页面会逐条列出；无 DTB 声明时按自动探测的运行时布局写入；
- 分区刷写页面允许对除 `mtd1` 代码段外的任意分区上传还原；还原 `others` 时若镜像中包含 BootWeb 窗口区域的空白数据，会覆盖掉 BootWeb 镜像，需要之后在页面重新「更新 BootWeb」。

## 5. 已知限制

- 仅支持 `ZX279132`（G7615 V1 / HX5-FM1Pro），不支持 `ZX279133`（G7615 V2）；
- 初装依赖原厂系统下的 Telnet 可登录；`zx_bootweb_ctl_openwrt` 只做状态 / 引导切换 / env / 更新 BootWeb，不含初装与劫持补丁写入；
- 卸载 BootWeb 不会自动恢复已被 OpenWrt 覆盖的原厂后端分区，卸载前必须先还原这些分区的备份；
- 手动切换分区布局仅本次运行有效（重启后恢复自动识别），且不写 env / flash。
