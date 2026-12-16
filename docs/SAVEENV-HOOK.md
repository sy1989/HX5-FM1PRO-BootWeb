# saveenv → run sv 钩子（当前生效方案）

> 日期：2026-12-16
> 状态：已实现于 `bootweb/ctl/zx_bootweb_ctl.c`，待真机验证。
> 替代方案：废弃的 Stage 2 NOP 见 `docs/STAGE2-PATCH-NOTES.md`，砖化复盘见 `docs/BRICK-RECOVERY.md`。

## 1. 问题

原厂 Stage 2 的 `do_settings()` 每次启动把 env 的 `bootcmd` 与内置模板比较，不一致就：

```c
setenv("bootcmd", 模板);
run_command("saveenv", 0);
```

导致 BootWeb 写入的引导链两次重启后被改回原厂。`.flags` 护栏无效（saveenv 按 key 重排）；NOP `0x26264` 会砖（Stage 2 也在 RSA 验签区）。

## 2. 方案

不改验签区代码，只改一个**字符串常量**：

- mtd1 `0x69e78`（HX5/G7615 dump 实测，VA `0x88049678`）：

```text
"saveenv\0"        →  "run sv\0\0"
73 61 76 65 65 6e 76 00  →  72 75 6e 20 73 76 00 00
```

这块位于 Stage 2 第二个 128 KiB 区（mtd1 block 3，`0x60000..0x7ffff`），和 M6 安装器改 `bootzpon` 的块同类；**不在**触发 `uE14` 的验签前缀内。

env 里增加一个普通变量 `sv`：

```text
sv=setenv bootcmd 'mw.l 0x8c000000 0; nand read 0x8e000000 0x1100000 0x40000; bootm 0x8e000000; setenv bootargs; bootm 0x8c000000; run bootcmd_orig'
```

（G7615/F7610 分支用 `0x580000` 版本，由 `cfg->bootcmd_val` 自动生成。）

## 3. 效果

1. `do_settings()` 发现 bootcmd 不匹配，`setenv("bootcmd", 模板)` 改内存；
2. 原本的 `run_command("saveenv",0)` 现在是 `run sv`；
3. `sv` 执行 `setenv bootcmd '<BootWeb 链>'`，把内存里的 bootcmd 改回来；
4. **不写 flash**，env 区保持安装器写入的 BootWeb 链；
5. 调用方 `getenv("bootcmd")` 拿到 BootWeb 链，本次启动生效；下次启动重复同样过程。

## 4. 安全设计（ctl 实现）

- **模式搜索**：不硬编码偏移，按 `"saveenv\0"` + 后续 22 字节 `"lseek=0x%lx\n\0\0\0\0U-Boot"` 唯一定位；多个匹配即拒绝写入。
- **地址门禁**：补丁点必须 ≥ `0x60000`，整块落在 `[0x60000, env_off)`，Stage 1 与验签前缀绝不擦写。
- **读改写**：整块 128 KiB 读出 → 改 8 字节 → 校验上下文 → 擦除 → 写入 → 回读 → 校验除 8 字节外逐字节一致；失败自动回滚原块。
- **CRC 保护**：安装的 code 区 CRC 用 `code_crc_ex()` 把补丁 8 字节归一化后再算，因此打补丁不会被误判为篡改；其余字节任何变化仍会中止安装。
- **恢复原厂**：设备侧 `ubi_flash.c` 恢复 OEM env 时过滤掉 `sv`，避免残留 sv 在 hook 存在时重新写回 BootWeb 链。
- `.flags` 已彻底移除，不再生成、不再作为护栏。

## 5. 命令

```text
zx_bootweb_ctl saveenv-hook check     # 只读探测补丁状态
zx_bootweb_ctl saveenv-hook apply     # 应用补丁（安装时自动执行）
zx_bootweb_ctl saveenv-hook revert    # 还原原厂字符串
zx_bootweb_ctl status                 # 输出 saveenv_hook: applied/original/not-applicable
```

## 6. 串口 U-Boot 下的保存

`saveenv` 命令名已被占用为 `run sv`，直接敲 `saveenv` 会报未知命令。需要保存时用：

```text
env save
```

`env save` 是 `env` 命令的 `save` 子命令，处理函数与 `saveenv` 相同（`0x88019aa0`），不受字符串替换影响。

## 7. 待验证 / 风险

- 真机验证：冷启动、重启 2 次以上确认 bootcmd 不再回写；串口无验错。
- 若某机型 U-Boot 构建中 `"saveenv"` 字符串上下文不同，`ctl` 返回 `not-applicable`，安装仍继续但 bootcmd 可能回写；`status` 会显示。
- 补丁块必须非坏块；坏块时拒绝并报错。
