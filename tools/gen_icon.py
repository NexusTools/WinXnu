#!/usr/bin/env python3
"""Generate a multi-resolution Windows .ico directly from assets/icon.svg.

Uses headless Chrome/Chromium or Edge to rasterize the SVG accurately, then
downsamples with high-quality filtering and packs PNG-compressed RGBA frames
(16, 24, 32, 48, 64, 128, 256 px) into the target .ico file.
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

SIZES = [16, 24, 32, 48, 64, 128, 256]


def find_browser() -> str:
    candidates = [
        shutil.which("chrome"),
        shutil.which("chromium"),
        shutil.which("msedge"),
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
    ]
    for path in candidates:
        if path and os.path.isfile(path):
            return path
    raise RuntimeError("No Chromium-based browser found to rasterize icon.svg")


def render_svg_to_png(svg_path: str, out_png: str, render_size: int = 512) -> None:
    browser = find_browser()
    uri = "file:///" + os.path.abspath(svg_path).replace("\\", "/")
    cmd = [
        browser,
        "--headless=new",
        "--disable-gpu",
        "--hide-scrollbars",
        "--default-background-color=00000000",
        f"--window-size={render_size},{render_size}",
        f"--screenshot={os.path.abspath(out_png)}",
        uri,
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    if res.returncode != 0 or not os.path.isfile(out_png):
        raise RuntimeError(f"Browser SVG render failed (rc={res.returncode}): {res.stderr.strip()}")


def resize_png_powershell(src_png: str, dst_png: str, size: int) -> None:
    ps = (
        "Add-Type -AssemblyName System.Drawing; "
        f"$src = [System.Drawing.Bitmap]::FromFile('{src_png}'); "
        f"$dst = New-Object System.Drawing.Bitmap {size}, {size}, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb); "
        "$g = [System.Drawing.Graphics]::FromImage($dst); "
        "$g.Clear([System.Drawing.Color]::Transparent); "
        "$g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic; "
        "$g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality; "
        "$g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality; "
        "$g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality; "
        f"$g.DrawImage($src, 0, 0, {size}, {size}); "
        f"$dst.Save('{dst_png}', [System.Drawing.Imaging.ImageFormat]::Png); "
        "$g.Dispose(); $dst.Dispose(); $src.Dispose();"
    )
    res = subprocess.run(["pwsh", "-NoProfile", "-Command", ps], capture_output=True, text=True, timeout=30)
    if res.returncode != 0 or not os.path.isfile(dst_png):
        raise RuntimeError(f"Resize failed for {size}px: {res.stderr.strip()}")


def write_ico(ico_path: str, png_frames: list[tuple[int, bytes]]) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(ico_path)), exist_ok=True)
    header = struct.pack("<HHH", 0, 1, len(png_frames))
    offset = 6 + 16 * len(png_frames)
    entries = bytearray()
    payload = bytearray()
    for size, data in png_frames:
        w = 0 if size >= 256 else size
        h = 0 if size >= 256 else size
        entries.extend(struct.pack("<BBBBHHII", w, h, 0, 0, 1, 32, len(data), offset))
        payload.extend(data)
        offset += len(data)
    with open(ico_path, "wb") as f:
        f.write(header)
        f.write(entries)
        f.write(payload)


def main() -> int:
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    parser = argparse.ArgumentParser(description="Build Windows icon.ico from icon.svg")
    parser.add_argument("--svg", default=os.path.join(repo_root, "assets", "icon.svg"))
    parser.add_argument("--ico", default=os.path.join(repo_root, "assets", "icon.ico"))
    parser.add_argument("--preview", default=None, help="Optional 256x256 PNG preview path")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="winxnu_ico_") as tmp:
        master = os.path.join(tmp, "master.png")
        render_svg_to_png(args.svg, master, 256)
        frames: list[tuple[int, bytes]] = []
        for s in SIZES:
            out_png = os.path.join(tmp, f"icon_{s}.png")
            resize_png_powershell(master, out_png, s)
            with open(out_png, "rb") as f:
                data = f.read()
            frames.append((s, data))
            if args.preview and s == 256:
                os.makedirs(os.path.dirname(os.path.abspath(args.preview)), exist_ok=True)
                shutil.copyfile(out_png, args.preview)
        write_ico(args.ico, frames)
        print(f"Generated {args.ico} from {args.svg} ({os.path.getsize(args.ico)} bytes, {len(frames)} sizes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
