# ZTE-BootWeb — 网页版 U-Boot 恢复台

**ZTE-BootWeb** 是专为 **`ZX279132`（ZTE G7615 V1 / HX5-FM1Pro，含移动 vid=141、电信 vid=91 CT 版、联通版 vid=141；注：暂不支持 `ZX279133` G7615V2）** 编写的**免拆机、裸机运行**极简引导器与 Web 恢复控制台（类 Breed / 网页不死 U-Boot 体验），以及配套的 Windows / Linux 自动识别免拆安装工具（256 MiB SPI-NAND）。

> 分区布局按 U-Boot env 的 `vid` 自动识别：`155`=HX5、`141`=移动 G7615 或联通 G7615（同 vid 撞号，再读 kernel1/kernel2 ZTE 包头 +0x180 产品串区分：`ZXHN G7610`=联通 48MiB 内核布局，`ZXHN G761x`=标准 40MiB 内核；产品串 G7610 是 ZTE 通用代号，不代表机型是 G7610）、`91`=电信 G7615 V1 CT（kernel1=mtd9 48MiB@0x1700000、kernel2=mtd10 48MiB@0x4700000、framework/dbus 在前、mtd 号序≠地址序）。联通布局（11 分区、mtd 号序=地址序）：kernel1=mtd7 48MiB@0x1700000、kernel2=mtd8 48MiB@0x4700000、framework/framework1=mtd9/10 各 16MiB、plugin_data=mtd11 104MiB。网页「分区刷写」与安装器/刷机工具均按对应布局工作，无需为运营商分别编译镜像。若刷了第三方系统导致 `vid`/产品串读不到、`bootcmd` 被覆盖或识别不准，可在**「分区刷写」页右上角的「分区布局」下拉框**手动切换 自动(vid/产品串)/标准/电信/联通——切换立即刷新下方分区卡片、备份与写回目标（API `POST /api/ptable?set=auto|std|telecom|unicom`），仅本次运行有效、重启后恢复自动识别，且不写 env/flash、不改引导链。

> 相关固件源码仓库：https://github.com/czghzh/openwrt

---

## 核心特性

1. **免拆安装、不动原厂引导主体**：BootWeb（约 50 KiB 裸机 uImage）写入 mtd1 空闲块 blk14–19（首个好块起紧凑写入）；仅补丁 mtd1 blk3/blk4 的 bootzpon 命令名槽与两处指针。原厂 RSA 校验链与 `kernel1` 安装时不做任何改动；驱动层物理块写保护仅覆盖 U-Boot 区（bootrom + U-Boot 代码，含坏块窗口外的 mtd1 全部）——系统刷写与分区刷写均只有 mtd1 不可写，其余分区是否写入由固件包内 DTB 声明的分区布局决定，确认页面逐条列出。
2. **bootzpon 劫持 + env `o` 引导链**：原厂 Stage 2 每次开机先调用 `bootzpon`，补丁后自动执行 `run o;bootzpon`。安装时 `o` 只启 BootWeb；刷入第三方系统后 BootWeb 按固件类型补全读 kernel 段并记入 env `kstart/klen/kmode`，开机直启内核；`run o` 整链失败自动回落原厂路径。`bootcmd` 全程保持原厂值、不受 `do_settings()` 影响；状态全在 env（自带 CRC），不占 mtd6。
3. **镜像窗口免坏块操心**：mtd1 blk14–19（768 KiB），当前镜像上限 256 KiB；固定起点 `0x1c0000` 紧凑写入，`nand_read_skip_bad` 读写两侧对称跳坏块，坏块顺延无需任何记录变量。`bootm` 内存地址按机型指纹自动适配（固化 4 组原厂 dump 指纹，未知构建 fail-closed 拒绝），无需按运营商分别编译镜像。
4. **开箱即用网页恢复台（`http://192.168.1.1/`）**：裸机直接驱动 ZX279132 网络硬件（G7615 含 2.5G + 3×1G LAN）交换机 / PP DMA / MDIO，网线插任意 LAN 口即连；内置轻量 DHCP 与流式 HTTP/TCP 栈，浏览器直传大固件。两步刷写（先只读探测、页面确认后写入）、UBI 就地增量更新（已有健康 UBI 仅擦写 kernel/rootfs/data 卷映射块）、FIT-FDT 运行时动态修补、全部分区流式备份下载、网页自升级（浏览器端 uImage 预检 + 设备端校验 + 单块授权写入逐页回读）、恢复引导原厂 / 卸载 BootWeb / 自定义运行链（o链）在线编辑。
5. **配套安装工具**：Linux 安装器 `zx_bootweb_ctl`（`bootzpon-hook {check|apply|revert}`、BootWeb 安装/重装、字节级回读校验）、Windows 一键刷机 GUI / PowerShell 脚本、Telnet 免拆安装脚本、本地 mock 预览后台。
6. **从 Syzygy 改版引导一键迁移**：`bootweb-migrate.uImage`（0x81000000 基址）写进他的 A/B 槽后，被他的 o 链 `go 81000000 wps` 直接加载执行，检测到 `m6_*` 环境特征即自动改写 `o` 为我们的链并删除其全部变量，重启后即纯本引导方案——无需串口、无需先回原厂。

---

## 界面预览

### 1. Windows 一键刷机工具

![ZTE-BootWeb Windows 一键刷机工具](docs/windows-flasher-ui.png)

### 2. ZTE BootWeb 网页恢复台

![ZTE BootWeb 恢复台](docs/bootweb-ui.png)

---

## 目录结构

```text
ZTE-BootWeb/
├── Makefile                    # 顶层一键构建与打包入口
├── docs/
│   ├── bootweb-ui.png          # ZTE BootWeb 网页恢复台界面截图（本地模拟后台预览）
│   └── windows-flasher-ui.png  # Windows 一键刷机工具界面截图
├── web/                        # 恢复台单页界面源码（构建时经 esbuild 压缩 + gzip 内嵌）
│   ├── index.html / app.css
│   ├── core.js                 # 基础工具（HTTP、CRC32、DOM）
│   └── app.js                  # 页面逻辑（刷写检测、备份、还原、自升级）
├── tools/
│   ├── page.py                 # 合并压缩网页资源，产出单页 HTML
│   └── mk_webinc.py            # 将页面 gzip 后生成为 C 头 web.inc
├── bootweb/                    # AArch64 裸机恢复控制台与控制工具源码
│   ├── start.S                 # 入口上下文保存、栈切换、BSS 清零、Cache/Timer 汇编原语
│   ├── bootweb.ld              # 链接脚本（标准版基址 0x8f000000）
│   ├── bootweb-migrate.ld      # 迁移版链接脚本（基址 0x81000000，兼容 Syzygy o 链 go 跳转）
│   ├── main.c                  # 引导控制、3 秒物理按键检测窗、委托引导交接、FIT 加载跳转
│   ├── hw.h / hw.c             # SPIFC SPI-NAND 驱动、GPIO/LED、UART0、CRC32/SHA-1、写保护白名单
│   ├── ubi_flash.c             # UBI 扫描/就地更新、固件探测、FIT-FDT 动态修补、env 引导方式管理、BootWeb 自升级
│   ├── eth_httpd.c             # PP/Switch/MDIO 裸机网卡驱动 + ARP/ICMP/DHCP/TCP/HTTP 服务
│   ├── eth_zx279132_hw.h       # ZX279132 (G7615) 交换机/MDIO/2.5G PHY 硬件初始化
│   ├── mkimage_standalone.py   # 生成带 64 字节 Legacy uImage 头的镜像（128 KiB 对齐填充）
│   ├── install_from_telnet.py  # Linux 下通过原厂 Telnet 免拆安装与分区备份脚本
│   └── ctl/
│       ├── zx_bootweb_ctl.c    # 设备端管理与安装工具（支持 OEM 与 OpenWrt）
│       └── zte-boot            # OpenWrt 系统内快捷命令封装脚本
└── windows-flasher/            # Windows / Linux 免拆高速推送安装器源码
    ├── zx_recv.c               # 注入至设备内存的零依赖 AArch64 TCP 文件接收器
    ├── flasher_core.c / .h     # 核心安装流程（出站 TCP 推包，规避 Windows 防火墙入站拦截）
    ├── win_main.c              # Windows 原生 Win32 GUI 客户端源码
    ├── linux_cli.c             # Linux 命令行安装客户端源码
    ├── gen_embed.py            # 将 bootweb-g7615.uImage / zx_bootweb_ctl / zx_recv 打包内嵌为 C 头文件
    ├── flash-zte-bootweb.ps1   # Windows 纯 PowerShell 备选安装脚本
    ├── 一键刷机.bat            # Windows 一键启动脚本批处理
    └── 使用说明.txt            # 打包随附的用户中文说明
```

---

## 使用方法

### 第一步：免拆刷入 BootWeb 引导（约 20~25 秒）

准备工作：
1. 网线连接电脑与设备任意 LAN 口（电脑网卡设为自动获取 IP，或手动配置 `192.168.1.100/24`）。
2. 开启设备原厂 Telnet（默认地址 `192.168.1.1:23`，默认账号 `root`，密码 `Zte521`）。

> 本工具仅将 BootWeb 写入 mtd1 空闲块 blk14–19（首个好块起紧凑写入）并打 bootzpon 名槽补丁，不刷写大固件，保留底层启动保护。

#### 方式 A：Windows 一键刷机工具（推荐）

从源码编出的发布压缩包 `dist/ZTE-BootWeb-Windows刷机工具.zip` 解压后：
- **图形界面**：双击 `ZTE-BootWeb刷机工具.exe`，确认 IP/账号后按需勾选 **「刷入后自动重启进入 BootWeb 网页台」**（默认**不勾选**，刷完先不重启，便于验证）与 **「刷入时劫持 bootzpon」**（默认勾选），再点击 **「一键刷入 BootWeb 引导」**。工具还提供独立的 **「检测劫持状态 / 单独打入 / 撤销」** 三个按钮（详见 `docs/BOOTZPON-HOOK-PLAN.md`）。
- **脚本备选**（若安全软件拦截未签名 `.exe`）：双击 **`一键刷机.bat`** 按提示回车执行（询问刷入后是否自动重启，默认 **N**；是否劫持 bootzpon，默认 Y）；主菜单另有 `[4]` 检测劫持 / `[5]` 单独打入 / `[6]` 撤销。

安装完成后设备**默认不重启**，停留在当前系统便于验证；确认无误后再按「第三步」手动进入 BootWeb（执行 `zte-boot bootweb && reboot`，或回到工具点击「原厂重启进 BootWeb」），约 **20~25 秒**后进入 `http://192.168.1.1/`。若希望刷完自动重启，勾选/回答 Y 即可。

#### 方式 B：Linux 安装脚本

先编译生成产物（见下文编译章节），再运行 Telnet 安装脚本（默认会先备份 `mtd1`~`mtd6` 至 `bootweb/backups/`，再安装并重启进入网页恢复台）：

```bash
python3 bootweb/install_from_telnet.py --host 192.168.1.1
```

常用可选参数：`--port 23`、`--user root`、`--password Zte521`、`--skip-backup`、`--ubi <factory-ubi.bin>`、`--no-reboot`。

（Linux C 安装器的对应命令为 `flasher-linux-cli install [host] [port] [--no-reboot]`，加 `--no-reboot` 即只写入不重启。）

---

### 第二步：在 BootWeb 网页刷入系统固件

1. 在浏览器打开 **`http://192.168.1.1/`**（如首次安装完工具已自动弹出，可直接使用）。
2. **【首次刷机建议】** 如需留存原厂系统各分区，请先在页面下方 **「全部分区备份下载」** 逐个下载原厂分区备份（尤其是即将被覆盖的 `mtd8` ~ 末尾分区）。
3. 在 **「系统刷写」** 区域选择 OpenWrt 固件文件（支持 `*-squashfs-sysupgrade.bin` 或 `*-squashfs-factory-ubi.bin`），点击 **「上传固件」**。设备端将自动识别固件类型与分区布局，页面展示识别结果、当前布局与本次写入覆盖的原厂分区；确认无误后点击 **「确认写入」**（未上传或检测未通过时按钮保持禁用）。
4. 等待进度条走完并提示写入校验完成后，点击 **「立即重启设备」**，等待约 **55~65 秒**即可进入新系统。

> **注意**：首次刷入 OpenWrt 时会自动将 `kernel2` 及之后的原厂后端应用分区整理为单一连续 UBI 区（刷写没有分区白名单，唯一不可写的是底层引导 `mtd1`；本次会覆盖哪些分区以确认页面逐条展示为准）；如后续想回到原厂系统，可在恢复台下方 **「分区还原与原厂系统」** 展开上传还原原厂分区备份后切回或卸载恢复原厂引导（详见下文第五步）。

---

### 第三步：日常如何再次进入 BootWeb 恢复台

当系统正常运行时，随时可通过以下任意一种方式回到 `http://192.168.1.1/` 恢复页（约 **20~25 秒**就绪）：

- **物理按键方式 1（推荐，免卡针）**：
  先按住机身侧面的 **WiFi (WLAN) 键** 或 **LED 指示灯键** 再接通电源，等待约 **17 秒**看到红色故障灯（`LOS`/`FAULT`）高频快闪时松开手即可进入。
- **物理按键方式 2（Reset 复位键）**：
  原厂 U-Boot 在通电前几秒检测到 `Reset` 键会尝试 TFTP 拉取 `upgrade.bin` 而阻塞启动，因此使用 `Reset` 键时请**先通电等待 4~5 秒**（待电源绿灯亮起），再按住 `Reset` 键直至红灯快闪时松开。
- **命令行方式**：
  在 OpenWrt SSH / 串口中执行：
  ```sh
  zte-boot bootweb && reboot
  ```

---

### 第四步：升级 BootWeb 自身

- **网页端升级（推荐）**：进入 `http://192.168.1.1/`，在 **「更新 BootWeb」** 区域选择新版镜像（体积在 `4 KiB ~ 256 KiB` 之间），点击 **「上传并更新 BootWeb」**，提示校验写入成功后点击「立即重启设备」即可进入新版恢复台。
  加载基址不做限制：o 链 `bootm` 全程认镜像头（loados 按头搬运、跳头内入口），标准版（0x8f000000）与迁移版（0x81000000）可随意互换升级，均无需改动任何环境变量。
- **OpenWrt 命令行升级**：
  ```sh
  zx_bootweb_ctl update-bootweb /tmp/bootweb-g7615.uImage
  ```

---

### 第五步：分区备份还原与原厂系统启动 / 卸载

安装阶段不会改动引导与后端分区（`mtd1` 仅 bootzpon 补丁与镜像窗口两处例外）。系统刷写没有分区白名单——唯一不可写的是 `mtd1`，实际覆盖范围由固件包内 DTB 声明的分区布局决定，页面确认时逐条列出。如需手工覆盖，「分区刷写」对除 `mtd1` 外的任意分区都可直接上传写回。

1. **未刷入 OpenWrt 时自动引导原厂系统**：
   - 若用户尚未刷入 OpenWrt（或已还原原厂分区），后续断电或正常重启设备时 BootWeb 会自动检测到原厂 `kernel1` 有效并直接引导进入原厂系统（通电时按住 WiFi / WPS / LED 键仍可随时回到 BootWeb 恢复台）。
2. **还原原厂后端分区（可展开/叠合批量上传）**：
   - 若此前已刷入 OpenWrt（原厂后端分区已被整理为 UBI），请在 **「分区还原与原厂系统」** 区域点击展开 **`▶ 展开原厂分区还原列表`**。
   - 按行逐个选齐被覆盖分区的原厂备份文件（网页恢复台对应为 `mtd8~mtd11`）后，点击底部唯一的 **「上传并还原」** 按钮（未选齐时按钮保持禁用），BootWeb 将按顺序直接擦写覆盖原有 UBI 头并逐页校验写回原厂格式（无需预先手动还原 UBI 格式）。
3. **彻底卸载 BootWeb（恢复原厂引导）**：
   - 若原厂后端分区已被 OpenWrt 覆盖，请先按上一步还原原厂分区备份；未刷入 OpenWrt 或已还原原厂分区时，重启设备 BootWeb 检测到原厂 `kernel1` 有效会自动引导进入原厂系统。
   - **「卸载 BootWeb 并恢复原厂引导」**：校验原厂 `kernel1` 头完好后，自动恢复原厂 U-Boot 环境变量（不擦除 `mtd6`），重启后彻底卸载 BootWeb 并回到原厂系统（网页不再提供单次「引导进入原厂系统」按钮）。

---

### 从 Syzygy 改版引导（M6.x-OPEN）一键迁移

已刷他人改版引导（Syzygy `o=run m6_a; run m6_b` 双槽方案）的设备，无需串口、无需先还原原厂：

1. 下载 Release 中的 **`bootweb-migrate.uImage`**（0x81000000 基址，与他的 `go 81000000` 写死跳转一致；标准版基址不同、塞进去会跳空地址，勿用）。
2. 在他的恢复台分区刷写界面（或任何能写 mtd1 镜像窗口的方式），将其写入他的 A 槽（blk14 起，`0x1c0000`）。
3. 重启。开机他的 o 链照常 `bootm start/loados` 把迁移镜像加载到 0x81000000 并 `go` 过去，argv 携带的 `"wps"` 触发迁移：BootWeb 检测到 env 的 `m6_*` 特征后，自动把 `o` 重写为我们的链、删除他全部 `m6_*` 变量（`bootcmd` 原厂值与 bootzpon 补丁不动），随后自动重启。
4. 重启后即纯本方案引导；因尚未记录已装系统，设备自动进入 `http://192.168.1.1/` 网页恢复台，直接刷入 OpenWrt 即可。此后可随时用 `bootweb-g7615.uImage` 网页自升级换回标准版。

> 迁移只写 env（自带 CRC 逐页回读校验）与镜像窗口，不触碰 kernel1 与后端分区；`run o` 万一失败仍落原厂 `bootcmd` 兜底。

> **迁移是可逆的**：迁移只覆盖他的 A 槽（blk14–15），B 槽（blk17–18）原样保留。想回到他的引导时，在恢复台 **「原厂引导与卸载 BootWeb」** 区域点 **「恢复 Syzygy 改版引导」**：BootWeb 校验 B 槽镜像完好（头/数据 CRC + 0x81000000 基址）后复制回 A 槽，并重建他的 `o=run m6_a; run m6_b` 与全部 `m6_*` 变量（删除本引导的状态变量），自动重启即回到他的引导系统。注意 A 槽迁移后是本引导自己的镜像（基址相同、无法区分），所以还原只认 B 槽作源。

> **也支持从零安装他家引导**：在上述按钮旁选择他家发布的 bootweb 镜像文件再点「恢复 Syzygy 改版引导」，即走「全新安装」——镜像经完整 uImage 校验后写入 A/B 双槽（跳坏块紧凑写，与他家 U-Boot 读取路径对称，任一槽成功即可用）并重建他的 env，此前从未装过他家引导的设备同样适用。

---

## 从源码编译

### 编译依赖（Ubuntu / Debian 示例）

```bash
sudo apt update
sudo apt install -y build-essential python3 gcc-aarch64-linux-gnu gcc-mingw-w64-x86-64
```

### 一键编译与打包

在仓库根目录执行：

```bash
make dist
```

构建完成后将在 `dist/` 目录下生成以下文件：
- `dist/bootweb-g7615.uImage` —— `ZX279132`（G7615 / HX5-FM1Pro）BootWeb 裸机镜像，标准版基址 0x8f000000（可用于网页自升级或命令行更新）
- `dist/bootweb-migrate.uImage` —— 迁移版镜像，基址 0x81000000 的 Syzygy o 链兼容版（见上文迁移小节；日常安装用标准版）
- `dist/ZTE-BootWeb-Windows刷机工具.zip` —— Windows 一键刷机工具完整发布包（已内嵌镜像并自动识别机型）
- `dist/zx_bootweb_ctl` —— 设备端管理工具（静态链接，同时兼容原厂内核与 OpenWrt）
- `dist/zx_bootweb_ctl_openwrt` —— OpenWrt 系统精简版管理工具

> 如需与 OpenWrt 工具链动态链接以进一步减小 `zx_bootweb_ctl_openwrt` 体积，可在编译时指定 `LINUX_CC`：
> ```bash
> make -C bootweb clean all LINUX_CC=/path/to/aarch64-openwrt-linux-musl-gcc
> ```

### GitHub Actions 自动构建 / 发布

仓库内置 `.github/workflows/build-release.yml`，在 GitHub 仓库 **Actions** 页手动触发（Run workflow）即可在云端编译，无需本地工具链。触发时可按需勾选 / 填写：

| 输入项 | 作用 |
|---|---|
| `upload_artifacts`（默认开） | 把 `dist/` 全部产物上传到本次运行的 Artifacts，可在运行详情页下载 |
| `publish_release`（默认关） | 发布 GitHub Release，并把 `dist/` 全部文件作为附件 |
| `version` | 版本号（如 `v2.0.1`）；发布时留空则自动生成 `v0.0.<运行号>` |
| `release_body` | Release 说明文本；留空时优先读 `docs/RELEASE_NOTES.md`，再退回最近一次 tag 以来的 `git log` |
| `prerelease`（默认关） | 标记为预发布版本 |

流水线会自动安装 aarch64 / mingw-w64 交叉编译器与 Node.js（页面 esbuild 压缩），执行 `make dist`，并校验 uImage 的魔数 / 头 CRC / 数据 CRC / 128 KiB 对齐后才继续上传或发布。仅「上传 Artifacts」与「发布 Release」两项由开关控制，编译始终执行。

---

## 技术原理与闪存写保护范围

### 1. `ZX279132`（G7615 / HX5-FM1Pro，256 MiB SPI-NAND）

| 区域 / 分区 | 偏移范围 | 大小 | BootWeb 权限与用途 |
| --- | --- | --- | --- |
| `u-boot` 代码与补丁段 (`mtd1`) | `0x00000000 .. 0x00280000` | 2.5 MiB | 整体只读保护，仅两处例外：blk3/blk4 bootzpon 名槽与指针补丁（严格上下文定位 + 整块回读校验）；blk14–19 为 BootWeb 镜像窗口（单块临时授权写入） |
| `u-boot` 环境变量 (`mtd1+0x280000`) | `0x00280000 .. 0x00300000` | 512 KiB | 含坏块备块；存放 `o/kstart/klen/kmode/zmode/zflags` 引导状态，`bootcmd` 保持原厂值 |
| `others` / `parameter_tags` / `wlan` / `usercfg` (`mtd2~mtd5`) | `0x00300000 .. 0x01100000` | 14 MiB | 支持网页备份下载（含 Wi-Fi 校准与 MAC/SN）；无写入限制——系统刷写按固件 DTB 声明覆盖，「分区刷写」可直接上传写回 |
| `middle` (`mtd6`) | `0x01100000 .. 0x01700000` | 6 MiB | 当前方案**不再使用**（BootWeb 在 mtd1 blk14–19、状态在 env）；无写入限制——系统刷写按固件 DTB 声明覆盖，「分区刷写」可写回 |
| `kernel1` (`mtd7`) | `0x01700000 .. 0x03F00000` | 40 MiB | 原厂主系统分区，支持网页备份下载；无写入限制——是否被系统刷写覆盖取决于固件 DTB 声明，「分区刷写」可直接写回 |
| 统一 OpenWrt UBI 区 (`mtd8~mtd11`) | `0x03F00000 .. 0x10000000` | 193 MiB | 刷机前支持逐个下载 `kernel2`/`osgi1`/`osgi2`/`plugin_data` 备份；首次刷入 OpenWrt 时自动整理为单一连续 UBI（自动跳过硬件坏块） |

> **写保护策略**：全片只保护 U-Boot 代码段（`mtd1` 前 `0x280000`，即 block 0–19），其余分区（含 `mtd1` env 尾块 20–23）全部可写。仅两处单块例外允许改写 U-Boot 段：`blk3/blk4` 的 bootzpon 名槽、自升级用的 `blk14–19` 镜像窗口。系统刷写覆盖范围由固件包内 DTB 声明的分区布局决定、确认页面如实列出；「分区刷写」对除 u-boot 外的任意分区都可直接上传写回，无解锁门槛、无 middle/UBI/kernel 分区区分——标准布局与电信布局统一适用。

### 2. 原厂 Stage 2 启动链与方案边界（`bootzpon` 预读 `kernel1`）

原厂 Stage 2 开机并不是直接执行 `bootcmd`，而是先 `run_command("bootzpon", 0)`（VA `0x88011724`）。`bootzpon` 命令处理函数 `0x88003b18` → `0x88003a28` → `0x880039c8` 内部先通过 `0x88005170` 读 flash、`0x880053f0` 把 `kernel1` 解析/解密/装载到 `0x88000000`（FIT 位于 `0x88000240`），随后才执行 `do_settings()`（`0x880056c8`）并 `getenv("bootcmd")` → `run_command(bootcmd)`。`bootcmd` 里的 `bootm 0x88000240#conf@132SG` 只是启动已经装好的 FIT，不负责读 `kernel1`；预读/解析失败时 `bootzpon` 直接返回，`bootcmd` 根本不会执行。

因此本方案是“保留原厂 Stage 2 + 原厂 `kernel1` 格式”的共存/最小改动路线：

- **需要**：`mtd1` 原厂 Stage 2 保留（仅改 blk3 的 `bootzpon` 16 字节字符串槽 + blk4 的两处 u64 指针）；`mtd7 kernel1` 保持原厂 ZTE 容器头（`0x99999999/44444444/55555555/AAAAAAAA`、扩展头、`+0x240` FIT）；原厂 mtd 分区布局不变（BootWeb 在 mtd1 blk14–19、OpenWrt UBI 从 mtd8 起）。
- **不支持**：替换 `mtd1` 的第三方 U-Boot（如 Syzygy 的 `bootmeta`/双槽/自建 `kernel@0xd00000` 布局）；擦除/覆盖 `kernel1` 或把裸 FIT/第三方内核直接写入 `kernel1`；任意重分区；卸载时自动恢复已被覆盖的原厂后端分区。
- **可以**：原厂后端分区（如 mtd9 ~ mtd11）被 UBI 覆盖时，BootWeb 仍能自己从 mtd8+ UBI kernel 卷读 OpenWrt 内核并启动（原厂系统此时不完整，回原厂需先刷回原厂分区备份）。

详细反汇编流程、格式字段与逐项边界见 [`docs/BOOT-FLOW-AND-SCOPE.md`](docs/BOOT-FLOW-AND-SCOPE.md)。

---

### 3. 内存地址角色说明（看串口日志不再混淆）

`bootm <地址>` 的参数是 **FIT 镜像在内存中的暂存位置**，不是内核运行地址——U-Boot 从该地址解析 FIT、取 kernel 节点的 `load`/`entry`，再把内核搬运/解压到 `load` 处执行。实测 `zte_g7615-cmcc` 固件的 FIT 中 `kernel-1` 的 `load = entry = 0x80200000`。四个易混地址：

| 地址 | 角色 | 来源 |
|---|---|---|
| `0x88000000` | nand read 暂存 kernel FIT + `bootm` 参数 | BootWeb `FIT_LOAD_ADDR` |
| `0x80200000` | 内核实际 `load`/`entry` | 固件 FIT 写死 |
| `0x8f000000` | 原厂 env `bootm 0x8f000000`，也是 BootWeb 链接原点 | 原厂 / `bootweb.ld` |
| `0x88000240` | 原厂 `bootm 0x88000240#conf@132SG`（ZTE 头 `+0x240` 之后的 FIT） | 原厂 U-Boot |

`0x88000000` 与原厂 Stage2 预读 kernel1 的落点相同，但不冲突：原厂把 kernel1 解成 FIT 后头在 `+0x240`，由 `bootm 0x88000240` 消费；BootWeb 装的裸 FIT 头直接在 `0x88000000`，由 `o` 链末尾的 `bootm 0x88000000` 消费，两者按各自 bootm 地址解析。`FIT_MAX_SIZE = 48 MiB`，`0x88000000 + 0x3000000 = 0x8b000000`，其上依次是 force-web magic `0x8df00000`、BootWeb uImage 暂存 `0x8e000000`、BootWeb 运行区 `0x8f000000`、上传缓冲 `0x90000000`、合成 UBI `0x96000000`，互不重叠；内核运行的 `0x80200000`（32 MiB 处）远在其下，也不冲突。

---

## 开源协议与免责声明

本项目基于 **GNU General Public License v2.0**（详见 [LICENSE](LICENSE)）开源发布。刷机存在一定风险，请在刷写任何固件或还原分区前务必先在网页恢复台下载保存全部分区备份；因个人操作不当造成的设备损坏需自行承担责任。
