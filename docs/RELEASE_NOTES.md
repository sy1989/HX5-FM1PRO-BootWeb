# G7615 bootweb 0.2

**G7615 BootWeb** 是给 ZTE G7615 V1 / HX5-FM1Pro（ZX279132，256 MiB SPI-NAND）用的网页版轻量恢复台：从 RAM 运行的 128 KiB 裸机 uImage，不替换原厂 U-Boot，不改原厂 `kernel1`，只在原厂 Stage 2 的 `bootzpon` 上加跳转，把开机引导先交给网页恢复台。

## 本版内容（2026-12-19）

1. **kernel-in-UBI 固件支持（OpenWrt 官方 `zte_hx5-fm1pro` 等）**：当固件包内 DTB 把独立 kernel 槽标为只读、UBI 分区标为 `linux,ubi` 时，识别为「UBI 内核卷」——原厂 `kernel1` **只读保留不写入**，把包内 FIT 内核与 SquashFS root 合成 `kernel / rootfs / rootfs_data` 三卷 UBI 整区重建写入 UBI 分区（`kernel2`）；内核读取方式锁定 `web`，并自动禁用 UBI 卷复用。
2. **双 UBI 布局（独立 `rootfs_data` 分区，ZWRT G7615 等）**：DTB 中 `rootfs` 为单卷 `linux,ubi` 且另有独立 `rootfs_data` 分区时，UBI 写区只取 `rootfs` 分区，不把 `rootfs_data` 并入写区；`rootfs_data` 分区单独按界面「利用之前 UBI 卷」勾选处理：
   - **勾选且已有有效 UBI**：按 350h `clear overlay` 语义，只擦除 `rootfs_data` 卷已映射 PEB 并写回干净 EC 头（沿用 `image_seq`、EC+1、不带 VID），保留 layout 卷、卷表、其他卷与空闲块，`reserved_pebs` 不变，内核重启后自动重建空 UBIFS overlay；
   - **取消勾选，或分区无有效 UBI**：整区擦除重建 layout 卷与空 `rootfs_data`（autoresize）动态卷；
   - 刷写成功后 env 记录 `dstart`/`dlen` 字节区间用于定位独立 `rootfs_data` 分区，`ustart`/`ulen` 仍记录 `rootfs` UBI 区。
3. **合并布局同样按勾选控制**：`rootfs` 与 `rootfs_data` 同处一个 UBI 分区（单个 `linux,ubi` 分区或合并后的统一写区）时，`reuse=1` 且现有 UBI 与固件两卷布局相符 → 就地重写 `rootfs` 卷，`rootfs_data` 卷只擦已映射 PEB 并写回干净 EC 头（保留 UBI 卷表）；`reuse=0` 或布局不符 → 合成含空 `rootfs_data` 动态卷的新 UBI 并整区擦除重建（旧 overlay 不保留）。
4. **清空 overlay 支持两种布局**：`POST /api/clear_overlay` 清理 `rootfs_data` 已映射块（等价 `factoryreset`），优先按 env `dstart`/`dlen` 定位独立 `rootfs_data` UBI 分区；无记录或同 UBI 布局则定位同一 UBI 内的 `rootfs_data` 卷；旧双 UBI 安装可自动回退扫描紧跟 `rootfs` 区之后的独立分区；清空后复扫卷表确认可读。
5. **引导方式可组合切换**：独立 kernel 分区裸 FIT 支持 `read=web|pre|post` × `bootm=o 链末尾|BootWeb 直接引导` 共 5 种合法组合（`post` 只能 o 链 bootm，默认 `post + o 链 bootm`）；UBI kernel 卷仅 `read=web`。引导方式不单独存 state，开机直接由 env `o` 链形态读回；刷入界面与「bootweb 与 env」页都可切换，只改写 env `o`，不碰 `bootcmd`、不写内核分区，下次开机生效。页面选项文案统一为「BootWeb 启动前 / 启动后 nand read」。
6. **页面与反馈改进**：引导方式拆成「内核读取」「bootm」两列，选项说明放在各自正下方；新增「刷写计划」实时汇总本次引导方式、UBI 写入方式（就地更新 / 整区重建 / 合成三卷 / 仅清空 overlay）与只读保留分区；刷写、还原、清空结果用绿/红高亮提示（含「✓ 写入成功」）；清空 overlay 说明与复用勾选文案覆盖双 UBI 布局。
7. **构建瘦身**：BootWeb 启用 `-Oz -flto -flto-partition=one` 等 LTO 精简参数，esbuild 使用 `--charset=utf8` 保留中文不再转义，静态页面嵌入用 gzip 压缩（优先 zopfli，缺库回退 zlib level 9，响应头由 `BOOTWEB_WEB_ENC` 自动声明），并在写入路径复用探测结果去掉重复魔数判断与长报错；页面以 gzip 提供而非 Brotli，避免极简嵌入式 HTTP 服务返回 Brotli 时 Chrome 触发 `ERR_CONTENT_DECODING_FAILED`；payload 127912 B，uImage 保持单块 131072 B；CI 构建依赖增加 `python3-zopfli`，移除 `python3-brotli`。
8. **文档**：`docs/BRICK-RECOVERY.md` 重写为 Tera Term 版 BTL 救砖手册，补充 `stage2_orig_1m.bin` / `mtd1_orig.bin` 的生成方法、切片原理与校验值；`README.md`、`docs/PARTITIONS-AND-BOOT.md` 同步新布局、复用规则与引导选项说明。

## 产物

| 文件 | 说明 |
|---|---|
| `bootweb-g7615.uImage` | 标准版（load/entry `0x8f000000`），128 KiB 裸机 uImage |
| `bootweb-migrate.uImage` | Syzygy 迁移版（`0x81000000`），128 KiB |
| `ZTE-BootWeb-Windows刷机工具.zip` | Windows 一键刷机工具（GUI + PowerShell 脚本 + 说明） |
| `flasher-linux-cli` | Linux 命令行安装 / 管理工具 |
| `zx_bootweb_ctl` / `zx_bootweb_ctl_openwrt` | 设备端工具（原厂系统 / OpenWrt） |

> 两个 uImage 均为 legacy uImage，头 CRC / 数据 CRC / 128 KiB 对齐由 CI 校验后发布；标准版与迁移版可在网页「更新 BootWeb」随意互换。

## 升级 / 安装

- 已装 BootWeb：网页「bootweb 与 env → 更新 BootWeb」上传 `bootweb-g7615.uImage` 即可（写入 `mtd1` blk14–19，回读校验，不改 `bootcmd` 与 `o` 链）。
- 首次安装、进入方式与完整说明见仓库 [README](https://github.com/sy1989/HX5-FM1Pro-BootWeb#readme)。
