#!/usr/bin/env python3
"""Wrap raw ARM64 standalone binary into a 64-byte U-Boot Legacy uImage."""
import struct
import sys
import zlib

IH_MAGIC = 0x27051956
IH_OS_U_BOOT = 17
IH_ARCH_ARM64 = 22
IH_TYPE_STANDALONE = 1
IH_COMP_NONE = 0

# Pad the file out to a whole 128 KiB multiple (NAND-friendly), matching the
# U-Boot "nand read ... 0x40000" whole-region read.  The uImage header keeps
# the real payload length, so bootm never loads the 0xFF tail.
ALIGN = 128 * 1024


def main():
    if len(sys.argv) not in (4, 5):
        print(f"Usage: {sys.argv[0]} <in.bin> <out.uImage> <load_addr_hex> [image_name]")
        return 1
    in_path, out_path, addr_s = sys.argv[1], sys.argv[2], sys.argv[3]
    img_name = sys.argv[4] if len(sys.argv) == 5 else "F7610U BootWeb"
    addr = int(addr_s, 16)
    data = open(in_path, "rb").read()
    dcrc = zlib.crc32(data) & 0xFFFFFFFF
    name = img_name.encode("ascii").ljust(32, b"\x00")[:32]
    hdr_wo_hcrc = struct.pack(
        ">IIIIIIIBBBB32s",
        IH_MAGIC,
        0,
        0,
        len(data),
        addr,
        addr,
        dcrc,
        IH_OS_U_BOOT,
        IH_ARCH_ARM64,
        IH_TYPE_STANDALONE,
        IH_COMP_NONE,
        name,
    )
    hcrc = zlib.crc32(hdr_wo_hcrc) & 0xFFFFFFFF
    hdr = struct.pack(
        ">IIIIIIIBBBB32s",
        IH_MAGIC,
        hcrc,
        0,
        len(data),
        addr,
        addr,
        dcrc,
        IH_OS_U_BOOT,
        IH_ARCH_ARM64,
        IH_TYPE_STANDALONE,
        IH_COMP_NONE,
        name,
    )
    # 128 KiB alignment; 0xFF tail keeps NAND pages in erased state.
    pad = -(len(data) + 64) % ALIGN
    with open(out_path, "wb") as f:
        f.write(hdr)
        f.write(data)
        f.write(b"\xff" * pad)
    total = 64 + len(data) + pad
    print(f"Created {out_path}: payload={len(data)} B, total={total} B "
          f"(aligned to {ALIGN // 1024} KiB), dcrc=0x{dcrc:08x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
