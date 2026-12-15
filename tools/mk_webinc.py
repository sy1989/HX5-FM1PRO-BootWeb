#!/usr/bin/env python3
"""Write the inlined page as a C byte array for the recovery image.

The page is gzip-compressed before embedding (served with
"Content-Encoding: gzip", see eth_httpd.c) to shrink the recovery image.
"""
import gzip
import sys
from pathlib import Path

import page

def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: mk_webinc.py <output .inc>")
    out = Path(sys.argv[1])
    out.parent.mkdir(parents=True, exist_ok=True)
    data = page.render()
    # mtime=0 keeps builds reproducible; level 9 maximizes the saving.
    gz = gzip.compress(data, compresslevel=9, mtime=0)
    if len(gz) >= len(data):
        raise SystemExit("gzip did not shrink the page; refusing to embed")
    out.write_text(
        "static const unsigned char BOOTWEB_HTML[]={" + ",".join(str(b) for b in gz) + "};\n",
        encoding="utf-8", newline="\n")
    pct = 100 * len(gz) // len(data)
    print(f"web.inc: raw={len(data)} B, gzip={len(gz)} B ({pct}% of raw)")

if __name__ == "__main__":
    main()
