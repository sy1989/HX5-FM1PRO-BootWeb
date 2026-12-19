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
- 引导方式不再存入 state 标志，开机由 env `o` 链形态直接读回（`read` 与 `bootm` 位置）：
  - 独立 kernel 分区裸 FIT 共 5 种组合：`read=web|pre|post` × `web_bootm=0|1`，其中 `post` 只能 `web_bootm=0`（交回后由 o 链 `nand read` 内核再 `bootm`）；默认 `post` + o 链 bootm；
  - `web`：BootWeb 读内核（FIT/UBI 均可）；`pre`：启动 BootWeb 前 o 链 `mw.l 0x88000000 0; nand read 0x88000000 $(kstart) $(klen)` 预读内核，仅独立 kernel 分区裸 FIT；
  - UBI 卷内核仅 2 种：`read=web` × `bootm` 在 o 链末尾（默认）或 BootWeb 直接引导；
  - `web_bootm=0` 时链尾 `setenv bootargs; bootm 0x88000000`（BootWeb 加载后交回 U-Boot 引导），`web_bootm=1` 时链首 `setenv bootargs;` 先清旧内核命令行，再 `nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000` 启动 BootWeb、无内核 bootm（BootWeb 直接调用 `do_bootm`，不经命令解析）；
  - 刷写时选择或在「bootweb 与 env」页独立切换，只改写 env `o`、不写内核分区，下次开机生效；
- 刷第三方系统后 BootWeb 在 env 记录内核读法：`kern_read_mode = UBI_VOL`（从 UBI 卷读 FIT）或 `RAW_FIT`（直接从 `kernel1` 固定起点读裸 FIT），并同步更新 `o` 链；无记录 = 原厂系统，直接交回原厂引导；
- **kernel-in-UBI（OpenWrt 官方 `zte_hx5-fm1pro` 等）**：固件 DTB 的 `fixed-partitions` 把所有 kernel 槽标为只读（如 `kernel1` 无 `linux,ubi`）且 UBI 分区 `compatible = "linux,ubi"` 时，识别为 `kind=UBI kernel 卷`（`kern_in_ubi=1`）。此时**跳过 kernel1 写入（原厂内核只读保留）**，把包内 FIT 内核与 SquashFS root 合成 `kernel(0) / rootfs(1) / rootfs_data(2, autoresize)` 三卷 UBI，整区重建写入 UBI 分区（`kernel2`）；内核读取锁定 `web`，`has_kernel_part=0` 故禁用 UBI 复用探测；若 UBI 目标分区未声明 `linux,ubi` 则拒绝（不允许把内核打进未知分区）；
- **独立 rootfs_data 分区（ZWRT G7615 等）**：DTB 同时有 `rootfs` 与 `rootfs_data` 时先看 `rootfs` 的 `compatible`：若为 `linux,ubi`（单卷 `rootfs` UBI 镜像 + 独立 `rootfs_data` 覆盖分区），UBI 写区只取 `rootfs`（如 26M 起 104M），`rootfs_data` 分区**不并入 UBI 写区**；仅当 `rootfs` 未声明 `linux,ubi` 时才按连续 `rootfs+rootfs_data` 合并为统一 UBI 写区。包内是现成 `UBI#` 镜像时直接写入该 `rootfs` 分区（不走合成卷/复用探测）；该 UBI 镜像只有 `rootfs` 单卷（SquashFS，由内核补丁 `265-mtd-ubi-auto-rootfs-ubiblock.patch` 自动建为只读 `ubiblock` 并设 `ROOT_DEV`，overlay 只在 `rootfs_data`）。写入完成后对独立 `rootfs_data` 分区执行 `rdata_part_ensure(1, reuse)`：整包刷写替换了 rootfs（新内核/新 SquashFS），旧 overlay（旧配置、旧模块等）必须清空；**是否整区擦除重建由界面「利用之前 UBI 卷」勾选控制**（`/api/flash_commit?...&reuse=1/0`）：
  - **`reuse=1` 且分区已有有效 UBI**（扫描分区好块找到 layout 卷，卷表含 CRC 合法且类型为动态的 `rootfs_data` 卷，并记录其 `vol_id` 与 layout 的 `image_seq`）：不整区擦除，遍历分区全部块，只对 VID 头 `vol_id == rootfs_data` 的已映射 PEB 擦除并写回干净 EC 头（沿用 `image_seq`、EC+1、不带 VID），交回 UBI 空闲池；layout 卷、卷表、其它卷与原本空闲的块一律不碰，卷表 `reserved_pebs` 不变，内核下次开机发现空动态卷会自动重建空 UBIFS。等价于系统里的 factoryreset，只擦 overlay 实际用过的块（参考 350h 的 `bw_sg350h_clear_overlay` 语义）；
  - **`reuse=0`（取消勾选），或分区为空/无有效 UBI**：整区擦除重建——擦除该分区全部好块，在前两个好块写入 UBI layout 卷与含 `rootfs_data` autoresize 动态卷的卷表（其余好块擦成 0xFF 由 UBI attach 当空块处理），等价 `ubiformat + ubimkvol`，首次启动自动初始化空 UBIFS；
  探测阶段 `rdata_part_ensure(0, 0)` 扫描分区好块判断原分区是否已有有效 UBI（layout 卷 + 卷表中含合法 CRC 的 `rootfs_data` 动态卷），结果写入 `rdata_ubi_ok`：有则上传响应 `ubi_ok=true`，前端显示并默认勾选「利用之前 UBI 卷」（只清空 overlay 已用块，取消勾选则整区重建）；无则勾选禁用，写入时整区擦除并新建空 `rootfs_data` 卷；
- **env 布局记录与「清空配置（清 overlay）」**：刷写成功后 `zxbw_record_kernel_recipe()` 除 `kstart/klen`、`ustart/ulen`（统一 UBI 写区或双 UBI 布局的 `rootfs` UBI 区）、`rsize` 外，双 UBI 布局还会写入 `dstart`/`dlen`（独立 `rootfs_data` UBI 分区的字节偏移/长度；非双 UBI 布局写 0 清除旧值，`zxbw_env_clear_recipe()` 也会一并删除）。`POST /api/clear_overlay` → `ubi_clear_overlay()` 实现 350h `bw_sg350h_clear_overlay` 语义：优先按 env `dstart`/`dlen`（校验块对齐、越界、不与 kernel/UBI 写区重叠）定位独立 `rootfs_data` 分区，否则用 `ustart`/`ulen` 对应的统一 UBI 区（env 未记录 `dstart`/`dlen` 的旧双 UBI 安装若统一区无 `rootfs_data` 卷，再回退扫描紧跟 rootfs UBI 区之后到 flash 末尾的独立分区）；在目标分区全块扫描 layout 卷卷表找 `rootfs_data` 动态卷，只擦 VID `vol_id == data_id` 的已映射 PEB 并写回干净 EC 头（沿用 `image_seq`、EC+1、不带 VID），layout 卷/卷表/其他卷/空闲块不动，卷表 `reserved_pebs` 不变；清后复扫确认卷表可读，返回释放块数；内核下次开机发现空动态卷自动重建空 UBIFS overlay；
- **rootfs 与 rootfs_data 同处一个 UBI 分区（单个 `linux,ubi` 分区，或合并后的统一写区）**：同一套「利用之前 UBI 卷」勾选规则。`reuse=1` 且现有 UBI 与固件两卷布局（`rootfs(0)` + `rootfs_data(1, autoresize)`）相符时，`ubi_fit_squash_reuse_write()` 就地更新——重写 `rootfs` 卷各 LEB，`rootfs_data` 卷只处理已映射 PEB（VID `vol_id == data_id`）：擦除后写回干净 EC 头（沿用 `image_seq`、EC+1、不带 VID），layout 卷/卷表/其它卷/空闲块不动，保留 UBI 卷表，内核重启发现空动态卷自动重建空 UBIFS overlay（与 350h `clear_overlay` 同语义）；`reuse=0` 或现有 UBI 不符时，由 `build_ubi_from_parts()` 合成含空 `rootfs_data` 动态卷的新 UBI 并整区擦除重建写入（旧 overlay 不保留）；包内带现成 UBI 镜像时按镜像整区写入、不启用卷表复用（勾选框禁用）；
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

- 初装依赖原厂系统下的 Telnet 可登录；`zx_bootweb_ctl_openwrt` 只做状态 / 引导切换 / env / 更新 BootWeb，不含初装与劫持补丁写入；
- 卸载 BootWeb 不会自动恢复已被 OpenWrt 覆盖的原厂后端分区，卸载前必须先还原这些分区的备份；
- 手动切换分区布局仅本次运行有效（重启后恢复自动识别），且不写 env / flash。
