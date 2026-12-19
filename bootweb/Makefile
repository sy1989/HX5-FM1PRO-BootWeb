ifeq ($(shell command -v aarch64-linux-gnu-gcc 2>/dev/null),)
OPENWRT_STAGING ?= $(firstword $(wildcard /home/wen/WorkBuddy/openwrt/staging_dir /home/wen/WorkBuddy/openwrt1/openwrt/staging_dir))
export STAGING_DIR ?= $(OPENWRT_STAGING)
CROSS_COMPILE ?= $(dir $(firstword $(wildcard $(OPENWRT_STAGING)/toolchain-*/bin/aarch64-openwrt-linux-musl-gcc)))aarch64-openwrt-linux-musl-
else
CROSS_COMPILE ?= aarch64-linux-gnu-
endif
ifeq ($(origin CC),default)
CC := $(CROSS_COMPILE)gcc
endif
OBJCOPY := $(CROSS_COMPILE)objcopy
LINUX_CC ?= $(CC)

# 单一通用镜像: 不按机型固化分区布局, 写入时按固件包 DTB 自动识别
CFLAGS := -Os -ffreestanding -fno-builtin -fno-stack-protector -fno-pic \
	-mstrict-align -mgeneral-regs-only -ffixed-x18 -Wall -Wextra -Werror \
	-fno-asynchronous-unwind-tables -fno-unwind-tables
LD_BASE := -nostdlib -static -Wl,--no-warn-rwx-segments -Wl,--build-id=none

SRCS_C := hw.c ubi_flash.c eth_httpd.c main.c
OBJS := start.o $(SRCS_C:.c=.o)

# 两个构建产物共享同一组 .o，仅链接基址不同:
#   bootweb-g7615.uImage   0x8f000000 标准版（自家 o 链 plain bootm 认头加载）
#   bootweb-migrate.uImage 0x81000000 迁移版（兼容 Syzygy o 链 `go 81000000 wps`）
all: bootweb-g7615.uImage bootweb-migrate.uImage ctl/zx_bootweb_ctl ctl/zx_bootweb_ctl_openwrt

web.inc: ../tools/page.py ../tools/mk_webinc.py ../web/index.html ../web/app.css ../web/core.js ../web/app.js
	python3 ../tools/mk_webinc.py web.inc

%.o: %.c hw.h web.inc eth_zx279132_hw.h
	$(CC) $(CFLAGS) -c $< -o $@

start.o: start.S
	$(CC) $(CFLAGS) -c $< -o $@

bootweb-g7615.elf: $(OBJS) bootweb.ld
	$(CC) $(CFLAGS) $(OBJS) $(LD_BASE) -T bootweb.ld -o $@

bootweb-g7615.bin: bootweb-g7615.elf
	$(OBJCOPY) -O binary $< $@

bootweb-g7615.uImage: bootweb-g7615.bin mkimage_standalone.py
	python3 mkimage_standalone.py bootweb-g7615.bin $@ 0x8f000000 "G7615 BootWeb"

bootweb-migrate.elf: $(OBJS) bootweb-migrate.ld
	$(CC) $(CFLAGS) $(OBJS) $(LD_BASE) -T bootweb-migrate.ld -o $@

bootweb-migrate.bin: bootweb-migrate.elf
	$(OBJCOPY) -O binary $< $@

bootweb-migrate.uImage: bootweb-migrate.bin mkimage_standalone.py
	python3 mkimage_standalone.py bootweb-migrate.bin $@ 0x81000000 "G7615 BootWeb"

ctl/zx_bootweb_ctl: ctl/zx_bootweb_ctl.c
	$(LINUX_CC) -Os -s -static -Wall -Wextra -Werror $< -o $@

ctl/zx_bootweb_ctl_openwrt: ctl/zx_bootweb_ctl.c
	$(LINUX_CC) -DOPENWRT_FIRMWARE -Os -s -static -Wall -Wextra -Werror $< -o $@

clean:
	rm -f *.o *.elf *.bin web.inc bootweb-g7615.uImage bootweb-migrate.uImage \
	      ctl/zx_bootweb_ctl ctl/zx_bootweb_ctl_openwrt

.PHONY: all clean
