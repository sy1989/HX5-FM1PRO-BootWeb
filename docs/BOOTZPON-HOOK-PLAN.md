# bootzpon 劫持 + env `o` 引导链方案（✅ 当前生效方案）

> 日期：2026-12-17
> 状态：**代码已实施**（`bootweb/ctl/zx_bootweb_ctl.c`、`bootweb/hw.c`、`bootweb/ubi_flash.c`），待真机冷启动验证。
> 背景：Syzygy `g7615-install-uboot-20261214` 安装器的 bootzpon 改写手法，见 `STAGE2-PATCH-NOTES.md` 方案 B、`BRICK-RECOVERY.md`。
> 已替代：`docs/SAVEENV-HOOK.md`（saveenv→run sv，已废弃）。
>
> **实施要点（与下文方案一致）：**
> - 安装时 `o = nand read 0x8e000000 0x1c0000 0x40000; bootm 0x8e000000`（只启 bootweb，不读/启 kernel）；bootweb 镜像写 mtd1 blk14-19 首个好块，读取起点固定 `0x1c0000`，坏块由 `nand_read_skip_bad` 在读写两侧对称跳过，不再使用 boff 变量（卸载仍会清掉旧安装残留的 `boff`）。
> - 刷第三方系统成功后，bootweb 按内核类型补全 `o`（rawfit 加 `mw.l 0x88000000 0; nand read 0x88000000 $(kstart) $(klen)`，末尾 `bootm 0x88000000`），并写 `kstart`/`klen`/`kmode` 到 env（env 自带 CRC）。内核加载点 `FIT_LOAD_ADDR = 0x88000000`，上限 `FIT_MAX_SIZE = 48 MiB`（`0x03000000`）；BootWeb 在 `bootzpon` 之前（`run o;bootzpon`）启动，主链不含 `run bootcmd_orig`。
> - `bootcmd` 全程保持原厂值，不写 `sv`；`struct zxbw_state` 退化为 RAM 瞬态缓存，持久化全走 env（`kstart/klen/kmode/zmode/zflags`），mtd6 不再用于状态。
> - 卸载时清除 `o`/`boff`/`kstart`/`klen`/`kmode`/`zmode`/`zflags`，`run o` 变空操作、回落 `;bootzpon`。

## 1. 目标与本质

把 BootWeb 引导链从 env `bootcmd` 搬进独立变量 `o`，通过劫持 Stage2 的 `bootzpon` 字符串，让开机最早执行 `run o;bootzpon`。

**为什么比 saveenv hook 彻底**：`bootzpon` 是 `bootcmd` 的**上游**。原厂流程是 `run_command("bootzpon")` → bootzpon 内部先预读 kernel1、再 `do_settings()` 对账 bootcmd、最后 `run bootcmd`。劫持后：

- 成功路径：`run o` 里的 `bootm` 把 CPU 交给 BootWeb/OpenWrt，**不返回** → `do_settings()` 根本不执行 → bootcmd 回不回写都无所谓；
- 失败路径：`;bootzpon` 回落到原厂完整流程 → 原厂 kernel1 预读 + do_settings + 原厂 bootcmd。

引导链放在 `o`，而 `do_settings()` 只碰 `bootcmd`/`memsize`/`versioninfo` 三项，**永远不碰 `o`**。因此 saveenv hook、`sv` 变量、以及"写 bootcmd 必须同步 sv"的全部逻辑都可以删除。bootcmd 保持原厂出厂值即可，即使 do_settings 因动态值回写它，也不影响 `o` 引导链。

## 2. 实测依据（5 份 mtd1 dump）

Stage2 映射基址 `VA = 文件偏移 + 0x87fdf800`。全部落在 blk3/blk4（验签前缀之外；NOP 砖点 `0x26264` 在 blk1=验签区，saveenv hook `0x69e78` 在 blk3=已真机通过，Syzygy 改 blk3+blk4=已发布验证）。

| 机型 | bootzpon 槽(blk3) | cmd_tbl.name(blk4) | Rela(blk4) | 槽 VA |
|---|---|---|---|---|
| HX5-FM1Pro | `0x69360` | `0x8fd30` | `0x97c70` | `0x88048b60` |
| G7615 移动 V2.0.6P2T3 | `0x692b0` | `0x8f430` | `0x97340` | `0x88048ab0` |
| G7615 电信 / TELECOM | `0x69380` | `0x8b118` | `0x92338` | `0x88048b80` |
| TELECOM2 | `0x69438` | `0x8c838` | `0x93ea8` | `0x88048c38` |

- 每份 dump 中 `"bootzpon\0"` 恰好 1 处，紧邻 16 字节槽后是 usage `"Boot zte pon img from flash device\0"`。
- 槽结构全机型一致：`bootzpon\0` + 7×`0x00`（共 16 字节，可原地改）。
- **指向槽 VA 的 u64 指针恰好 2 处**（cmd_tbl.name + Rela），定位模式干净，无歧义。
- 调用点 `run_command("bootzpon",0)` 在文件 `0x31f24`（blk1，验签区）——**不改**，它只需继续指向槽 +0；它执行的就是被劫持后的 `run o;bootzpon`。

## 3. 三处字节改动（全部验签外）

以 HX5 为例（其他机型按上表偏移，VA 按机型基址换算）：

1. **blk3 字符串槽** `@0x69360`（16 字节）：
   ```
   bootzpon\0 00 00 00 00 00 00 00   →   run o;bootzpon\0\0
   62 6f 6f 74 7a 70 6f 6e 00 00 ...      72 75 6e 20 6f 3b 62 6f 6f 74 7a 70 6f 6e 00 00
   ```
2. **blk4 cmd_tbl.name** `@0x8fd30`（u64）：`0x88048b60` → `0x88048b66`（+6）。
3. **blk4 Rela 项首 u64** `@0x97c70`（u64）：`0x88048b60` → `0x88048b66`（+6）。

**内嵌副本技巧（关键简化）**：新串 `run o;bootzpon\0\0` 的 `+6..+14` 字节正好是 `bootzpon\0`，可直接作为回落命令名的副本。因此 cmd_tbl.name 与 Rela 改指 `槽VA+6`，无需像 Syzygy 那样在 blk3 另找空闲区复制字符串。全 5 机型已验证此内嵌副本成立。

- 调用点指向槽 +0 → 执行 `run o;bootzpon`；
- cmd_tbl.name 指向槽 +6 → 命令注册表里仍是 `bootzpon`，回落命令可解析；
- Rela 同步改 +6 → 重定位后 name 指针仍指向内嵌副本。

## 4. env `o` 变量内容

`o` = 委托式引导链（去掉 `bootcmd=` 前缀），整区读内核到 `0x88000000` 必须在启动 BootWeb 之前：

```
o=mw.l 0x88000000 0; nand read 0x88000000 <kern_start> <kern_len>; nand read 0x8e000000 <bootweb_off> 0x40000; bootm 0x8e000000; setenv bootargs; bootm 0x88000000
```

- 内核加载点 `0x88000000` 是原厂 Stage2 预读 kernel1 的同一块 RAM，但两者互不干扰：原厂整包 ZTE 头 `+0x240` 处是 FIT、由 `bootm 0x88000240` 消费；BootWeb 读入的是裸 FIT、头直接在 `0x88000000`、由 `o` 链末尾 `bootm 0x88000000` 消费。`FIT_MAX_SIZE = 48 MiB`（`0x8b000000` 上界），距 BootWeb 暂存 `0x8e000000` 仍有余量。

- `kern_start/kern_len`、`bootweb_off` 由 `g_kern_*` 记录与机型布局生成（同 `build_delegate_bootcmd()`）。
- **末尾不放 `run bootcmd_orig`**：回落由劫持串的 `;bootzpon` 承担（原厂 kernel1 预读 + 原厂 bootcmd）。这样卸载/回原厂路径最干净。
- `o` 不受 do_settings 影响；saveenv 若被别处触发会连 `o` 一起存盘，正常。

## 5. 移除 saveenv hook 的连带改动清单（实施时逐项）

| 文件 | 处理 |
|---|---|
| `bootweb/ctl/zx_bootweb_ctl.c` | 删 `cmd_saveenv_hook`、`saveenv-hook` 命令注册；新增 `cmd_bootzpon_hook`（check/apply/revert）三处读改写 + 门禁 + 回滚；install 里 apply hook 改为 bootzpon；env 写入去掉 `sv`，改为写 `o`；status 改报 `bootzpon_hook:` |
| `bootweb/ctl/zx_bootweb_ctl.c` | `code_crc_ex()` 归一化改为：把 bootzpon 槽 16B + cmd_tbl.name 8B + Rela 8B 归一化后再算 CRC，避免补丁被误判篡改 |
| `bootweb/ubi_flash.c` | `BOOTWEB_BOOTCMD_KV` 保持原厂 bootcmd（或删除自定义 bootcmd 写入）；`build_delegate_bootcmd()` 产出 `o=` 而非 `bootcmd=`；删除 `sv` 相关写入/保留逻辑（3293/3622/3689/4089 等处） |
| 网页 `app.js` / `index.html` | saveenv hook 状态显示改为 bootzpon hook；卸载勾选框「恢复原厂 saveenv」改为「还原 bootzpon 劫持」（默认勾选） |
| `windows-flasher/*`、`linux_cli.c` | `check-hook/apply-hook/revert-hook` 菜单与按钮改指向 `bootzpon-hook` |
| `docs/SAVEENV-HOOK.md` | 标记废弃，指向本文 |
| 新命令 | `zx_bootweb_ctl bootzpon-hook {check|apply|revert}`；`status` 输出 `bootzpon_hook: applied/original/not-applicable` |

## 6. 安装 / 检测 / 卸载

- **check（只读）**：模式定位槽 + 2 处指针，报告 `applied` / `original` / `not-applicable`（找不到唯一槽或指针数≠2 即拒绝）。
- **apply（安装时）**：整块读 → 校验原始 16B 槽与 2 处指针 → 改 3 处 → 擦除 → 写回 → 回读逐字节比对（除 3 处外一致）→ 失败回滚原块。门禁：3 处目标必须落在 blk3/blk4（`>=0x60000` 且 `< env_off`），blk1 与验签前缀绝不擦写。
- **卸载**：`bootzpon-hook revert`（3 处字节还原）→ 删除 env `o` → bootcmd 本就是原厂，无需动 → 不擦 mtd6。

## 7. 风险与真机验证清单

1. **Rela +6 的可用性（最高优先）**：Syzygy 原版是把 `bootzpon` 复制到空闲处再改 name 指针，我们改用内嵌 +6 副本。理论上重定位后指向 +6 副本成立，但**必须真机验证**回落 `;bootzpon` 能解析、不报错。
2. **blk3/blk4 验签边界（已排除）**：Syzygy 安装器自检明确 `Stage 1 ... verified K*1024 partial-verify` + `eFuse sec_boot=0 (non-secure)`，即 Stage1 只对 Stage2 前 K KiB 做部分验签；blk3 (`0x69e78` 已真机通过)、blk4 (`0x8fd30/0x97c70`，Syzygy 已发布验证) 均在验签区外。首次真机 apply 仍建议看一眼串口有无 verify/hash 报错，但不再作为阻塞风险。
3. **两处指针必须同时改**：只改 cmd_tbl.name 或只改 Rela 都会导致命令注册表/重定位不一致。
4. **o 链长度**：委托链约 200 字节，env 区 128KiB，无压力；但需确认 U-Boot 单变量上限（一般无硬性小限制）。
5. **迁移**：旧方案装机可能已写自定义 bootcmd 与 sv；新方案安装器要先把 bootcmd 还原原厂模板、删 sv，再写 o。
6. **降级/回退**：保留 `revert` 入口，万一真机验签拦截可整块回滚到原厂 3 处字节。

## 8. 极简布局：bootweb 入 mtd1 + state 精简（单槽）

> 用户追加需求（2026-12-17）：bootweb 也放 mtd1；middle(mtd6) 里的状态除系统信息放 env 外其余尽量去掉；只做单槽。

### 8.1 bootweb 放 mtd1 —— 可行，从 blk14 起、向后找好块

全 5 机型 mtd1 (3 MiB / 24 块) 空闲块分布一致（dump 实测）：
- blk5-9  (`0xa0000..0x13ffff`) 全 FF
- blk14-19(`0x1c0000..0x27ffff`) 全 FF
- blk20   (`0x280000`) = 原厂 env；blk21-23 = env 坏块备用

bootweb uImage 正好 128 KiB = 1 块。**从 blk14 (`0x1c0000`) 起，apply 时在 blk14→15→16→17→18→19 中选第一个好块写入**（用户 2026-12-17 确认）：起点靠前，后面留 5 块作坏块退化位，比占最末一块稳。选定块的绝对地址写进 `o` 链 `nand read 0x8e000000 <sel> 0x40000`，`<sel>=0x1c0000 + n*0x20000`。彻底消掉机型差异，middle 分区(mtd6) 完全释放。

**写入门禁**：`hw.c:is_writable_block()` 现禁止 blk<MTD1_ENV_START_BLK(20)。要写 blk14-19 需和 bootzpon hook 一样开受控例外（只放行当前选中的那一个块，仅安装/自升级路径），写后即关。

**验签边界（已排除）**：Syzygy 安装器自检给出直接证据——`Stage 1 ... verified K*1024 partial-verify`、`eFuse sec_boot=0 (non-secure) -> auto-allowed`，即 Stage1 只对 Stage2 **代码段前 K KiB** 做部分验签，硬件安全启动关闭。blk1 (`0x26264`) 在前 K KiB 内，改 4 字节即 `uE14` 砖；blk3 (`0x69e78`) 改 8 字节真机通过；blk4 (`0x8fd30/0x97c70`) Syzygy 已发布验证。blk14 (`0x1c0000`) 远在 Stage2 镜像(`0x20000+0x7a000=0x9a000`)之外，验签不覆盖——起点从 blk19 挪到 blk14 不改变这一点。注意 Syzygy 的 `guard bands [0x200000..0x220000)/[0x260000..0x280000) 必须全 FF` 是它**双槽布局**的自检约束（正好压在 blk16-17/blk19），本方案单槽、不用 M6 双槽，不受此约束，blk14-19 整段可用。首次真机写仍按惯例先只读回比对 + 冷启动看串口，但不再列为阻塞风险。

**单槽代价与坏块退化**：只占 1 块、无运行时 A/B 冗余，但 blk14-19 提供 6 个候选块。apply 逐个查坏块标记、擦写、回读校验，第一个成功者即选定；全坏则报错退出（不放 blk5-9，那里更靠近代码段且是 Syzygy 未验证区）。`o` 链地址按选定块生成，卸载时擦除同一块并清 `o`。

### 8.2 取消 state —— 内核读法直接进 env，mtd6 完全不用

**定稿原则（用户 2026-12-17 三次确认）**：`struct zxbw_state` **整个删除**，mtd6 (middle) 不再占用。唯一需要持久化的「内核读法」三项——`kern_start` / `kern_len` / `kern_read_mode`——**直接作为 U-Boot env 变量保存**。

**为什么不需要自己做 CRC / magic**：env 块由 U-Boot 管理，整块 128 KiB 带 CRC32（`zxbw_env_crc_ok()` 校验首 4 字节 stored_crc vs 余下块计算值），`zxbw_env_set()/zxbw_env_get()` 已具备完整读写 + 校验 + 重建能力。所以不需要 `recipe_crc32`、不需要 `magic/version/crc32` 完整性头——env 自身就是可信存储。`do_settings()` 只碰 `bootcmd/memsize/versioninfo`，不碰我们的新变量。

env 变量（建议名，实施时定稿）：
```
kstart=<字节地址>   # 原 kern_start，块对齐
klen=<字节长度>     # 原 kern_len，块对齐
kmode=rawfit|ubi    # 原 kern_read_mode
o=...               # 引导链，其中的 nand read <start> <len> 与 kstart/klen 同源
```

各字段去向：

| 原 state 字段 | 处置 |
|---|---|
| `kern_start/kern_len/kern_read_mode` | **进 env**（`kstart`/`klen`/`kmode`），bootweb `bw_layout_init()` 改用 `zxbw_env_get()` 读，作为内核布局最高优先级来源（原 hw.c:714-752 逻辑照搬，只是换数据源） |
| `recipe_magic/recipe_crc32` | 删除：env 自带整块 CRC，无需独立标记与校验 |
| `mac[6]/mac_valid`、`sn[32]` | 不管、不迁移：现有 `zxbw_get_identity()` 已从原厂 `paramtag` + env `ethaddr` 读 |
| `board` (bits4-6) | 删：`hw_is_hx5_fm1pro()` 有 flash 串 + env `vid=` fallback，非硬依赖 |
| `mode`、`reserved0` layout/delegate | 删：单槽固定布局，委托固化进 o 链 |
| `magic/version/crc32` | 随 state 一起删除：env 自带 CRC |

**连带影响（实施清单）**：删 `struct zxbw_state` 及 `zxbw_load_state()/zxbw_save_state()` 全部调用点（hw.c / main.c / eth_httpd.c / ctl / ubi_flash.c）；`bw_layout_init()` 改读 env；`zxbw_get_identity()`、`hw_is_*()` 去掉 state 分支只留原厂探测；网页 `/status` 里 kernel_read/kern_start/kern_len 等显示项改从 env 取；`code_crc_ex()` 不再需要 state 块归一化。mtd6 (middle) 分区从此完全空闲。

> 演进记录：草案①曾判 recipe 冗余（因 o 链含 `nand read`）→ 纠正为「o 链执行、recipe 记录」并存；草案②曾把 recipe 留 state + 自带 CRC → 用户三次确认后定为「state 全删、内核读法进 env、CRC 交给 env」。

### 8.3 单槽确认

不做 Syzygy 的 A/B 双槽（m6_ra/m6_rb 两份内核）：本方案 bootweb 1 块 + 内核单份 + o 链单条，与现状一致。坏块冗余仅靠 apply 时选好块，不做运行时双槽切换。

### 8.4 新增待验证项

7. **bootweb 入 mtd1 的验签（已降级为常规确认）**：blk19 在 Stage1 K*1024 部分验签区外（见 8.1），真机写入→回读→冷启动无 verify 报错即可，非阻塞。
8. **state 全删的兼容**：旧机 mtd6 里残留的 state 块不再读取；新 bootweb 只读 env 的 `kstart/klen/kmode`，读不到则用现有探测 fallback（`layout_probe`/`kern_fit_probe`），保证从旧机升级后仍能起。
9. **内核读法进 env 的写入时机**：刷机写入内核后同步 `zxbw_env_set("kstart"/"klen"/"kmode")`，与 `o` 链同源；确认 `bw_layout_init()` 改读 env 后布局与 o 链 `nand read` 地址一致。
10. **mac/sn/board 不写入**：确认 `zxbw_get_identity()` 的 `paramtag`/`ethaddr` 链和 `hw_is_*()` 的 flash/env 探测在删掉 state 后仍覆盖全机型。

## 9. 结论

字节级方案完整、跨 5 机型偏移已实测、槽结构统一、内嵌副本技巧消除空闲区依赖。相比 saveenv hook：引导链脱离 do_settings 管控范围、saveenv 被触发也无害、bootcmd 保持原厂、卸载更简单。验签边界经 Syzygy 安装器自检证实为 Stage1 K*1024 部分验签 + eFuse sec_boot=0，blk3/blk4/blk19 均在区外，原「最大风险」排除。追加的极简布局（bootweb 入 mtd1 + 取消 state + 单槽）在 bootzpon 方案下逻辑自洽：**`struct zxbw_state` 整个删除、mtd6 完全不用；内核读法 `kern_start/kern_len/kern_read_mode` 直接进 env（`kstart/klen/kmode`），CRC 由 env 整块校验保证，不需要自定义 magic/crc；mac/sn/board 等一律不管、走原厂读取链**。待用户确认后进入实施（改代码 → 静态校验 → 编译 → 真机验证）。
