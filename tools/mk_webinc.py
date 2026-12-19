#!/usr/bin/env python3
"""Write the inlined page as a C byte array for the recovery image.

The page is compressed before embedding and served with the matching
Content-Encoding header (BOOTWEB_WEB_ENC, see eth_httpd.c) to shrink the
recovery image. Use gzip (zopfli when available, else zlib level 9): it is
universally supported by browsers, whereas Brotli served from this tiny
embedded HTTP stack triggered ERR_CONTENT_DECODING_FAILED in Chrome even
though the byte stream was valid. The chosen encoding is emitted as
BOOTWEB_WEB_ENC so the firmware always advertises the right one.
"""
import sys
from pathlib import Path

import page


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: mk_webinc.py <output .inc>")
    out = Path(sys.argv[1])
    out.parent.mkdir(parents=True, exist_ok=True)
    data = page.render()
    enc = "gzip"
    try:
        import zopfli.gzip
        blob = zopfli.gzip.compress(data, numiterations=15)
    except ImportError:
        import gzip
        # mtime=0 keeps builds reproducible; level 9 maximizes the saving.
        blob = gzip.compress(data, compresslevel=9, mtime=0)
    if len(blob) >= len(data):
        raise SystemExit("compression did not shrink the page; refusing to embed")
    # Emit an explicit length macro: the blob is a byte array with no NUL
    # terminator, so callers must send exactly BOOTWEB_HTML_LEN bytes.
    # Never use sizeof(BOOTWEB_HTML)-1 here (that truncates the last byte and
    # makes the browser fail with ERR_CONTENT_DECODING_FAILED).
    out.write_text(
        "#define BOOTWEB_WEB_ENC \"" + enc + "\"\n"
        "static const unsigned char BOOTWEB_HTML[]={" +
        ",".join(str(b) for b in blob) + "};\n"
        "#define BOOTWEB_HTML_LEN " + str(len(blob)) + "U\n",
        encoding="utf-8", newline="\n")
    pct = 100 * len(blob) // len(data)
    print(f"web.inc: raw={len(data)} B, {enc}={len(blob)} B ({pct}% of raw)")


if __name__ == "__main__":
    main()
