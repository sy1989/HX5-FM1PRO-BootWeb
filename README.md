# ZTE G7615 BootWeb — 网页版 U-Boot 恢复台

**G7615 BootWeb** 是给 ZTE **G7615 V1 / HX5-FM1Pro（ZX279132，256 MiB SPI-NAND）** 写的独立轻量恢复程序。它是从 RAM 运行的 128 KiB 裸机 uImage，**不是可刷的 U-Boot**：不替换原厂 U-Boot，不改原厂 `kernel1`，也不动原有 RSA 校验链，只在原厂 Stage 2 的 `bootzpon` 上加一个跳转，把开机引导先交给网页恢复台。

支持机型 / 原厂布局（按 U-Boot env 的 `vid` 与产品串自动识别）：

| 布局 | 适用版本 | 识别依据 | 内核区大小 |
|---|---|---|---|
| 标准 | HX5-FM1Pro / G7615 移动版 | `vid=155`，或 `vid=141` + 产品串非 `ZXHN G7610` | kernel1 = 40 MiB |
| 电信 | G7615 电信版（P1N50） | `vid=91` | kernel1 = 48 MiB |
| 联通 | G7615 联通版 | `vid=141` + kernel 产品串 `ZXHN G7610` | kernel1 = 48 MiB（48M 布局） |

> 暂不支持 `ZX279133`（G7615 V2）。`G7610` 是 ZTE 通用产品串代号（电信版包头也写它），不代表机型叫 G7610；页面统一显示为「G7615 联通版」。

本文按顺序回答四个问题：**怎么装 → 怎么进 → 怎么用 → 怎么编译**，最后给出技术细节。

## 界面预览

Windows 一键刷机工具：

![Windows 一键刷机工具](docs/windows-flasher-ui.png)

BootWeb 网页恢复台：

![BootWeb 网页恢复台](docs/bootweb-ui.png)

---

## 一、我们的特性

1. **免拆安装、不动 U-Boot 主体**：BootWeb 写入 `mtd1` 的 `blk14–19` 镜像窗口（固定起点 `0x1c0000`，按好块紧凑写），并在 `mtd1` 的 `blk3/blk4` 上给 `bootzpon` 命令名槽与指针打补丁，使其变成 `run o;bootzpon`。原厂 `bootcmd`、RSA 校验链、`kernel1` 原样保留。
2. **bootzpon 劫持 + env `o` 引导链**：每次开机 Stage 2 先跑 `o` 变量：读完 BootWeb 镜像（`nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000`）后进入恢复台。`o` 链末尾的 `bootm 0x88000000` 接手启动已装内核；引导状态全在 env（`o`、`kstart/klen/kmode`、`zxbw_state`），不用 `bootcmd`、不占别的分区。
3. **写保护只锁 U-Boot**：全片只读保护 `mtd1` 前 `0x280000`（block 0–19，bootrom + U-Boot 代码）；其余分区（含 `mtd1` 尾部 env `0x280000–0x300000`）全部可写。仅两处单块例外：`bootzpon` 补丁（blk3/4）与 BootWeb 自升级窗口（blk14–19）。
4. **自动识别固件包并刷入**：支持 OpenWrt `*-factory-ubi.bin`、`*-squashfs-sysupgrade.bin`（tar）、`.itb` 内核 + UBI 组合包、`kernel+UBI` 二进制；先探测、页面确认后再写入。写入位置优先按固件包内 DTB 的 `fixed-partitions` 声明，首次刷入自动建 UBI 区，已有 UBI 时可复用卷表就地增量更新。
5. **三套原厂分区布局**：标准 / 电信 / 联通 11 分区（`mtd1`–`mtd11`）自动识别；刷第三方系统后 `vid`/产品串读不到或识别不准时，可在「分区刷写」右上角手动切换（重启后恢复自动识别）。分区卡片按物理地址显示，读写仍用真实 `mtd` 号。
6. **完整的恢复台**：系统刷写、清空 overlay、分区刷写（逐分区下载备份 / 上传还原）、恢复引导原厂、自定义 `o` 链、env 文本与整块备份还原、网页自升级 BootWeb、卸载 BootWeb 并恢复原厂引导。
7. **内核加载点 0x88000000，上限 48 MiB**：FIT 暂存与 `bootm` 参数统一在 `0x88000000`；`bootm` 命令入口不写死：先匹配内置机型指纹表，未命中则扫描 U-Boot 命令表 `cmd_tbl` 动态定位（校验 `name=bootm`、usage、maxargs、处理函数），找不到就拒绝，不乱跳地址。
8. **镜像窗口免坏块操心**：`mtd1` blk14–19 共 768 KiB，当前镜像上限 256 KiB（当前约 128 KiB）。固定起点 `0x1c0000` 按好块紧凑写入，读写两侧对称跳坏块；不依赖记录坏块的变量。
9. **配套安装 / 管理工具**：
   - Windows 一键刷机 GUI（`ZTE-BootWeb刷机工具.exe`）与纯 PowerShell / 批处理备选脚本；
   - Linux CLI（`flasher-linux-cli`）与 Python Telnet 安装脚本（`install_from_telnet.py`）；
   - 设备端工具 `zx_bootweb_ctl`（原厂系统，静态链接，含安装与劫持管理）与 `zx_bootweb_ctl_openwrt`（OpenWrt 精简版，按 `/proc/mtd` 名称定位 `u-boot`，OpenWrt 下通常为 `mtd0`）。
10. **兼容 Syzygy 改版引导**：`bootweb-migrate.uImage`（基址 `0x81000000`）支持从 Syzygy 的自闭引导一键迁移到本方案，也可从页面一键恢复回 Syzygy。

---

## 二、怎么安装（刷入 BootWeb）

初装在**原厂系统**下完成：需要原厂 Telnet 已开启（默认 `192.168.1.1:23`，账号 `root`，密码 `Zte521`）；网线接设备任意 LAN 口，电脑网卡自动获取 IP 或设为 `192.168.1.100/24`。

| 方式 | 适用 | 说明 |
|---|---|---|
| Windows 图形界面（推荐） | 原厂系统 + Telnet 可用 | 解压 Release 的 `ZTE-BootWeb-Windows刷机工具.zip`，双击 `ZTE-BootWeb刷机工具.exe` |
| Windows 脚本备选 | 安全软件拦截未签名 exe | 双击 `一键刷机.bat`（或运行 `flash-zte-bootweb.ps1`） |
| Linux CLI | Linux 主机 | `flasher-linux-cli install <设备IP> [端口] [--no-reboot] [--no-hook]` |
| Linux Python 脚本 | 已装 Python 3 | `python3 bootweb/install_from_telnet.py --host 192.168.1.1`（可先备份 `mtd1`–`mtd6` 到 `bootweb/backups/`） |

### 安装过程做了什么

1. 识别设备原厂分区表（标准 / 电信 / 联通），确认 `mtd1` 为 `u-boot`、`kernel1`/`kernel2` 在位且原厂 `kernel1` 头/CRC 完好；
2. 把 BootWeb 镜像写入 `mtd1` blk14–19 首个好块起（`0x1c0000`），并逐页回读校验；
3. 只改写当前生效的 env 块：写入 `o=nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000` 与状态变量，`bootcmd` 保持原厂值不变；
4. 可选（默认开启）给 `bootzpon` 打「劫持」补丁：把 `run_command("bootzpon")` 改成先 `run o` 再执行原 `bootzpon`，并回读校验代码区 CRC 未变。

安装完成后**默认不重启**，设备仍停在当前系统便于检查；工具界面有「检测劫持状态 / 单独打入 / 撤销劫持」三个按钮，可单独管理 `bootzpon` 补丁。要立即进入 BootWeb，点击工具里的「原厂重启进 BootWeb」，或在原厂 SSH/Telnet 中执行 `zte-boot bootweb && reboot`。

> **注意**：`bootzpon` 劫持被撤销后（或安装时勾了 `--no-hook`/不劫持），下次启动直接走原厂流程，BootWeb 不会运行；BootWeb 镜像仍在 `mtd1` 窗口里，重新打上补丁即可恢复。
>
> 若设备已装过 BootWeb，**不要重复初装**：日常升级 BootWeb 用网页「bootweb 与 env → 更新 BootWeb」或 `zx_bootweb_ctl update-bootweb <镜像>`；已装 OpenWrt 时直接使用 `zx_bootweb_ctl_openwrt`（或 `zx_bootweb_ctl`）即可。

---

## 三、怎么进入 BootWeb

BootWeb 运行后固定地址 **`http://192.168.1.1/`**，内置轻量 DHCP 服务（默认分配 `192.168.1.100`），电脑网卡设为自动获取或静态 `192.168.1.100/24` 均可；链路会自动协商 100M / 1G / 2.5G。Debug 串口为 `115200 8N1`。

### 开机窗口

每次开机（`run o` 执行后）BootWeb 会先开一个进入窗口：

- **时间**：LAN 链路 up 之后 **20 秒** 可访问窗口；若始终没插网线 / 没协商上，总硬上限 **30 秒** 后关闭；
- **提示**：窗口期内面板的 PON / LOS / WAN 三颗灯轮流快闪（约 100 ms 切换）；
- **超时未触发**：窗口关闭，恢复 LED 原状态，继续启动已安装系统（OpenWrt）或交回原厂引导，不产生副作用。

窗口内任意一种方式即可进入恢复台：

| 进入方式 | 操作 |
|---|---|
| 网页触发 | 浏览器打开 `http://192.168.1.1/recover`（推荐） |
| 物理按键 | 按住机身 **WiFi（WLAN）键**、**LED（WPS）键** 或 **Reset 键** 约 0.05 秒即可（任意一个） |

> Reset 键在通电最初几秒可能被原厂 U-Boot 当成 TFTP 升级触发；若用 Reset，请等通电几秒后再按。日常更推荐 WiFi / LED 键或直接访问 `/recover`。

触发之后服务常驻到重启（不会被窗口计时器掐断），浏览器打开 `http://192.168.1.1/` 就是恢复台页面。页面左侧底部的 **「启动已安装系统」** 不重启直接交回引导（原厂系统 / 已安装 OpenWrt）；**「重启」** 走完整重启流程。

进入后串口会打印类似日志，便于确认当前状态：

```
[BootWeb] Web window: 20000ms after LAN link up (hard cap 30000ms), GET http://192.168.1.1/recover or hold WiFi / LED / Reset...
[BootWeb] LAN link up -> 20000ms Web window starts
[BootWeb] Web recovery armed via /recover
```

或按键进入时打印 `[BootWeb] Button GPIO N pressed -> entering Web recovery`。

---

## 四、怎么使用

页面左侧有三个主要功能页：**系统刷写**、**分区刷写**、**bootweb 与 env**，底部是「启动已安装系统 / 重启」。

### 1. 系统刷写

- **刷入系统**：选择固件文件 → 点击「上传并检测」→ 查看识别结果（固件类型、写入区间、是否会覆盖已有 UBI）→ 点击「确认写入」→ 完成后点「重启」。
  - 自动按内容魔数识别：`factory-ubi`（`UBI#`）、`sysupgrade.tar`（FIT 内核 + SquashFS 合成 UBI，或内核 + 现成 `root.ubi`）、`kernel+UBI` 组合包、裸 FIT `.itb` 内核等；
  - 写入位置优先按包内 DTB 声明的分区布局；无声明时自动探测；
  - 已有可用 UBI 时可勾选「利用之前 UBI 卷」，只擦写已用块就地更新（`rootfs_data` 会清空）；首次刷机无需任何准备，自动建立 UBI 区；
  - `mtd1`（U-Boot 区）永不写入；越界或侵入 U-Boot 保护区的内核/固件一律拒绝。
- **引导方式**：刷入第三方系统时 BootWeb 会把内核读法（`kstart/klen/kmode`）和 `o` 链补全为 `...; bootm 0x8e000000; setenv bootargs; bootm 0x88000000`，之后开机无需人工干预直接进入系统；BootWeb 仍保留开机窗口。
- **清空配置（清 overlay）**：只擦除 `rootfs_data` 卷已占用的块，等价 `factoryreset`，不动 kernel / rootfs / 卷表。

### 2. 分区刷写

- 右上角 **「分区布局」** 下拉框：自动（按 vid/产品串）/ 标准 / 电信 / 联通，仅本次运行有效，重启后恢复自动识别；
- 每个物理分区一张卡片：显示真实 `mtd` 号、名称、物理偏移、大小，可 **下载备份**，也可选择备份镜像后 **上传还原**（按文件大小自动判别 `padbad` / `skipbad` / `OOB` 模式）；
- 卡片按物理地址升序排列，但读写操作指向真实 `mtd` 号（电信布局的 `mtd` 序号与地址顺序不同）；
- **恢复引导原厂**：把 `o` 链恢复为安装时的 `nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000` 并清除内核读法记录，适合把原厂分区刷回后重新交回原厂系统（不删 BootWeb、不撤销劫持）；
- **卸载 BootWeb**：删除 env 中的 `o` 及状态变量（可选同时还原 `bootzpon` 劫持），重启后彻底回到原厂引导。卸载前请先把改过的原厂分区刷回原厂备份，否则设备既进不了原厂系统也用不了恢复台。

### 3. bootweb 与 env

- **更新 BootWeb**：上传新版 `bootweb-g7615.uImage` / `.img`（4 KiB–256 KiB），校验 uImage 头与数据 CRC 后从 `0x1c0000` 按好块紧凑写入 `mtd1` blk14–19，再逐页回读校验。标准版（`0x8f000000`）与迁移版（`0x81000000`）可随意互换，不需改 `bootcmd` 或 `o` 链。
- **已保存状态**：查看系统类型（原厂 / UBI kernel 卷 / kernel1 裸 FIT）、启动模式、MAC/SN、引导方式、`o` 链、`kstart/klen/kmode`、运行时布局、env CRC 等。
- **自定义运行链（o 链）**：直接读写 env `o` 变量。开机由 `bootzpon` 劫持执行 `run o`，所以这条链才是真正的引导入口；**`bootcmd` 保持原厂值，不用改它**。
- **bootenv 块**：读取 / 编辑全部 env 文本（`key=value` 每行一个），也支持导出 / 刷写 512 KiB 整块 env 备份（`mtd1+0x280000`，4 块）。
- **恢复 Syzygy 改版引导**：不选镜像时从 B 槽（blk17–18）备份还原回 Syzygy 引导；选择镜像时把 Syzygy 镜像全新安装到 A/B 双槽并重建其 `o` 链与 `m6_*` 变量。
- **卸载 BootWeb 并恢复原厂引导**：与分区刷写页中的卸载按钮等价，可勾选是否同时还原 `bootzpon` 劫持。

### 4. 设备端命令行（原厂 / OpenWrt）

`zx_bootweb_ctl` 为静态链接版本，原厂系统与 OpenWrt 均可用；`zx_bootweb_ctl_openwrt` 为 OpenWrt 精简版（去掉安装/劫持写入等原厂专属功能）。OpenWrt 下 `u-boot` 分区通常为 `mtd0`，工具按 `/proc/mtd` 名称定位，无需手工指定编号。

```bash
zx_bootweb_ctl status                     # 状态概览（或直接不带参数）
zx_bootweb_ctl state                      # 状态 + env 详情
zx_bootweb_ctl mode owrt|bootweb|oem      # 切换引导方式
zx_bootweb_ctl env list|get <key>|set <key> <val>   # env 读写
zx_bootweb_ctl env export-image <file> | import-image <file>
zx_bootweb_ctl update-bootweb <bootweb-g7615.uImage>  # 更新 BootWeb 镜像
```

原厂系统下还提供安装与劫持管理：

```bash
zx_bootweb_ctl install <bootweb-g7615.uImage> [--no-hook]   # 初装（写镜像 + env + 可选劫持）
zx_bootweb_ctl bootzpon-hook check|apply|revert             # 检测 / 打入 / 撤销 bootzpon 劫持
```

OpenWrt 中可直接用封装脚本 `zte-boot [命令]`（默认等于 `zx_bootweb_ctl`）。例如回到 BootWeb：`zte-boot bootweb && reboot`。

### 5. 从 Syzygy 改版引导迁移（可选）

已装 Syzygy 双槽引导的设备无需串口、无需先回原厂：

1. 取 Release 中的 `bootweb-migrate.uImage`（基址 `0x81000000`，与 Syzygy `go 81000000` 对应；不要用标准版）；
2. 通过 Syzygy 恢复台或能写 `mtd1` blk14 的方式写入 A 槽（`0x1c0000`）；
3. 重启后 Syzygy 的 `o` 链加载迁移镜像并携带 `wps` 参数跳转，BootWeb 检测到 `m6_*` 环境特征后自动把 `o` 重写为我们的链、清理 `m6_*` 变量并重启；
4. 迁移只写 env 与镜像窗口，不碰原厂 `kernel1` 与后端分区，`run o` 失败仍由原厂 `bootcmd` 兜底。

---

## 五、怎么编译

### 依赖（Ubuntu / Debian）

```bash
sudo apt update
sudo apt install -y build-essential python3 \
  gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu libc6-dev-arm64-cross \
  gcc-mingw-w64-x86-64 binutils-mingw-w64-x86-64 zip unzip
# 页面压缩用 esbuild（通过 npx 调用）
# 安装 Node.js 20+ 即可
```

### 一键编译与打包

在仓库根目录执行：

```bash
make dist
```

产物位于 `dist/`：

| 文件 | 说明 |
|---|---|
| `bootweb-g7615.uImage` | 标准 BootWeb 镜像，基址 / 加载地址 `0x8f000000`，128 KiB 对齐（当前 128 KiB） |
| `bootweb-migrate.uImage` | 迁移版镜像，基址 `0x81000000`，用于 Syzygy `go 81000000` 链 |
| `zx_bootweb_ctl` | 设备端管理 / 安装工具（静态链接，原厂 + OpenWrt） |
| `zx_bootweb_ctl_openwrt` | OpenWrt 精简版管理工具 |
| `ZTE-BootWeb-Windows刷机工具.zip` | Windows 一键刷机工具发布包（含 exe、`一键刷机.bat`、PowerShell 脚本与说明） |
| `ZTE-BootWeb-Windows刷机工具/` | 上面压缩包解压后的同名目录，可直接运行 |
| `flasher-linux-cli`（构建时生成在 `windows-flasher/`） | Linux 命令行版本，发布 workflow 会复制到 `dist/` |

> 若要与 OpenWrt 工具链动态链接以减小体积，可指定 `LINUX_CC`：
> ```bash
> make -C bootweb clean all LINUX_CC=/path/to/aarch64-openwrt-linux-musl-gcc
> ```

### 本地预览网页

不接设备可直接查看 UI（所有写操作只在内存模拟）：

```bash
node web/mock-server.js           # 打开 http://localhost:8123
# 或
python3 tools/preview_server.py   # 打开 http://localhost:8080
```

`mock-server.js` 支持 `?model=telecom` / `?model=unicom` 切换模拟布局，`?view=parts` 直接进入分区刷写视图。

### GitHub Actions 自动构建 / 发布

仓库内置 `.github/workflows/build-release.yml`，在 GitHub Actions 页面手动触发（Run workflow）：

| 输入项 | 默认 | 作用 |
|---|---|---|
| `upload_artifacts` | 开 | 把 `dist/` 全部产物上传到本次运行的 Artifacts（发布时可以选「否」不上传） |
| `publish_release` | 关 | 创建 / 更新 GitHub Release，并把 `dist/` 全部文件作为附件 |
| `version` | 空 | 版本号（如 `v0.1`）；留空自动生成 `v0.0.<运行号>` |
| `release_body` | 空 | Release 说明；留空优先读 `docs/RELEASE_NOTES.md`，否则自动用 `git log` |
| `prerelease` | 关 | 标记为预发布 |

流水线会自动安装 aarch64 / mingw-w64 交叉编译器与 Node.js，执行 `make dist` 并校验 uImage 的魔数、头 CRC、数据 CRC 与 128 KiB 对齐后才发布。

---

## 六、技术细节（详见 docs）

- **三套分区布局**：标准 / 电信 / 联通均为 `mtd1`–`mtd11` 共 11 个裸分区；`vid=91` → 电信，`vid=155/141` → 标准，`vid=141` 再按 kernel 产品串 `ZXHN G7610` 区分联通（48M 内核布局）。完整分区表和识别逻辑见 [`docs/PARTITIONS-AND-BOOT.md`](docs/PARTITIONS-AND-BOOT.md) 与 [`docs/BOOT-FLOW-AND-SCOPE.md`](docs/BOOT-FLOW-AND-SCOPE.md)。
- **启动链**：`bootzpon` 劫持为 `run o;bootzpon`；`o` 链以 `bootm 0x8e000000` 运行 BootWeb，末尾 `bootm 0x88000000` 接手内核；原厂 `bootcmd` 全程不变。
- **内存布局**：内核 FIT 加载 / `bootm` 参数 `0x88000000`（上限 48 MiB），BootWeb 暂存 `0x8e000000`、运行 `0x8f000000`（迁移版 `0x81000000`），内核实际运行 `0x80200000`。
- **写保护**：只保护 `mtd1` block 0–19（`0x0–0x280000`）；BootWeb 镜像窗口 `mtd1` blk14–19（`0x1c0000`，上限 256 KiB，按好块紧凑写），其余分区全部可写。
- **引导入口定位**：`bootm` 先查内置指纹表，未命中则扫描 U-Boot `cmd_tbl` 动态定位，校验失败拒绝引导。

详细内容与其他专题文档见下方链接。

---

## 更多文档

- [`docs/PARTITIONS-AND-BOOT.md`](docs/PARTITIONS-AND-BOOT.md)：分区布局表、启动链与内存布局、写保护范围、固件刷写范围、已知限制
- [`docs/BOOT-FLOW-AND-SCOPE.md`](docs/BOOT-FLOW-AND-SCOPE.md)：原厂启动链反汇编、`bootzpon` 与 `o` 链注入点、方案边界
- [`docs/BOOTZPON-HOOK-PLAN.md`](docs/BOOTZPON-HOOK-PLAN.md)：`bootzpon` 补丁的定位、校验与回退
- [`docs/SAVEENV-HOOK.md`](docs/SAVEENV-HOOK.md)、[`docs/STAGE2-PATCH-NOTES.md`](docs/STAGE2-PATCH-NOTES.md)：Stage 2 细节备注
- [`docs/BRICK-RECOVERY.md`](docs/BRICK-RECOVERY.md)：救砖与串口恢复
- [`docs/PLAN-HX5-FM1PRO.md`](docs/PLAN-HX5-FM1PRO.md)：项目计划与历史记录

## 开源协议

本项目基于 **GNU General Public License v2.0** 发布，见 [LICENSE](LICENSE)。刷机有风险，刷写或还原分区前请先在恢复台下载保存全部分区备份，因操作不当造成的设备损坏需自行承担。
