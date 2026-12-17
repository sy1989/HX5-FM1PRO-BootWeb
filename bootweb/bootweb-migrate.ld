/* 迁移版 BootWeb 链接脚本：基址 0x81000000。
 * 与 bootweb.ld 完全同构，仅 RAM ORIGIN 不同 —— 同一组 .o 分别链接出
 * 标准版(0x8f000000)与迁移版(0x81000000)。0x81000000 是 Syzygy 改版
 * U-Boot 的 o 链 `go 81000000 wps` 写死的跳转地址：只有链接在此基址的
 * 镜像才能被他的引导链直接加载执行（迁移触发器 argv="wps" 由 main.c
 * 检测）。引导内核的地址(0x8c000000 FIT / 内核 entry)与本基址无关，
 * 两版镜像行为完全一致，仅落点不同。 */
ENTRY(_start)

MEMORY
{
	RAM (rwx) : ORIGIN = 0x81000000, LENGTH = 0x00400000
}

SECTIONS
{
	. = 0x81000000;

	.text.boot : {
		KEEP(*(.text.boot))
	} > RAM

	.text : ALIGN(8) {
		*(.text .text.*)
	} > RAM

	.rodata : ALIGN(8) {
		*(.rodata .rodata.*)
	} > RAM

	.data : ALIGN(8) {
		*(.data .data.*)
	} > RAM

	. = ALIGN(16);
	__bss_start = .;
	.bss (NOLOAD) : {
		*(.bss .bss.*)
		*(COMMON)
	} > RAM
	. = ALIGN(16);
	__bss_end = .;

	. = ALIGN(64);
	_stack_bottom = .;
	. += 0x10000;
	_stack_top = .;

	_image_end = .;
}
