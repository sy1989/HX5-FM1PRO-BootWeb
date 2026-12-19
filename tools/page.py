"""Fold web/ into one inline document for the recovery image.

The device has no filesystem and the page CSP only allows inline style/script,
so index.html + app.css + core.js + app.js are merged, minified with esbuild
(open source, MIT) and compressed (Brotli preferred, gzip fallback; see
mk_webinc.py) into a single byte array before the firmware is linked.
"""
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WEB = ROOT / "web"
LIMIT = 131072
ESBUILD = "esbuild@0.28.2"
LINK = r'<link rel="stylesheet" href="app\.css(?:\?[^"]*)?">'
SCRIPTS = (
    (r'<script src="core\.js(?:\?[^"]*)?"></script>', "core.js"),
    (r'<script src="app\.js(?:\?[^"]*)?"></script>', "app.js"),
)


def _read(name):
    data = (WEB / name).read_bytes()
    if b"</script" in data.lower() and name.endswith(".js"):
        raise ValueError(f"web/{name} contains a literal </script>")
    return data.decode("utf-8")


def _esbuild(name):
    """Minify web/<name> with esbuild, return the minified text."""
    npx = shutil.which("npx")
    src = WEB / name
    if not npx:
        text = src.read_text(encoding="utf-8")
        # Lightweight fallback when Node.js/esbuild is not installed:
        # strip block comments and leading/trailing line whitespace.
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        text = re.sub(r"(?m)^[ \t]+|[ \t]+$", "", text)
        return re.sub(r"\n{2,}", "\n", text)
    # --charset=utf8 keeps non-ASCII text as UTF-8 instead of \uXXXX escapes
    # (~12 KB smaller raw page, ~1.7 KB smaller once compressed).
    done = subprocess.run(
        [npx, "-y", ESBUILD, str(src), "--minify", "--charset=utf8",
         "--log-level=error"],
        capture_output=True, text=True)
    if done.returncode:
        raise ValueError(f"esbuild failed on {name}: {done.stderr.strip()}")
    return done.stdout


def _syntax_check(html):
    node = shutil.which("node")
    if not node:
        return
    for i, script in enumerate(re.findall(r"<script>(.*?)</script>", html, re.S)):
        with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False, encoding="utf-8") as f:
            f.write(script)
            path = f.name
        try:
            done = subprocess.run([node, "--check", path], capture_output=True, text=True)
            if done.returncode:
                raise ValueError(f"inlined script {i} does not parse: {done.stderr.strip()}")
        finally:
            Path(path).unlink(missing_ok=True)


def render():
    html = _read("index.html")
    if not re.search(LINK, html):
        raise ValueError("web/index.html lost its app.css link")
    html = re.sub(r"<!--.*?-->", "", html, flags=re.S)
    html = re.sub(r"(?m)^[ \t]+", "", html)
    html = re.sub(r">\n<", "><", html)
    html = re.sub(r"\n{2,}", "\n", html)
    css = _esbuild("app.css")
    html = re.sub(LINK, lambda m: "<style>" + css + "</style>", html, count=1)
    for tag, name in SCRIPTS:
        if not re.search(tag, html):
            raise ValueError(f"web/index.html lost {tag}")
        js = _esbuild(name)
        if "</script" in js.lower():
            raise ValueError(f"minified {name} contains a literal </script>")
        html = re.sub(tag, lambda m: "<script>" + js + "</script>", html, count=1)
    page = html.encode("utf-8")
    _syntax_check(html)
    if len(page) > LIMIT:
        raise ValueError(f"single-file page is {len(page)} B, over the {LIMIT} B budget")
    return page


if __name__ == "__main__":
    import sys
    sys.stdout.buffer.write(render())
