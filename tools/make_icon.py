"""Render assets/icon.svg into a multi-size assets/app.ico.

Uses headless Edge/Chrome to rasterize the SVG (so masks/strokes render
correctly) and Pillow only to crop the screenshots. The ICO container is
written by hand with PNG-compressed entries.
"""
import io
import os
import struct
import subprocess
import sys
import tempfile

from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SVG = os.path.join(ROOT, "assets", "icon.svg")
OUT = os.path.join(ROOT, "assets", "app.ico")
SIZES = [16, 24, 32, 48, 64, 128, 256]
BROWSERS = [
    r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
    r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
    r"C:\Program Files\Google\Chrome\Application\chrome.exe",
]


def render(browser, size, tmp):
    html = os.path.join(tmp, f"i{size}.html")
    png = os.path.join(tmp, f"i{size}.png")
    with open(html, "w", encoding="utf-8") as f:
        f.write(
            "<!DOCTYPE html><style>html,body{margin:0;background:transparent}"
            f"img{{display:block;width:{size}px;height:{size}px}}</style>"
            f'<img src="file:///{SVG.replace(os.sep, "/")}">'
        )
    subprocess.run(
        [
            browser, "--headless=new", "--disable-gpu", "--hide-scrollbars",
            "--force-device-scale-factor=1", "--default-background-color=00000000",
            f"--window-size={max(size, 500)},{max(size, 500)}",
            f"--screenshot={png}", "file:///" + html.replace(os.sep, "/"),
        ],
        check=True, capture_output=True, timeout=60,
    )
    im = Image.open(png).convert("RGBA").crop((0, 0, size, size))
    buf = io.BytesIO()
    im.save(buf, "PNG")
    return buf.getvalue()


def main():
    browser = next((b for b in BROWSERS if os.path.exists(b)), None)
    if not browser:
        sys.exit("No Edge/Chrome found")
    with tempfile.TemporaryDirectory() as tmp:
        images = [(s, render(browser, s, tmp)) for s in SIZES]
    header = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries, data = b"", b""
    for size, png in images:
        dim = 0 if size >= 256 else size
        entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(png), offset + len(data))
        data += png
    with open(OUT, "wb") as f:
        f.write(header + entries + data)
    print(f"wrote {OUT} ({len(images)} sizes: {SIZES})")


if __name__ == "__main__":
    main()
