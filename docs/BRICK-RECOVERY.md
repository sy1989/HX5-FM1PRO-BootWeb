# Stage 2 NOP 补丁导致砖（uE14）的救砖记录

> 日期：2026-12-16
> 机型：ZTE G7615 / HX5-FM1Pro（ZX279132，SPI NAND，AArch64 Secure Boot）
> 状态：**已救砖成功**。Stage 2 NOP 补丁方案经真机证实不可行，已从代码中撤销。
> 本文是事故复盘 + 救砖操作手册，保留给以后遇到同样情况时参照。

---

## 1. 事故结论（先说重点）

**不要对这台机器的 U-Boot Stage 2 打 4 字节 NOP 补丁。**

原厂 Stage 1 在加载 Stage 2 之前会用 RSA 校验整个 Stage 2 镜像，校验范围覆盖补丁点。改掉 mtd1 `0x26264` 处的 4 字节后：

- Stage 1 验签失败 → 打印 `uE14` → `bootloader err!!!` → `Trigger debug mode !` → 掉进 `BTL#` 调试 shell
- 系统完全起不来，只能靠 TTL 串口 + BTL 恢复
- 即使 Stage 1（前 128 KiB）一个字节没动，也一样砖

**`.flags` 方案无效，NOP 方案会砖** —— 两条根治 `bootcmd` 回写的路都堵死了。最终结论：`bootcmd` 被原厂 `do_settings` 改回是**无法在 U-Boot 层根治的**，只能接受，或改用引导链自身（BootWeb 常驻 / force-web magic）规避，不再碰 Stage 2 代码区。

---

## 2. 事故根因

### 2.1 背景：为什么想打这个补丁

原厂 U-Boot Stage 2 的 `do_settings()` 每次启动都会把 env 里的 `bootcmd` 与内置模板比对，不一致就 `setenv("bootcmd", 原厂模板)` + `saveenv()` 写回。BootWeb 刷入的引导链因此会在两次重启后被恢复成原厂。

- `.flags=bootcmd:sr` 方案：失败。U-Boot `saveenv()` 用 `qsort(cmpkey)` 按 key 字母序重排 env，`.` (0x2E) 排最前，两次重启后 `.flags` 就跑到 `bootcmd` 前面失去意义。
- 于是转向 NOP 方案：把 `do_settings` 里判断 `bootcmd` 是否被改的 `cbnz w0, +0x1f0` 改成 NOP，让原厂永远认为 `bootcmd` 是原厂值、不再写回。

### 2.2 补丁点（静态分析结论）

| 项目 | 值 |
|---|---|
| Stage 2 文件偏移 | `0x26264`（HX5-FM1Pro；移动/电信 G7615 偏移不同，按指令上下文唯一定位） |
| 运行时虚拟地址 | `0x88005a64`（VA = 文件偏移 + `0x87fdf800`） |
| 原指令 | `80 0f 00 35` = `cbnz w0, 0x88005c54`（小端 word `0x35000f80`） |
| NOP 后 | `1f 20 03 d5`（word `0xd503201f`） |
| 所在擦除块 | mtd1 `0x20000..0x3ffff`（128 KiB），不含 Stage 1、不含 env |

静态分析、离线 dump 验证、写前地址保护全部正确——**但漏算了 Secure Boot 验签**。

### 2.3 真正的失败点

真机串口：

```
SPI NAND ...
secure uboot
uE14
bootloader err!!!
Trigger debug mode !
BTL#
```

Stage 1 加载 Stage 2 时会做 RSA 验签。被改的 `0x26264` 在验签覆盖范围内，签名对不上 → `uE14`（验签失败错误码）→ 进 BTL。

**教训**：这台机器的 Stage 2 也是验签保护的，不只是前 128 KiB 的 Stage 1。"mtd1 里校验完原厂 uboot 前 128KB 后，后面的地方都能改"这个假设是错的。

---

## 3. 救砖全过程（可复现）

### 3.1 进入 BTL 后的环境

- 串口：TTL，115200 8N1，VCC **不接**，RX↔TX 交叉，只接 TX/RX/GND
- `BTL#` 是 Stage 1 提供的极简调试 shell，命令：`r`（读内存）、`w`（写内存）、`x`（XMODEM 下载）、`g`（跳转）、`b n` / `b s`（从 NAND 加载 Stage 2）等
- 关键地址映射：Stage 2 镜像经 XMODEM 落到 `0x88800000`；验签通过后被搬到 `0x88000000` 并跳转
- `0x20a8` = `mov x0, #0x88800000; b 0x11e00`，即对已下载镜像做验签+加载+跳转的入口

### 3.2 走过的弯路（不要重试）

- `g 88800000`：跳到加密原始镜像基址，`FFFF0000`，卡住。真正入口是 `0x88000000`。
- `g 20a8`：用 `blr` 调用，验签失败会 `ret` 回 BTL#；本例因镜像验签不过，回 shell。
- RAM 里直接改 `0x88006264` 字节：该地址此时还未加载镜像（`r 880020a8` = `FFFF0000`），改了无效。
- 按文件偏移写 `0x11ebc`：运行时地址与文件偏移映射不一致，读到 `910123A0...` 与反汇编对不上。**不要写 `0x11ebc`**。
- 直接跳 Stage 2 代码区 `stage2_entry.bin` 到 `0x88000000` 绕过验签：备用路径，本例未用上（最后走 U-Boot TFTP 更快）。

### 3.3 成功路径：XMODEM 灌原厂 Stage 2 + U-Boot TFTP 写回

**第一步：BTL# 下用 XMODEM 灌入原厂 Stage 2**

镜像：`_ubtmp/stage2_orig_1m.bin`（= `hx5-fm1pro/mtd1_skip.bin[0x20000:0x120000]`，1 MiB，MD5 `2c223a6f97a68562c65287e8c600f91b`）

```
BTL# x 88800000
```

出现 `REC: CCCCC...` 后用 XMODEM-1K / XMODEM-CRC 发送该文件。

- MobaXterm 右键**只有 Z-modem，不兼容** BTL 的 XMODEM
- Xshell 支持 XMODEM-1K（会话属性 → File Transfer → X/YMODEM，packet=1024，Upload Command 清空）；首传可能 `ERROR`，重传即 `OK`
- 兜底：`_ubtmp/xmodem_send.py`（pyserial，1K-CRC），BTL 接收函数 `0xf0bc` 同时接受 0x02(1K)/0x01(128B) 包

传完核对：

```
BTL# r 88806264 4
0000000088806264h:35000F80 37F81B35 B5000FD7 D2A00502
```

`35000F80` = 原厂 cbnz 字节，确认传输完整。

**第二步：`g 20a8` 验签 + 启动原厂 U-Boot**

```
BTL# g 20a8
```

正常会进 `U-Boot 2016.01...`，看到 `Hit any key to stop autoboot` 立刻回车停下。

> 本例实际操作顺序上，`g 20a8` 后一度验签失败（`88000000` 仍 `FFFF0000`），但继续尝试后 U-Boot 最终起来了。镜像头 magic `0x73323331`、长度 `0x7a000` 都要对。

**第三步：U-Boot 下 TFTP 恢复被改的 128 KiB 块**

关键：**只重写被改的 `0x20000..0x3ffff` 这一个块，不碰 Stage 1（0x0..0x1ffff）**。

```
setenv ipaddr 192.168.1.2
setenv serverip 192.168.1.100
setenv netmask 255.255.255.0
ping 192.168.1.100
tftpboot 0x8e000000 mtd1_orig.bin
crc32 0x8e000000 0x300000        # 期望 900e54cc
nand erase 0x20000 0x20000
nand write 0x8e020000 0x20000 0x20000
reset
```

- `mtd1_orig.bin` 必须放在 TFTP 根目录（本机 `D:\sg350h\tftp64\`），完整 3 MiB 原厂 mtd1，MD5 `6a3ff3f8bb61af17995eda2855e17adc`，crc32 `0x900e54cc`
- `nand write` 源地址 `0x8e020000` = `0x8e000000 + 0x20000`，与写入目标 `0x20000` 一一对应
- 有 `tftpput` 时可在 U-Boot 下直接回读上传校验，不必进系统

### 3.4 回读验证

```
nand read 0x8e000000 0 0x300000
crc32 0x8e000000 0x300000
tftpput 0x8e000000 0x300000 mtd1_verify.bin
```

实测结果（24 个 128 KiB 块）：

| 区域 | CRC32 | 结论 |
|---|---|---|
| 整片 mtd1 | verify 与 orig 仅 env 块不同 | 修复成功 |
| Stage 1 `0x0..0x1ffff` | `6c35a4fd` | 未动 |
| Stage 2 块 `0x20000..0x3ffff` | `19f3ce15` | 与原厂逐字节一致 |
| patch 点 `0x26264` | `80 0f 00 35` | NOP 已消失 |
| env 块 `0x280000` | 与原厂不同 | **正常**：bootcmd 是 BootWeb 链（用户此前刷入），原厂 `do_settings` 下次会改回 |

机器成功脱离 `uE14` 砖态。

---

## 4. 关键校验值速查

| 对象 | 值 |
|---|---|
| 原厂完整 mtd1 MD5 | `6a3ff3f8bb61af17995eda2855e17adc` |
| 原厂完整 mtd1 CRC32 | `0x900e54cc` |
| Stage 1 块（0x0..0x1ffff）CRC32 | `0x6c35a4fd` |
| Stage 2 块（0x20000..0x3ffff）CRC32 | `0x19f3ce15` |
| 原厂 patch 点 4 字节 | `80 0f 00 35`（word `0x35000f80`，cbnz） |
| NOP 字节（**禁止**） | `1f 20 03 d5`（word `0xd503201f`） |
| Stage 2 镜像 magic @+0x10 | `0x73323331`（"132s"） |
| Stage 2 镜像长度 @+0x14 | `0x7a000` |
| Stage 2 XMODEM 恢复镜像 MD5 | `2c223a6f97a68562c65287e8c600f91b` |
| boot 加载入口 | `g 20a8` → `0x11e00` 验签 → `0x88000000` |

---

## 5. 恢复素材与工具

| 文件 | 用途 |
|---|---|
| `_ubtmp/stage2_orig_1m.bin` | BTL XMODEM 灌入 `0x88800000` 的原厂 Stage 2（1 MiB） |
| `_ubtmp/mtd1_orig.bin`（已复制到 TFTP 根目录） | U-Boot TFTP 恢复用，完整原厂 3 MiB mtd1 |
| `_ubtmp/stage2_entry.bin` | 绕过验签直跳 `0x88000000` 的备用镜像（本次未用） |
| `_ubtmp/xmodem_send.py` | XMODEM-1K 发送脚本（无 XMODEM 菜单时兜底） |
| `_ubtmp/check_nop_readback.py` | 回读 mtd1 校验脚本（补丁/保护范围） |

> 上述 `_ubtmp` 文件是本地救砖素材，不在本仓库内；如需长期保留请单独归档。

---

## 6. 后续处理

- 已从 git 历史中**彻底撤销**所有 Stage 2 NOP 代码及安装器里的补丁/还原入口（不留 revert 记录，改写历史强推）
- 保留：安装器"重启可选"、构建发布 workflow、多机型 bootm 适配、CI 修复
- `bootcmd` 会被原厂 `do_settings` 改回，是**已知限制**，不再尝试在 U-Boot 层根治
- 相关静态分析（补丁点、boozpon 劫持）保留在 `docs/STAGE2-PATCH-NOTES.md` 作为研究记录，但**不要实施**
