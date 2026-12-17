# ZTE-BootWeb — 网页版 U-Boot 恢复台

**ZTE-BootWeb** 是专为 **`ZX279131`（ZTE F7610 / F7610U / F4610U / F7610M0）** 与 **`ZX279132`（ZTE G7615 / HX5-FM1Pro，注：暂不支持 `ZX279133` G7615V2）** 编写的**免拆机、裸机运行**极简引导器与 Web 恢复控制台（类 Breed / 网页不死 U-Boot 体验），以及配套的 Windows / Linux 自动识别免拆安装工具（256 MiB SPI-NAND）。

> 相关固件源码仓库：https://github.com/czghzh/openwrt

---

## 本轮主要更新

1. **两步刷写流程（先检测、后写入）**：
   - 固件「上传」与「写入」拆分为两步：上传后先在设备端只读探测固件（包类型 / 是否含独立 kernel 分区 / 设备树声明的分区布局），页面以高亮行展示识别结果、当前分区布局与本次写入将覆盖的原厂 `mtd` 分区，确认无误后再点「确认写入」。
   - 引导方式随检测结果联动：固件含独立 kernel 分区时默认「委托 bootcmd」且可改；kernel 位于 UBI 内时锁定「BootWeb 读内存引导」不可选。
   - **内存引导 bootm 地址按机型自动适配**：HX5-FM1Pro 与移动 / 电信 / TELECOM2 G7615 同为 `SOC_ZX279132`、共用 `bootweb-g7615.uImage`，但各原厂 U-Boot 的 `bootm` 命令表地址不同。BootWeb 从原厂 dump 固化了 4 组地址指纹，运行时逐组比对 gd 附近的重定位偏移，三指针 + 两段字符串全部吻合才跳转（未知构建直接拒绝，fail-closed），无需按运营商分别编译镜像。
   - **内存地址角色说明（看串口日志不再混淆）**：`bootm <地址>` 的参数是 **FIT 镜像在内存中的暂存位置**，不是内核运行地址——U-Boot 从该地址解析 FIT、取 kernel 节点的 `load`/`entry`，再把内核搬运/解压到 `load` 处执行。实测 `zte_g7615-cmcc` 固件的 FIT 中 `kernel-1` 的 `load = entry = 0x80200000`。四个易混地址：

     | 地址 | 角色 | 来源 |
     |---|---|---|
     | `0x8c000000` | nand read 暂存 kernel FIT + `bootm` 参数 | BootWeb `FIT_LOAD_ADDR` |
     | `0x80200000` | 内核实际 `load`/`entry` | 固件 FIT 写死 |
     | `0x8f000000` | 原厂 env `bootm 0x8f000000`，也是 BootWeb 链接原点 | 原厂 / `bootweb.ld` |
     | `0x88000xxx` | 原厂 `bootcmd_orig` 的 `bootm 0x88000xxx#conf@132SG`（do_settings 每次改写） | 原厂 U-Boot |

     `0x8c000000` 是刻意选的空闲区：`FIT_MAX_SIZE = 31 MiB`，`0x8c000000 + 0x1f00000 = 0x8df00000` 正好接上 force-web magic，其上依次是 BootWeb uImage 暂存 `0x8e000000`、BootWeb 运行区 `0x8f000000`、上传缓冲 `0x90000000`、合成 UBI `0x96000000`，互不重叠；内核运行的 `0x80200000`（32 MiB 处）远在其下，也不冲突。原厂的 `0x8f000000` / `0x88000xxx` 只是原厂引导自身 FIT 的位置，与我们的 kernel 读取地址无关。
2. **委托 bootcmd 引导（独立 kernel 分区机型）**：
   - 刷写时自动改写 U-Boot `bootcmd`：在启动 BootWeb **之前**插入按内核分区固定长度的 `nand read`（换内核/重刷后每次开机重新读取，无需再改 env），BootWeb 校验通过后直接交回 `bootm` 已预读到内存的内核；委托位持久化在 `zxbw` 状态区。
   - 启动安全兜底：每次开机只读校验 env 中委托链是否已生效，未生效（刚写入待下次 / 写失败 / 被外部改回）时本次仍由 BootWeb 自己读内核引导；「启动已安装系统」路径同样兜底，两条启动路径均闭环，不会落回异常的原厂 bootcmd。
   - env 写入时机收敛：仅在刷写确认时写入引导方式相关 env，开机与日常操作只读不写。
3. **UBI 就地更新（免全量重建）**：
   - 取消手动「重建 UBI」按钮：首次刷机自动建区；已有健康 UBI（卷表 CRC + 卷名匹配校验通过）时仅擦写 `kernel`/`rootfs`/`data` 卷映射的物理块并清空 `rootfs_data`，二次刷机擦写量远小于全量重建；布局或卷不兼容时自动回退全量重建。
4. **镜像与网页瘦身**：
   - 网页资源经 esbuild 压缩（JS/CSS minify）后 gzip 内嵌（56.6 KB → 19 KB，约 33%），HTTP 响应带 `Content-Encoding: gzip`。
   - `bootweb-g7615.uImage` 以 `0xFF`（NAND 擦除态）补齐至 128 KiB 整数倍，头部记录真实 payload 大小与 CRC，实际本版镜像恰为 128 KiB 整。
5. **BootWeb 自升级浏览器端预检**：
   - 选择升级镜像时即在浏览器本地解析 uImage 魔数 / 头 CRC / 数据 CRC / 体积范围，任何一项不通过直接提示原因且禁止上传；设备端原有 8 项校验与试写预检保持不变。
6. **安装后默认不重启**：图形工具复选框默认不勾选、PowerShell 询问默认 N，安装完成先停在原系统便于检查验证；需要重启进 BootWeb 时勾选/回答 Y 即可（CLI 对应去掉 `--no-reboot`）。不重启时工具会给出手动进入 BootWeb 的指引。
7. **卸载与初装链收敛**：
   - 网页移除「引导进入原厂系统（保留 BootWeb）」按钮及 `/api/boot_oem` 路由，侧栏「启动已安装系统」改走 `/api/reboot`；
   - 卸载「卸载 BootWeb 并恢复原厂引导」新增勾选框选择是否同时还原 bootzpon 劫持（默认勾选，失败不阻塞卸载）；还原原厂 env 时删除 `o`/`boff`/`kstart`/`klen`/`kmode`/`zmode`/`zflags`，**不擦除 mtd6**；
   - 引导链位于 env `o`，`bootcmd` 全程保持原厂值：安装时 `o` 只启 bootweb，刷入第三方系统后由 bootweb 按内核类型补全读 kernel + bootm kernel；原厂 Stage 2 的 `bootzpon` 被劫持为 `run o;bootzpon`。方案详见 [`docs/BOOTZPON-HOOK-PLAN.md`](docs/BOOTZPON-HOOK-PLAN.md)。

---

## 界面预览

### 1. Windows 一键刷机工具

![ZTE-BootWeb Windows 一键刷机工具](docs/windows-flasher-ui.png)

### 2. ZTE BootWeb 网页恢复台

![ZTE BootWeb 恢复台](docs/bootweb-ui.jpg)

---

## 核心特性

1. **免拆安装、零变砖写保护**：
   - 不替换原厂 RSA 校验链中的引导主体，仅将约 `50 KiB` 的裸机 `bootweb.uImage` / `bootweb-g7615.uImage` 写入 `mtd1` 空闲块 blk14–19（首个好块），引导链放 env `o` 变量；劫持 Stage 2 的 `bootzpon` 字符串槽执行 `run o;bootzpon`，`bootcmd` 保持原厂值不受 `do_settings()` 影响。不修改验签区、不使用 `.flags` 护栏。
   - 内核与闪存驱动内置物理块写保护白名单，严格禁止擦写引导主体、`others`、`parameter-tags`/`parameter_tags`（设备参数）、`wlan`（Wi-Fi 校准）、`usercfg`（原厂配置）与 `kernel1`（原厂主系统）。
2. **开箱即用网页恢复台（`http://192.168.1.1/`）**：
   - 裸机直接驱动 **`ZX279131` / `ZX279132`（含 G7615 2.5G + 3×1G LAN）** 交换机 / PP DMA / MDIO（自动清除原厂 U-Boot 对 PHY 设置的掉电标志），网线插入任意 LAN 口即可连接。
   - 内置轻量 DHCP 服务（自动为电脑下发 `192.168.1.100/24`）及流式 HTTP / TCP 栈，支持浏览器直接上传大容量固件。
3. **UBI 布局自动整理 + 运行时设备树兼容**：
   - 首次刷机时自动将原厂拆分的多段后端应用/数据分区整理为完整连续的大 UBI 分区（`ZX279131` 为 **201.5 MiB**，`G7615` 为 **193 MiB**）；已存在健康 UBI 时就地增量更新（仅擦写 kernel/rootfs/data 卷映射块），无需全量重建。
   - 同时内置 **运行时 FIT-FDT 动态修补**：即使刷入按旧版分区表打包的固件，BootWeb 也会在加载进内存引导时自动修补设备树分区的长度与节点，并重算外层 FIT 哈希（CRC32 + SHA-1）。
4. **网页自升级与全部分区单独备份**：
   - 内置 **「更新 BootWeb」** 卡片：上传新版 `bootweb.uImage`（`G7615` 对应 `bootweb-g7615.uImage`）时自动执行 8 项安全校验（体积范围、Legacy `uImage` 魔数、头/数据 CRC32、加载/入口地址 `0x8f000000`、ARM64 Standalone 类型与镜像标识），仅刷写恢复引导块并保留状态分区，支持一键重启直接体验新版。
   - 内置全部分区单独流式打包下载（含引导/校准分区与原厂系统/插件分区：`ZX279131` 为 `mtd0`~`mtd12`，`G7615` 为 `mtd1`~`mtd11`），首次刷机及「重建 UBI」前可随时逐个下载保存本地备份。

---

## 目录结构

```text
ZTE-BootWeb/
├── Makefile                    # 顶层一键构建与打包入口
├── docs/
│   ├── bootweb-ui.jpg          # ZTE BootWeb 网页恢复台实拍截图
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
│   ├── bootweb.ld              # 链接脚本（加载/运行基址 0x8f000000）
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
    ├── gen_embed.py            # 将 bootweb.uImage / bootweb-g7615.uImage / zx_bootweb_ctl / zx_recv 打包内嵌为 C 头文件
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

> 本工具仅将 BootWeb 写入空闲 `mtd6` 并设置保护性 U-Boot 启动项，不刷写大固件，保留底层启动保护。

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

> **注意**：首次刷入 OpenWrt 时会自动将 `kernel2` 及之后的原厂后端应用分区整理为单一连续 UBI 区（原厂主系统 `kernel1` 与底层引导仍只读保留）；如后续想回到原厂系统，可在恢复台下方 **「分区还原与原厂系统」** 展开上传还原原厂分区备份后切回或卸载恢复原厂引导（详见下文第五步）。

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

- **网页端升级（推荐）**：进入 `http://192.168.1.1/`，在 **「更新 BootWeb」** 区域选择新版镜像（`ZX279131` 机型为 `bootweb.uImage`，`ZX279132` `G7615 / HX5-FM1Pro` 机型为 `bootweb-g7615.uImage`，体积均在 `4 KiB ~ 256 KiB` 之间），点击 **「上传并更新 BootWeb」**，提示校验写入成功后点击「立即重启设备」即可进入新版恢复台。
- **OpenWrt 命令行升级**：
  ```sh
  # ZX279131 (F7610 / F7610U / F4610U / F7610M0)
  zx_bootweb_ctl update-bootweb /tmp/bootweb.uImage
  # ZX279132 (G7615 / HX5-FM1Pro)
  zx_bootweb_ctl update-bootweb /tmp/bootweb-g7615.uImage
  ```

---

### 第五步：分区备份还原与原厂系统启动 / 卸载

`bootrom`、`u-boot`、配置校准分区及原厂主系统 `kernel1`（`ZX279131` 为 `mtd0 ~ mtd7`；`G7615` 为 `mtd0 ~ mtd6`）始终保持只读保护且未被改动，回原厂无需还原这些分区。

1. **未刷入 OpenWrt 时自动引导原厂系统**：
   - 若用户尚未刷入 OpenWrt（或已还原原厂分区），后续断电或正常重启设备时 BootWeb 会自动检测到原厂 `kernel1` 有效并直接引导进入原厂系统（通电时按住 WiFi / WPS / LED 键仍可随时回到 BootWeb 恢复台）。
2. **还原原厂后端分区（可展开/叠合批量上传）**：
   - 若此前已刷入 OpenWrt（原厂后端分区已被整理为 UBI），请在 **「分区还原与原厂系统」** 区域点击展开 **`▶ 展开原厂分区还原列表`**。
   - 按行逐个选齐被覆盖分区的原厂备份文件（F7610 / F7610M0 为 `mtd8~mtd11`；F7610U / F4610U 为 `mtd8~mtd12`；G7615 网页恢复台对应为 `mtd7~mtd10`）后，点击底部唯一的 **「上传并还原」** 按钮（未选齐时按钮保持禁用），BootWeb 将按顺序直接擦写覆盖原有 UBI 头并逐页校验写回原厂格式（无需预先手动还原 UBI 格式）。
3. **彻底卸载 BootWeb（恢复原厂引导）**：
   - 若原厂后端分区已被 OpenWrt 覆盖，请先按上一步还原原厂分区备份；未刷入 OpenWrt 或已还原原厂分区时，重启设备 BootWeb 检测到原厂 `kernel1` 有效会自动引导进入原厂系统。
   - **「卸载 BootWeb 并恢复原厂引导」**：校验原厂 `kernel1` 头完好后，自动恢复原厂 U-Boot 环境变量（不擦除 `mtd6`），重启后彻底卸载 BootWeb 并回到原厂系统（网页不再提供单次「引导进入原厂系统」按钮）。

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
- `dist/bootweb.uImage` —— `ZX279131`（F7610 / F7610U / F4610U / F7610M0）BootWeb 裸机镜像（可用于网页自升级或命令行更新）
- `dist/bootweb-g7615.uImage` —— `ZX279132`（G7615 / HX5-FM1Pro）专用 BootWeb 裸机镜像
- `dist/ZTE-BootWeb-Windows刷机工具.zip` —— Windows 一键刷机工具完整发布包（已内嵌双镜像并自动识别机型）
- `dist/zx_bootweb_ctl` —— 设备端管理工具（静态链接，同时兼容原厂内核与 OpenWrt）
- `dist/zx_bootweb_ctl_ponwrt` —— OpenWrt 系统精简版管理工具

> 如需与 OpenWrt 工具链动态链接以进一步减小 `zx_bootweb_ctl_ponwrt` 体积，可在编译时指定 `LINUX_CC`：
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

流水线会自动安装 aarch64 / mingw-w64 交叉编译器与 Node.js（页面 esbuild 压缩），执行 `make dist`，并校验两个 uImage 的魔数 / 头 CRC / 数据 CRC / 128 KiB 对齐后才继续上传或发布。仅「上传 Artifacts」与「发布 Release」两项由开关控制，编译始终执行。

---

## 技术原理与闪存写保护范围

### 1. `ZX279131`（F7610 / F7610U / F4610U / F7610M0，256 MiB SPI-NAND）

| 区域 / 分区 | 偏移范围 | 大小 | BootWeb 权限与用途 |
| --- | --- | --- | --- |
| `bootrom` | `0x00000000 .. 0x00020000` | 128 KiB | **严格只读**，硬件擦写函数拒绝访问（F7610U / F4610U 为 `mtd0`，F7610 / F7610M0 原厂为 `mtd13`） |
| `u-boot` 代码段 (`mtd1`) | `0x00020000 .. 0x000C0000` | 640 KiB | **严格只读**，保留原厂安全引导主体 |
| `u-boot` 环境变量 (`mtd1+0xA0000`) | `0x000C0000 .. 0x00100000` | 256 KiB | 配置 BootWeb 引导与 `bootcmd_orig`；支持一键恢复原厂 `bootcmd` |
| `others` / `parameter-tags`(`parameter_tags`) / `wlan` / `usercfg` | `0x00100000 .. 0x00580000` | 4.5 MiB | **严格只读**，仅支持网页备份下载（含 Wi-Fi 校准与 MAC/SN） |
| `middleware` / `middle` (`mtd6`) | `0x00580000 .. 0x00680000` | 1 MiB | 前 512 KiB 存 `bootweb.uImage`，后 512 KiB 存 `zxbw_state` 启动状态；卸载时不擦除（还原原厂 bootcmd 后不再引导） |
| `kernel1` (`mtd7`) | F7610U / F4610U: `0x00680000 .. 0x03680000`<br>F7610 / F7610M0: `0x00680000 .. 0x02980000` | 48 MiB / 35 MiB | **严格只读**，支持网页备份下载，保留不触碰 |
| 统一 OpenWrt UBI 区 | `0x03680000 .. 0x10000000` | 201.5 MiB | F7610U / F4610U（13 分区 `mtd0~mtd12`）与 F7610 / F7610M0（12 分区 `mtd0~mtd11`：`kernel2`/`osgi1`/`osgi2`/`plugin_data`）均支持刷机前逐个下载备份；首次刷入 OpenWrt 时自动整理为单一连续 UBI（自动跳过硬件坏块） |

### 2. `ZX279132`（G7615 / HX5-FM1Pro，256 MiB SPI-NAND）

| 区域 / 分区 | 偏移范围 | 大小 | BootWeb 权限与用途 |
| --- | --- | --- | --- |
| `u-boot` 代码与补丁段 (`mtd1`) | `0x00000000 .. 0x00280000` | 2.5 MiB | **严格只读**，保留原厂安全引导主体与内核补丁模块 |
| `u-boot` 环境变量 (`mtd1+0x280000`) | `0x00280000 .. 0x00300000` | 512 KiB | 含坏块备块；配置 BootWeb 引导与 `bootcmd_orig`；支持一键恢复原厂 `bootcmd` |
| `others` / `parameter_tags` / `wlan` / `usercfg` (`mtd2~mtd5`) | `0x00300000 .. 0x01100000` | 14 MiB | **严格只读**，仅支持网页备份下载（含 Wi-Fi 校准与 MAC/SN） |
| `middle` (`mtd6`) | `0x01100000 .. 0x01700000` | 6 MiB | 存放 `bootweb-g7615.uImage` 与 `zxbw_state` 启动状态；卸载时不擦除（还原原厂 bootcmd 后不再引导） |
| `kernel1` (`mtd7`) | `0x01700000 .. 0x03F00000` | 40 MiB | **严格只读**，保留原厂主系统不触碰，支持网页备份下载 |
| 统一 OpenWrt UBI 区 (`mtd8~mtd11`) | `0x03F00000 .. 0x10000000` | 193 MiB | 刷机前支持逐个下载 `kernel2`/`osgi1`/`osgi2`/`plugin_data` 备份；首次刷入 OpenWrt 时自动整理为单一连续 UBI（自动跳过硬件坏块） |

### 3. 原厂 Stage 2 启动链与方案边界（`bootzpon` 预读 `kernel1`）

原厂 Stage 2 开机并不是直接执行 `bootcmd`，而是先 `run_command("bootzpon", 0)`（VA `0x88011724`）。`bootzpon` 命令处理函数 `0x88003b18` → `0x88003a28` → `0x880039c8` 内部先通过 `0x88005170` 读 flash、`0x880053f0` 把 `kernel1` 解析/解密/装载到 `0x88000000`（FIT 位于 `0x88000240`），随后才执行 `do_settings()`（`0x880056c8`）并 `getenv("bootcmd")` → `run_command(bootcmd)`。`bootcmd` 里的 `bootm 0x88000240#conf@132SG` 只是启动已经装好的 FIT，不负责读 `kernel1`；预读/解析失败时 `bootzpon` 直接返回，`bootcmd` 根本不会执行。

因此本方案是“保留原厂 Stage 2 + 原厂 `kernel1` 格式”的共存/最小改动路线：

- **需要**：`mtd1` 原厂 Stage 2 保留（仅改 blk3 的 `bootzpon` 16 字节字符串槽 + blk4 的两处 u64 指针）；`mtd7 kernel1` 保持原厂 ZTE 容器头（`0x99999999/44444444/55555555/AAAAAAAA`、扩展头、`+0x240` FIT）；原厂 mtd 分区布局不变（BootWeb 在 mtd1 blk14–19、OpenWrt UBI 从 mtd8 起）。
- **不支持**：替换 `mtd1` 的第三方 U-Boot（如 Syzygy 的 `bootmeta`/双槽/自建 `kernel@0xd00000` 布局）；擦除/覆盖 `kernel1` 或把裸 FIT/第三方内核直接写入 `kernel1`；任意重分区；卸载时自动恢复已被覆盖的原厂后端分区。
- **可以**：原厂后端分区（如 mtd9 ~ mtd11）被 UBI 覆盖时，BootWeb 仍能自己从 mtd8+ UBI kernel 卷读 OpenWrt 内核并启动（原厂系统此时不完整，回原厂需先刷回原厂分区备份）。

详细反汇编流程、格式字段与逐项边界见 [`docs/BOOT-FLOW-AND-SCOPE.md`](docs/BOOT-FLOW-AND-SCOPE.md)。

---

## 开源协议与免责声明

本项目基于 **GNU General Public License v2.0**（详见 [LICENSE](LICENSE)）开源发布。刷机存在一定风险，请在刷写任何固件或还原分区前务必先在网页恢复台下载保存全部分区备份；因个人操作不当造成的设备损坏需自行承担责任。
