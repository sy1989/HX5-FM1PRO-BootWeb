# BTL 救砖手册（uE14 → BTL#）

> 机型：ZTE G7615 / HX5-FM1Pro（ZX279132，SPI NAND，AArch64 Secure Boot）
> 适用：Stage 2 验签失败打印 `uE14` → `bootloader err!!!` → `Trigger debug mode !` → 掉进 `BTL#`，系统起不来
> 状态：2026-12-16 实测救回成功。本文按 **Tera Term 串口传文件** 重写，并说明要传的 bin 是怎么生成的。
> 核心思路：**先不写 NAND**，在 BTL# 里把原厂 Stage 2 用 XMODEM 灌到 RAM，启动原厂 U-Boot，再在 U-Boot 里只重写被改坏的 128 KiB 块。

---

## 0. 流程总览

```
BTL#
  └─ x 88800000                  ← Tera Term 用 XMODEM 发送 stage2_orig_1m.bin（1 MiB）
  └─ r 88806264 4                ← 核对原厂指令 35000F80
  └─ g 20a8                      ← 验签并启动 RAM 里的原厂 U-Boot
U-Boot =>
  └─ tftp / xmodem 载入 mtd1_orig.bin
  └─ nand erase + nand write     ← 只重写 mtd1 0x20000 起的 128 KiB Stage 2 块
  └─ reset
```

不碰 Stage 1（mtd1 `0x0..0x1ffff`），不 `saveenv`。

---

## 1. 准备两个 bin（含生成方法）

救砖只需要两个从**原厂完整 mtd1 备份**里来的文件：

| 文件 | 大小 | 用途 | 来源 |
|---|---|---|---|
| `stage2_orig_1m.bin` | 1 MiB | BTL# 用 Tera Term XMODEM 灌入 `0x88800000` | 原厂 mtd1 的 `0x20000..0x11ffff` 切片 |
| `mtd1_orig.bin` | 3 MiB | U-Boot 下恢复被改的 Stage 2 块 | 原厂完整 mtd1 备份，原样复制 |

### 1.1 `stage2_orig_1m.bin` 是怎么生成的

**它就是原厂完整 mtd1 备份中 `[0x20000, 0x120000)` 这一段原样切片，1 字节都没有改。**

本地素材对应关系：

- 原厂完整 mtd1：`hx5-fm1pro/mtd1_skip.bin`（3 MiB = `0x300000`，MD5 `6a3ff3f8bb61af17995eda2855e17adc`，CRC32 `0x900e54cc`）
- 即 `_ubtmp/mtd1_orig.bin`
- 切片结果：`_ubtmp/stage2_orig_1m.bin`（MD5 `2c223a6f97a68562c65287e8c600f91b`，CRC32 `0x092ae8a7`）

生成命令（二选一）：

```bash
# WSL / Git Bash：从原厂完整 mtd1 拷贝 mtd1_orig.bin 开始
dd if=mtd1_orig.bin of=stage2_orig_1m.bin bs=131072 skip=1 count=8
```

```python
# Python：0x20000 跳过 Stage 1，0x100000 = 1 MiB
src = open("mtd1_orig.bin", "rb").read()
assert len(src) == 0x300000
part = src[0x20000:0x120000]
assert part[0x6264:0x6268] == bytes.fromhex("800f0035")  # 原厂 cbnz；若是 1f2003d5 说明源备份已被 NOP 补丁污染
open("stage2_orig_1m.bin", "wb").write(part)
print(len(part), part[0x6264:0x6268].hex())
```

校验：

```powershell
Get-FileHash .\stage2_orig_1m.bin -Algorithm MD5
# 或：certutil -hashfile stage2_orig_1m.bin MD5
# 期望 2c223a6f97a68562c65287e8c600f91b，大小 1048576 B
```

**为什么必须从 `0x20000` 切 1 MiB，而不能只发代码段？**

- mtd1 的布局：`0x00000..0x1ffff`（块 0）是 Stage 1（128 KiB，不能碰）；从 `0x20000`（块 1）开始才是 Stage 2 区。
- Stage 2 区里的安全启动容器结构（相对切片起点）：

  | 偏移 | 内容 |
  |---|---|
  | `+0x00` | 容器头（哈希/元数据），`+0x10` 为魔数 `31 33 32 73`（"132s"，word `0x73323331`），`+0x14` 为长度 `00 a0 07 00`（`0x7a000`） |
  | `+0x80..+0x7ff` | 签名/证书区（0x780 字节） |
  | `+0x800` | Stage 2 ARM64 代码本体，长 `0x7a000` |
  | `+0x800+0x7a000` 之后 | 0xFF 填充（擦除态），一直到切片末尾 |

- BTL 的 `g 20a8` 不是直接跳代码，而是走 `0x11e00` 的验签 + 加载流程；它要求 `0x88800000` 里放的是**和 `b n`（从 NAND `0x20000` 读 1 MiB 到 `0x88800000`）完全一致的 1 MiB 原始切片**。文件少了头部、从 `0x800` 开始、或者截断成 `0x7a000`，地址和布局都会错位，验签必失败。
- 文件偏移与 mtd1 偏移的关系：`文件偏移 = mtd1 偏移 - 0x20000`。所以原厂补丁点 mtd1 `0x26264` 在这个文件里是 **`0x6264`**，经 XMODEM 到 RAM 后对应 **`0x88806264`**：
  - 原厂值：`80 0f 00 35` = `cbnz w0, ...`（word `0x35000f80`）
  - 被 NOP 改坏的值：`1f 20 03 d5`（word `0xd503201f`）——**禁止**

> 生成时务必使用**未被打补丁的原厂 mtd1 备份**；不要拿砖机当时读出来的 mtd1 去切。

### 1.2 `mtd1_orig.bin` 是怎么生成的

**不需要加工**：把原厂完整 3 MiB mtd1 备份原样复制改名为 `mtd1_orig.bin` 即可（本地即 `hx5-fm1pro/mtd1_skip.bin` → `_ubtmp/mtd1_orig.bin`）：

- 大小：`0x300000`（3,145,728 B）
- MD5：`6a3ff3f8bb61af17995eda2855e17adc`
- CRC32：`0x900e54cc`

用途：放进 TFTP 根目录（本机用 `D:\sg350h\tftp64\`，Tftpd64 加载），U-Boot 里用 `tftp` 下载后用其中偏移 `+0x20000` 的那一块来重写 Stage 2 块。

---

## 2. 串口接线与 Tera Term 设置

### 2.1 接线

- USB 转 TTL（3.3V）：
  - 适配器 `GND` ↔ 主板 `GND`
  - 适配器 `RX` ↔ 主板 `TX`
  - 适配器 `TX` ↔ 主板 `RX`
  - **VCC 不接**（不要用适配器给主板供电）
- 串口参数：**115200 8N1，无流控**

### 2.2 Tera Term 配置

1. 打开 Tera Term → `File` → `New connection` → 选 `Serial` → 选择对应 `COMx`。
2. `Setup` → `Serial port...`：Speed `115200`，Data `8 bit`，Parity `none`，Stop bits `1 bit`，Flow control `none`。
3. XMODEM 要求串口 8-bit 透明；如果传输出错，可检查 `TERATERM.INI` 里：
   ```ini
   XmodemBin=on
   XmodemOpt=crc
   ```
   （`crc` 为 XMODEM-CRC；想更快可改 `1k` 用 1K 包，BTL 同时接受 128B/1K 包。）
4. 打开串口后给设备上电，正常会看到启动日志最后停在：
   ```
   secure uboot
   uE14
   bootloader err!!!
   Trigger debug mode !
   BTL#
   ```

---

## 3. 第一步：在 BTL# 用 Tera Term XMODEM 发送 `stage2_orig_1m.bin`

1. 在 `BTL#` 提示符输入：
   ```
   BTL# x 88800000
   ```
   屏幕出现等待接收的 `REC: CCCCC...`（BTL 发 `C` 表示要求 XMODEM-CRC）。
2. 立刻在 Tera Term 菜单选择：
   **`File` → `Transfer` → `XMODEM` → `Send...`**
   > 注意：不要用 `File` → `Send file...`，那是原样发文本，不是 XMODEM。
3. 在文件选择框中选中 `stage2_orig_1m.bin`。
   - 如果对话框底部/选项里有 `1K` 复选框，建议勾上（1K 包快很多）；不勾按默认 128 字节包也能传，只是慢一点。
   - 1 MiB 在 115200 下约 1–2 分钟，传输期间**不要断电、不要关串口**。
4. 等待 Tera Term 传输窗口显示完成、串口回到 `BTL#`。
5. 核对 RAM 里的原厂指令（必须完全一致）：
   ```
   BTL# r 88806264 4
   0000000088806264h:35000F80 37F81B35 B5000FD7 D2A00502
   ```
   - 第一项 `35000F80` = 原厂 `cbnz` 字节。若显示 `1F2003D5`，说明用错了带 NOP 的源文件；若数值不对/全 `FFFFFFFF`，说明传输没完成，重新执行 `x 88800000` 和发送。
   - 可顺便核对容器头（可选）：`r 88800010 2` 应为 `73323331 0007A000`。

### 传输出错时

- 先核对串口确实是 115200 8N1、Flow control none，且没有其他程序占用 COM 口。
- Tera Term 版本不同，XMODEM 的 `1K` 选项位置可能在文件选择框底部，也可能要改 `TERATERM.INI` 的 `XmodemOpt=1k`（或 `crc`）。
- 若 `x` 命令等待超时回到 `BTL#`，重新输入 `x 88800000` 再发。
- 兜底工具：`_ubtmp/xmodem_send.py`（pyserial，XMODEM-1K CRC）；BTL 接收函数 `0xf0bc` 同时接受 0x02（1K）和 0x01（128B）包。
- MobaXterm 的传输菜单只有 Z-modem，不兼容 BTL 的 XMODEM，不要用。

---

## 4. 第二步：`g 20a8` 启动原厂 U-Boot

```
BTL# g 20a8
```

- `0x20a8` 是 `mov x0, #0x88800000; b 0x11e00`：对刚 XMODEM 进来的 Stage 2 做验签，通过后搬到 `0x88000000` 并跳转。
- 成功会打印 `U-Boot 2016.01-rc3 ...`，看到 `Hit any key to stop autoboot` 立刻按回车停在 `=>`。
- 若 `g 20a8` 后仍回到 `BTL#`：先重新执行 `r 88806264 4` 确认是 `35000F80`，确认无误可再试一次 `g 20a8`（本次实测首次曾失败、重试后进入 U-Boot）；若还不行，断电从上电开始重走第 3 步。

---

## 5. 第三步：在 U-Boot 下恢复被改的 Stage 2 块

**只重写 mtd1 `0x20000..0x3ffff` 这 128 KiB，不碰 Stage 1（`0x0..0x1ffff`）和 env（`0x280000`）。**

### 5.1 方式 A：TFTP（当天实测路径）

准备：PC 有线网口设 `192.168.1.100/24`，网线接设备 LAN 口；PC 运行 TFTP 服务（Tftpd64），把 `mtd1_orig.bin` 放进 TFTP 根目录（本机 `D:\sg350h\tftp64\`）。

```
=> setenv ipaddr 192.168.1.2
=> setenv serverip 192.168.1.100
=> setenv netmask 255.255.255.0
=> ping 192.168.1.100
=> tftp 0x8e000000 mtd1_orig.bin
=> crc32 0x8e000000 0x300000        # 期望 900e54cc
=> nand erase 0x20000 0x20000
=> nand write 0x8e020000 0x20000 0x20000
=> reset
```

说明：

- 本机原厂 U-Boot 的命令是 **`tftp`**（`tftpboot` 不在命令表里，敲了会 `Unknown command`）；`tftpput` 用于回传。
- `nand write` 的源地址 `0x8e020000` = `0x8e000000` 载入基址 `+ 0x20000`，与写入目标 `0x20000` 对应，即写入 `mtd1_orig.bin` 中 `0x20000..0x3ffff` 那 128 KiB。
- `crc32 0x8e000000 0x300000` 是对整个 3 MiB 缓冲算的，原厂 mtd1 期望 `0x900e54cc`（`tftp` 载入的是电脑上完整的原厂备份，不受设备现有 env 影响）。
- 不要在这里执行 `saveenv`。

### 5.2 方式 B：不搭 TFTP，全程用 Tera Term XMODEM（备选，本次未实测）

原厂 U-Boot 的 `help` 里自带 `xmodem` 命令（用法 `<addr> - address`，打印 `xmodem at <addr>`）。没有 TFTP 环境时可以：

```
=> xmodem 0x8e000000
```

然后 Tera Term：`File` → `Transfer` → `XMODEM` → `Send...`，选 `mtd1_orig.bin`（3 MiB，115200 下约 5 分钟）。传完后同样执行：

```
=> crc32 0x8e000000 0x300000        # 期望 900e54cc
=> nand erase 0x20000 0x20000
=> nand write 0x8e020000 0x20000 0x20000
=> reset
```

---

## 6. 回读验证

在 U-Boot 里重新从 NAND 读出来校验，确认 Stage 1 未动、Stage 2 块已恢复原厂：

```
=> nand read 0x8e000000 0 0x20000
=> crc32 0x8e000000 0x20000          # Stage 1 期望 6c35a4fd
=> nand read 0x8e000000 0x20000 0x20000
=> crc32 0x8e000000 0x20000          # Stage 2 块期望 19f3ce15
```

当天完整回读（`nand read 0x8e000000 0 0x300000` + `tftpput 0x8e000000 0x300000 mtd1_verify.bin` 回 PC 比对）结果：

| 区域 | 结果 |
|---|---|
| Stage 1 `0x0..0x1ffff` | CRC32 `6c35a4fd`，未动 |
| Stage 2 块 `0x20000..0x3ffff` | CRC32 `19f3ce15`，与原厂逐字节一致 |
| patch 点 `0x26264` | `80 0f 00 35`，NOP 已消失 |
| env 块 `0x280000` | 与原厂不同（bootcmd 是 BootWeb 链），**正常**，原厂 `do_settings` 下次会改回 |

回读无误后 `reset`，机器脱离 `uE14` 砖态。

---

## 7. 校验值速查

| 对象 | 值 |
|---|---|
| 原厂完整 mtd1 (`mtd1_orig.bin`) 大小 / MD5 / CRC32 | `0x300000` / `6a3ff3f8bb61af17995eda2855e17adc` / `0x900e54cc` |
| `stage2_orig_1m.bin` 大小 / MD5 / CRC32 | `0x100000` / `2c223a6f97a68562c65287e8c600f91b` / `0x092ae8a7` |
| `stage2_orig_1m.bin` 在 mtd1 中的范围 | `0x20000..0x11ffff`（块 1–8，共 8×128 KiB） |
| Stage 2 容器魔数 @切片 `+0x10` / 长度 @`+0x14` | `0x73323331`（"132s"）/ `0x7a000` |
| Stage 2 代码起点 @切片 `+0x800` | `stage2_entry.bin` = 切片 `[0x800:0x7a800]`，MD5 `48dec796a6cf808264bbfc31f50857c3` |
| 原厂补丁点（mtd1 / 切片 / RAM） | `0x26264` / `0x6264` / `0x88806264` |
| 原厂指令 / 错误 NOP | `80 0f 00 35`（word `0x35000F80`） / **`1f 20 03 d5`（禁止）** |
| Stage 1 块（`0x0..0x1ffff`）CRC32 | `0x6c35a4fd` |
| Stage 2 块（`0x20000..0x3ffff`）CRC32 | `0x19f3ce15` |
| BTL 验签加载入口 | `g 20a8` → `0x11e00` → `0x88000000` |

---

## 8. 事故根因与禁止事项（摘要）

- 砖的根因：曾对 Stage 2 的 `mtd1 0x26264` 打 4 字节 NOP 补丁（`cbnz` → NOP），而 Stage 1 加载 Stage 2 时会对**整个 Stage 2 镜像**做 RSA 验签，补丁点在验签范围内 → `uE14` → `BTL#`。
- **不要在 U-Boot / BTL 代码区打任何补丁**；NOP 方案及代码已从仓库彻底撤销（`docs/STAGE2-PATCH-NOTES.md` 仅作研究记录）。
- 走过的弯路，不要重试：
  - `g 88800000`：跳到的是未验签的容器头/数据区，不是可执行入口（`FFFF0000`/卡住）；要进 U-Boot 用 `g 20a8`。
  - 在 `0x88006264` 改字节：进 BTL 时 Stage 2 还没加载到 `0x88000000`，改了无效。
  - 按文件偏移写 `0x11ebc`：运行时地址与文件偏移映射不同，不要写。
  - 用 MobaXterm 传 XMODEM：它只有 Z-modem，不兼容。
- 救砖后 `bootcmd` 仍可能被原厂 `do_settings` 改回，这是已知限制（见 README），不属于本次砖态问题。

---

## 9. 素材与工具

| 文件/工具 | 用途 |
|---|---|
| `_ubtmp/mtd1_orig.bin`（= `hx5-fm1pro/mtd1_skip.bin`） | 原厂完整 3 MiB mtd1，既是 TFTP 恢复素材，也是生成 `stage2_orig_1m.bin` 的母本 |
| `_ubtmp/stage2_orig_1m.bin` | 从上面切片生成的 BTL XMODEM 恢复镜像（1 MiB） |
| `_ubtmp/stage2_entry.bin` | 切片 `[0x800:0x7a800]` 的纯代码备份（研究/备用，救砖不需要） |
| Tera Term（3.3V USB-TTL 串口） | 串口终端 + BTL 阶段 XMODEM 发送 `stage2_orig_1m.bin` |
| Tftpd64（`D:\sg350h\tftp64\`） | U-Boot 阶段 TFTP 提供 `mtd1_orig.bin`（或改用 5.2 的 U-Boot `xmodem` 全程 Tera Term） |
| `_ubtmp/xmodem_send.py` | Tera Term 不可用时的 XMODEM-1K 发送兜底脚本 |
| `_ubtmp/check_nop_readback.py` | 回读 mtd1 校验 NOP 补丁/保护范围 |

> `_ubtmp` 是本地救砖素材，不在仓库内；长期保留请自行归档。
