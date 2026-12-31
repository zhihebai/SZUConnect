#!/usr/bin/env python3
"""Generate SZUConnect icons with Pillow and Node.js sharp (override via SZU_SHARP).

The macOS app reads shared/icon/app-icon.svg and app-icon-small.svg as masters.
Windows ICOs use shared/windows masters. The iOS and legacy tray SVGs use geometry.
"""
import argparse
import io
import json
import math
import os
import pathlib
import struct
import subprocess
import tempfile
import zlib

from PIL import Image, PngImagePlugin

ROOT = pathlib.Path(__file__).resolve().parents[1]
ICON = ROOT / "shared" / "icon"
MAC_ASSETS = ROOT / "macos/SZUConnect/Assets.xcassets"
WIN_ICONS = ROOT / "windows/SZUConnect/resources/icons"
SHARP = os.environ.get("SZU_SHARP", "sharp")
STATES = ["idle", "online", "attention", "paused", "busy"]
TILE = "#18397A"          # deep ink blue tile
DOT = "#8DB4FF"           # the signal source, one step lighter than the accent
BADGE = {"online": "#2EA043", "attention": "#D9A02B", "paused": "#D64545", "busy": "#4C82F0"}


def connection_mark(color, small=False, dot_color=None):
    """Draw two Wi-Fi arcs above a rounded cable cradle, centred on the 1024 canvas."""
    w = 72 if small else 58                        # stroke width; heavier for 16-32 px
    cx = 512
    r_out, r_in = (262, 168) if not small else (270, 172)
    half = 47                                      # each arc spans +-47 degrees around straight up
    dot_r = 44 if small else 38
    cradle_w = 372 if not small else 384           # outer width of the U
    cradle_h = 86
    gap = 92 if small else 96                      # empty band between the source dot and the cradle
    # vertical layout measured from the arc apex, then shifted so the bounding box is centred
    apex = r_out                                   # apex distance above the dot centre
    top = -(apex + w / 2)                          # top of the outer arc stroke, relative to dot centre
    cradle_top = dot_r + gap
    bottom = cradle_top + cradle_h + w / 2
    cy = 512 - (top + bottom) / 2                  # dot centre y
    def arc(r):
        a = math.radians(half)
        x = r * math.sin(a); y = r * math.cos(a)
        return f'M{cx - x:.2f} {cy - y:.2f} A{r} {r} 0 0 1 {cx + x:.2f} {cy - y:.2f}'
    x0, x1 = cx - cradle_w / 2 + w / 2, cx + cradle_w / 2 - w / 2
    yt, yb = cy + cradle_top, cy + cradle_top + cradle_h
    rad = 34
    cradle = (f'M{x0:.2f} {yt:.2f} V{yb - rad:.2f} Q{x0:.2f} {yb:.2f} {x0 + rad:.2f} {yb:.2f} '
              f'H{x1 - rad:.2f} Q{x1:.2f} {yb:.2f} {x1:.2f} {yb - rad:.2f} V{yt:.2f}')
    dot = dot_color or color
    return (f'<g fill="none" stroke="{color}" stroke-width="{w}" stroke-linecap="round" stroke-linejoin="round">'
            f'<path d="{arc(r_out)}"/><path d="{arc(r_in)}"/><path d="{cradle}"/></g>'
            f'<circle cx="{cx}" cy="{cy:.2f}" r="{dot_r}" fill="{dot}"/>')


def platform_app_svg(platform):
    """Keep the iOS and Windows artwork independent of the macOS SVG masters."""
    if platform == "ios":
        body = f'<rect width="1024" height="1024" fill="{TILE}"/>'
    elif platform == "windows":
        body = f'<rect x="64" y="64" width="896" height="896" rx="200" fill="{TILE}"/>'
    else:
        raise ValueError(platform)
    return ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1024 1024" width="1024" height="1024">'
            '<!-- SZUConnect original artwork: Wi-Fi arcs over a cable cradle on an ink-blue tile. -->'
            + body + connection_mark("#FFFFFF", platform == "windows", DOT) + '</svg>')


def glyph(state, color, size=32):
    """Windows notification area icon with a separate status badge."""
    s = float(size)
    w = s * 0.105
    cx, cy = s * 0.5, s * 0.70
    r_out, r_in, dot = s * 0.40, s * 0.245, s * 0.075
    half = math.radians(47)

    def arc(r):
        return (f'M{cx - r * math.sin(half):.2f} {cy - r * math.cos(half):.2f} '
                f'A{r:.2f} {r:.2f} 0 0 1 {cx + r * math.sin(half):.2f} {cy - r * math.cos(half):.2f}')

    has_badge = state != "idle"
    rb = s * 0.22
    bx, by = s * 0.775, s * 0.775
    opacity = 0.55 if state == "idle" else 1
    fan = (f'<g fill="none" stroke="{color}" stroke-width="{w:.2f}" stroke-linecap="round" opacity="{opacity}">'
           f'<path d="{arc(r_out)}"/><path d="{arc(r_in)}"/></g>'
           f'<circle cx="{cx:.2f}" cy="{cy:.2f}" r="{dot:.2f}" fill="{color}" opacity="{opacity}"/>')
    badge = ""
    if has_badge:
        sw = rb * 0.30
        ink = "#FFFFFF"
        badge += (f'<circle cx="{bx:.2f}" cy="{by:.2f}" r="{rb:.2f}" fill="{BADGE[state]}" '
                  f'stroke="{"#202020" if color == "#FFFFFF" else "#F3F3F3"}" stroke-width="{s * 0.05:.2f}"/>')
        k = rb * 0.58
        common = f'stroke="{ink}" stroke-width="{sw:.2f}" stroke-linecap="round" stroke-linejoin="round" fill="none"'
        if state == "online":
            badge += f'<path d="M{bx - k * 0.85:.2f} {by + k * 0.05:.2f} L{bx - k * 0.2:.2f} {by + k * 0.62:.2f} L{bx + k * 0.9:.2f} {by - k * 0.55:.2f}" {common}/>'
        elif state == "attention":
            badge += (f'<path d="M{bx:.2f} {by - k * 0.9:.2f} L{bx:.2f} {by + k * 0.15:.2f}" {common}/>'
                      f'<circle cx="{bx:.2f}" cy="{by + k * 0.78:.2f}" r="{sw * 0.62:.2f}" fill="{ink}"/>')
        elif state == "paused":
            for dx in (-0.42, 0.42):
                badge += f'<path d="M{bx + k * dx:.2f} {by - k * 0.72:.2f} L{bx + k * dx:.2f} {by + k * 0.72:.2f}" {common}/>'
        elif state == "busy":
            rr = k * 0.95
            badge += (f'<path d="M{bx:.2f} {by - rr:.2f} A{rr:.2f} {rr:.2f} 0 1 1 {bx - rr * 0.95:.2f} {by + rr * 0.32:.2f}" {common}/>')
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {size} {size}" width="{size}" height="{size}">'
            f'<!-- SZUConnect status glyph ({state}), original artwork -->' + fan + badge + '</svg>')


def render(jobs):
    """jobs: list of (svg_text, size) -> list of PIL images, rendered by librsvg at the exact size."""
    with tempfile.TemporaryDirectory() as tmp:
        spec = []
        for index, (svg, size) in enumerate(jobs):
            src = pathlib.Path(tmp) / f"{index}.svg"
            src.write_text(svg, "utf-8")
            spec.append({"src": str(src), "out": str(pathlib.Path(tmp) / f"{index}.png"), "size": size})
        script = ("const sharp=require(process.argv[1]);const jobs=JSON.parse(require('fs').readFileSync(process.argv[2],'utf8'));"
                  "(async()=>{for(const j of jobs){const svg=require('fs').readFileSync(j.src);"
                  "const m=/viewBox=\"0 0 ([0-9.]+)/.exec(svg.toString());const vb=m?parseFloat(m[1]):j.size;"
                  "await sharp(svg,{density:72*j.size/vb}).resize(j.size,j.size).png().toFile(j.out);}})()"
                  ".catch(e=>{console.error(e);process.exit(1)});")
        spec_path = pathlib.Path(tmp) / "jobs.json"
        spec_path.write_text(json.dumps(spec))
        subprocess.run(["node", "-e", script, SHARP, str(spec_path)], check=True)
        return [Image.open(item["out"]).convert("RGBA").copy() for item in spec]


def png_bytes(image):
    buffer = io.BytesIO()
    image.save(buffer, format="PNG", optimize=True)
    return buffer.getvalue()


def write_ico(path, images):
    # Windows 11 decodes PNG icon entries at every size, including tray sizes.
    blobs = [png_bytes(img) for img in images]
    out = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    for img, blob in zip(images, blobs):
        w = img.size[0]
        out += struct.pack("<BBBBHHII", 0 if w >= 256 else w, 0 if w >= 256 else w, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    path.write_bytes(out + b"".join(blobs))


def mac_png_bytes(image):
    """Keep the original PNG encoding even with Pillow wheels that bundle zlib-ng."""
    chunks = PngImagePlugin.getchunks(image, optimize=True)
    filtered = zlib.decompress(b"".join(data for kind, data, _ in chunks if kind == b"IDAT"))
    encoder = zlib.compressobj(level=9, memLevel=9, strategy=zlib.Z_FILTERED)
    packed = encoder.compress(filtered) + encoder.flush()
    output = io.BytesIO()
    output.write(b"\x89PNG\r\n\x1a\n")
    for kind, data, _ in chunks:
        if kind != b"IDAT":
            PngImagePlugin.putchunk(output, kind, data)
        elif packed:
            for offset in range(0, len(packed), 65536):
                PngImagePlugin.putchunk(output, kind, packed[offset:offset + 65536])
            packed = b""
    return output.getvalue()


def write_icns(path, by_size):
    types = [("icp4", 16), ("icp5", 32), ("icp6", 64), ("ic07", 128), ("ic08", 256), ("ic09", 512), ("ic10", 1024),
             ("ic11", 32), ("ic12", 64), ("ic13", 256), ("ic14", 512)]
    body = b""
    for kind, size in types:
        data = by_size[size]
        body += kind.encode("ascii") + struct.pack(">I", len(data) + 8) + data
    path.write_bytes(b"icns" + struct.pack(">I", len(body) + 8) + body)


def write_macos_icons():
    master = (ICON / "app-icon.svg").read_text("utf-8")
    small = (ICON / "app-icon-small.svg").read_text("utf-8")
    appicon = MAC_ASSETS / "MacIconV2.appiconset"
    display = MAC_ASSETS / "AppIconDisplay.imageset"
    paths = {appicon / f"mac-{size}@{scale}x.png": size * scale
             for size in (16, 32, 128, 256, 512) for scale in (1, 2)}
    for scale, suffix in enumerate(("", "@2x", "@3x"), start=1):
        paths[display / f"app-icon-display{suffix}.png"] = 64 * scale
    paths[ICON / "app-icon-1024.png"] = 1024
    sizes = sorted(set(paths.values()))
    images = render([(small if size <= 32 else master, size) for size in sizes])
    rasters = {size: mac_png_bytes(image) for size, image in zip(sizes, images)}
    appicon.mkdir(parents=True, exist_ok=True)
    display.mkdir(parents=True, exist_ok=True)
    for path, size in paths.items():
        path.write_bytes(rasters[size])
    write_icns(ICON / "SZUConnect.icns", rasters)


def write_windows_icons():
    WIN_ICONS.mkdir(parents=True, exist_ok=True)
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    tray_sizes = sizes[:7]
    masters = ROOT / "shared/windows"
    app = (masters / "app-icon-small.svg").read_text("utf-8")
    jobs = [(app, size) for size in sizes]
    trays = {}
    for state in ("idle", "online", "attention", "disconnected", "busy"):
        source = (masters / "tray" / f"{state}.svg").read_text("utf-8")
        for theme, color in (("light", "#1B1B1B"), ("dark", "#FFFFFF")):
            svg = source.replace("#1B1B1B", color)
            trays[f"tray-{state}-{theme}"] = svg
            jobs.extend((svg, size) for size in tray_sizes)
    images = render(jobs)
    write_ico(WIN_ICONS / "app.ico", images[:len(sizes)])
    for index, name in enumerate(trays):
        start = len(sizes) + index * len(tray_sizes)
        write_ico(WIN_ICONS / f"{name}.ico", images[start:start + len(tray_sizes)])


def write_other_assets():
    ios = platform_app_svg("ios")
    for state in STATES:
        for theme, color in (("light", "#1B1B1B"), ("dark", "#FFFFFF")):
            (ICON / f"tray-{state}-{theme}.svg").write_text(glyph(state, color) + "\n", "utf-8")
    (ICON / "app-icon-full.svg").write_text(ios + "\n", "utf-8")
    image, = render([(ios, 1024)])
    image.convert("RGB").save(MAC_ASSETS / "AppIcon.appiconset/ios-1024.png", optimize=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    scope = parser.add_mutually_exclusive_group()
    scope.add_argument("--macos-only", action="store_true", help="Regenerate only macOS app and in-app icons")
    scope.add_argument("--windows-only", action="store_true", help="Regenerate only Windows ICO containers")
    options = parser.parse_args()
    if not options.windows_only:
        write_macos_icons()
        print("macOS app icons written")
    if not options.macos_only:
        write_windows_icons()
        print("Windows icons written: all sizes retained, lossless PNG entries")
        if not options.windows_only:
            write_other_assets()
            print("iOS and tray artwork written")


if __name__ == "__main__":
    main()
