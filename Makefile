.PHONY: all bootweb flasher dist clean

# 单一通用镜像: 固件包内 DTB fixed-partitions 运行时自动识别布局
all: bootweb flasher

bootweb:
	$(MAKE) -C bootweb all

flasher: bootweb
	$(MAKE) -C windows-flasher all

dist: bootweb
	mkdir -p dist
	cp bootweb/bootweb-g7615.uImage dist/bootweb-g7615.uImage
	cp bootweb/bootweb-migrate.uImage dist/bootweb-migrate.uImage
	cp bootweb/ctl/zx_bootweb_ctl dist/zx_bootweb_ctl
	cp bootweb/ctl/zx_bootweb_ctl_openwrt dist/zx_bootweb_ctl_openwrt
	$(MAKE) -C windows-flasher dist OUT_DIR="$(abspath dist)"

clean:
	$(MAKE) -C bootweb clean
	$(MAKE) -C windows-flasher clean
	rm -rf dist
