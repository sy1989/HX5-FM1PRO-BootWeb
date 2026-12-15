#!/usr/bin/env python3
"""Local preview server for BootWeb UI (no device required).

Serves web/ statically and mocks every /api endpoint with values matching a
real HX5-FM1PRO layout. All writes are kept in memory so you can exercise the
bootcmd / env / state panels; they are NOT persisted and disappear on restart.

Usage:  python3 tools/preview_server.py [port]   (default 8080)
"""
import json
import os
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "web")
ROOT = os.path.abspath(ROOT)
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8080

BLOCK = 128 * 1024
MIB = 1024 * 1024

# Runtime-mutable state so POSTs visibly take effect on reload.
STATE = {
    "model": "HX5-FM1PRO (ZX279132)",
    "version": "v2.0-preview",
    "ubi_ready": True,
    "fw_ok": True,
    "oem_k1_ok": True,
    "mode": 0,
    "mac_valid": 1,
    "mac": "00:29:47:12:34:56",
    "sn": "HX5FM1PRO0000001",
    "reserved0": 0x49,          # board HX5(0x40) + delegate(0x08) + oem lock(0x02)
    "layout_lock": 1,           # oem
    "kernel_read": "rawfit",
    "recipe_valid": True,
    "kern_start": 0x01700000,
    "kern_len": 0x02800000,
    "boot": "bootcmd",
    "env_crc_ok": True,
    "kern_start_blk": 184,
    "kern_blocks": 320,
    "ubi_start_blk": 504,
    "ubi_blocks": 1544,
    "bootcmd": "nand read 0x8c000000 0x1700000 0x2800000; bootm 0x8c000000",
    "bootcmd_orig": "nand read 0x8c000000 0x1700000 0x2800000; bootm 0x8c000000",
}

ENV_TEXT = (
    "baudrate=115200\n"
    "bootcmd=" + STATE["bootcmd"] + "\n"
    "bootcmd_orig=" + STATE["bootcmd_orig"] + "\n"
    "ethaddr=00:29:47:12:34:56\n"
    "mtdparts=spi-nand0:3M(u-boot),2M(others),2M(parameter),2M(wlan),8M(usercfg),6M(middle),40M(kernel1),-(ubi)\n"
    "bootargs=console=ttyS0,115200 root=ubi0:rootfs rw\n"
    ".flags=bootcmd:sr"
)

OEM_NAMES = ["u-boot", "others", "parameter tags", "wlan", "usercfg", "middle",
             "kernel1", "kernel2", "osgi1", "osgi2", "plugin_data"]
OEM_SIZES = [3, 2, 2, 2, 8, 6, 40, 40, 50, 50, 53]  # MiB

MIME = {".html": "text/html; charset=utf-8", ".js": "application/javascript; charset=utf-8",
        ".css": "text/css; charset=utf-8", ".png": "image/png", ".ico": "image/x-icon"}


def info_payload():
    parts = [{"idx": i, "name": n, "size": s * MIB} for i, (n, s) in enumerate(zip(OEM_NAMES, OEM_SIZES))]
    return {"model": STATE["model"], "version": STATE["version"],
            "ubi_ready": STATE["ubi_ready"], "fw_ok": STATE["fw_ok"],
            "oem_k1_ok": STATE["oem_k1_ok"], "kernel_bytes": 20 * MIB,
            "bad_blocks": 0, "avg_ec": 3, "parts": parts}


def layout_payload():
    return {"ok": True, "locked": "oem",
            "kern_start": STATE["kern_start_blk"], "kern_blocks": STATE["kern_blocks"],
            "ubi_start": STATE["ubi_start_blk"], "ubi_blocks": STATE["ubi_blocks"],
            "ubi_mb": round(STATE["ubi_blocks"] * BLOCK / MIB),
            "boot": STATE["boot"], "k1_fit": True,
            "kernel_read": STATE["kernel_read"],
            "kern_rec_start": STATE["kern_start"], "kern_rec_len": STATE["kern_len"]}


def state_payload():
    s = STATE
    return {"ok": True, "state_valid": True, "mode": s["mode"],
            "mac_valid": s["mac_valid"], "mac": s["mac"], "sn": s["sn"],
            "reserved0": s["reserved0"], "delegate": bool(s["reserved0"] & 0x08),
            "layout_lock": s["layout_lock"], "kernel_read": s["kernel_read"],
            "kern_start": s["kern_start"], "kern_len": s["kern_len"],
            "recipe_valid": s["recipe_valid"], "env_crc_ok": s["env_crc_ok"],
            "boot": s["boot"], "kern_start_blk": s["kern_start_blk"],
            "kern_blocks": s["kern_blocks"], "ubi_start_blk": s["ubi_start_blk"],
            "ubi_blocks": s["ubi_blocks"],
            "bootcmd": s["bootcmd"], "bootcmd_orig": s["bootcmd_orig"]}


def env_pairs():
    out = []
    for line in ENV_TEXT.split("\n"):
        if "=" in line:
            k, v = line.split("=", 1)
            out.append({"k": k, "v": v})
    return out


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        print("[%s] " % self.command + fmt % args, flush=True)

    def _send(self, code, body, ctype="application/json; charset=utf-8"):
        if isinstance(body, (dict, list)):
            body = json.dumps(body, ensure_ascii=False).encode("utf-8")
        elif isinstance(body, str):
            body = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path.startswith("/api/"):
            return self.api_get(path)
        # static files
        rel = path.lstrip("/") or "index.html"
        fp = os.path.join(ROOT, rel)
        if not os.path.isfile(fp):
            return self._send(404, "Not found", "text/plain")
        ext = os.path.splitext(fp)[1]
        with open(fp, "rb") as f:
            data = f.read()
        self.send_response(200)
        self.send_header("Content-Type", MIME.get(ext, "application/octet-stream"))
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def api_get(self, path):
        if path == "/api/info":
            return self._send(200, info_payload())
        if path == "/api/layout":
            return self._send(200, layout_payload())
        if path == "/api/state":
            return self._send(200, state_payload())
        if path == "/api/bootcmd":
            return self._send(200, {"ok": True, "bootcmd": STATE["bootcmd"], "env_crc_ok": STATE["env_crc_ok"]})
        if path == "/api/env":
            return self._send(200, {"ok": True, "items": env_pairs(), "env_crc_ok": STATE["env_crc_ok"]})
        if path == "/api/env/text":
            return self._send(200, ENV_TEXT, "text/plain; charset=utf-8")
        if path == "/api/env/export":
            # 128 KiB env block image (mostly FF filler) for download demo
            blob = bytearray(b"\xff" * BLOCK)
            return self._send(200, bytes(blob), "application/octet-stream")
        if path == "/api/env/image":
            # 512 KiB skipnand env image: block 0 = good env, rest FF filler
            blob = bytearray(b"\xff" * (4 * BLOCK))
            head = ("bootcmd=" + STATE["bootcmd"] + "\0ethaddr=00:29:47:00:00:32\0").encode("utf-8")
            blob[4:4 + len(head)] = head
            import zlib
            crc = zlib.crc32(bytes(blob[4:])) & 0xffffffff
            blob[0:4] = crc.to_bytes(4, "little")
            return self._send(200, bytes(blob), "application/octet-stream")
        if path.startswith("/api/backup"):
            return self._send(200, b"\xff" * (4 * MIB), "application/octet-stream")
        return self._send(404, {"ok": False, "msg": "unknown api: " + path})

    def do_POST(self):
        global ENV_TEXT
        path = self.path.split("?", 1)[0]
        n = int(self.headers.get("Content-Length", "0") or 0)
        body = self.rfile.read(n).decode("utf-8", "replace").strip() if n else ""

        if path == "/api/bootcmd":
            if body:
                STATE["bootcmd"] = body
                STATE["bootcmd_orig"] = body
                lines = ENV_TEXT.split("\n")
                ENV_TEXT = "\n".join(
                    ("bootcmd=" + body if l.startswith("bootcmd=") else
                     "bootcmd_orig=" + body if l.startswith("bootcmd_orig=") else l)
                    for l in lines)
            return self._send(200, {"ok": True, "msg": "bootcmd 已写入（仅内存预览）"})
        if path == "/api/env/text":
            if body:
                ENV_TEXT = body
                for l in body.split("\n"):
                    if l.startswith("bootcmd="):
                        STATE["bootcmd"] = l.split("=", 1)[1]
            return self._send(200, {"ok": True, "msg": "env 已整块替换（仅内存预览）"})
        if path == "/api/clear_overlay":
            if not STATE.get("ubi_ready"):
                return self._send(200, {"ok": False, "freed": 0,
                                        "msg": "UBI 未就绪，没有可清的 overlay"})
            freed = 42  # 模拟一次典型 overlay 释放量
            return self._send(200, {
                "ok": True, "freed": freed,
                "msg": "已清空 overlay：释放 %d 个块；配置恢复默认，重启后由内核重建空 overlay（仅内存预览）" % freed,
            })
        if path.startswith("/api/layout"):
            return self._send(200, {"ok": True, "msg": "布局已切换（仅内存预览）"})
        if path.startswith("/api/"):
            return self._send(200, {"ok": True, "msg": "操作已模拟（不会真的执行）"})
        return self._send(404, {"ok": False, "msg": "unknown api"})


if __name__ == "__main__":
    srv = ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    print("BootWeb preview: http://127.0.0.1:%d  (serving %s)" % (PORT, ROOT), flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
