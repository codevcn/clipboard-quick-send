#!/usr/bin/env python3
"""
Sync single-source SVG branding (branding/logo.svg ONLY) into optimized platform assets for:
  - Android (VectorDrawable adaptive icons + WebP mipmaps)
  - Windows App & System Tray (multi-size .ico including light/dark tray variants)
  - Inno Setup Installer (wizard BMP banners)

Run from repository root:
  python scripts/sync-branding.py
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
BRANDING_DIR = ROOT / "branding"
MASTER_SVG = BRANDING_DIR / "logo.svg"
DIST_DIR = BRANDING_DIR / "dist"

ANDROID_RES = ROOT / "apps" / "android" / "app" / "src" / "main" / "res"
WINDOWS_ASSETS = ROOT / "apps" / "windows" / "assets"

BRAND_SLATE = "#14212B"
BRAND_TEAL = "#0D9488"
BRAND_MINT = "#2DD4BF"
BRAND_WHITE = "#FFFFFF"
BRAND_ICE = "#F8FAFC"


def find_browser() -> str:
    candidates = [
        shutil.which("chrome"),
        shutil.which("msedge"),
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
    ]
    for c in candidates:
        if c and Path(c).exists():
            return str(c)
    raise RuntimeError("Headless Chrome or Microsoft Edge not found for SVG rasterization.")


def render_svg_to_png(browser_exe: str, svg_path: Path, out_png: Path, size: int) -> None:
    out_png.parent.mkdir(parents=True, exist_ok=True)
    # Chrome on Windows enforces a minimum window width (~500px); render at >=512px
    # pinned at (0,0) and crop/downsample cleanly so small sizes are never blank.
    render_px = max(size, 512)
    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        html_path = td_path / "render.html"
        profile_dir = td_path / "profile"
        profile_dir.mkdir(exist_ok=True)
        svg_uri = svg_path.resolve().as_uri()
        html = (
            "<!doctype html><html><body style='margin:0;padding:0;background:transparent;overflow:hidden;'>"
            f"<img src='{svg_uri}' width='{render_px}' height='{render_px}' style='display:block;position:fixed;left:0;top:0;'/>"
            "</body></html>"
        )
        html_path.write_text(html, encoding="utf-8")
        cmd = [
            browser_exe,
            "--headless=new",
            "--disable-gpu",
            "--no-sandbox",
            "--default-background-color=00000000",
            f"--user-data-dir={profile_dir}",
            f"--window-size={render_px},{render_px}",
            f"--screenshot={out_png.resolve()}",
            html_path.resolve().as_uri(),
        ]
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    with Image.open(out_png) as img:
        img_rgba = img.convert("RGBA")
        if img_rgba.size != (render_px, render_px):
            img_rgba = img_rgba.crop((0, 0, min(img_rgba.width, render_px), min(img_rgba.height, render_px)))
        if img_rgba.size != (size, size):
            img_rgba = img_rgba.resize((size, size), Image.Resampling.LANCZOS)
        img_rgba.save(out_png)


def extract_paths(svg_path: Path) -> tuple[float, float, list[dict[str, str]]]:
    tree = ET.parse(svg_path)
    root = tree.getroot()
    vb = root.attrib.get("viewBox", "0 0 256 256").split()
    vb_w = float(vb[2]) if len(vb) == 4 else 256.0
    vb_h = float(vb[3]) if len(vb) == 4 else 256.0

    items: list[dict[str, str]] = []
    for elem in root.iter():
        tag = elem.tag.split("}")[-1]
        if tag == "path" and "d" in elem.attrib:
            items.append({
                "d": " ".join(elem.attrib["d"].split()),
                "fill": elem.attrib.get("fill", "#000000"),
                "fill_rule": elem.attrib.get("fill-rule", "nonzero"),
            })
        elif tag == "rect":
            x = float(elem.attrib.get("x", 0))
            y = float(elem.attrib.get("y", 0))
            w = float(elem.attrib.get("width", 0))
            h = float(elem.attrib.get("height", 0))
            rx = min(float(elem.attrib.get("rx", 0)), w / 2, h / 2)
            if rx > 0:
                d = (
                    f"M {x+rx} {y} H {x+w-rx} A {rx} {rx} 0 0 1 {x+w} {y+rx} "
                    f"V {y+h-rx} A {rx} {rx} 0 0 1 {x+w-rx} {y+h} "
                    f"H {x+rx} A {rx} {rx} 0 0 1 {x} {y+h-rx} "
                    f"V {y+rx} A {rx} {rx} 0 0 1 {x+rx} {y} Z"
                )
            else:
                d = f"M {x} {y} H {x+w} V {y+h} H {x} Z"
            items.append({"d": d, "fill": elem.attrib.get("fill", "#000000"), "fill_rule": "nonzero"})
        elif tag == "circle":
            cx = float(elem.attrib.get("cx", 0))
            cy = float(elem.attrib.get("cy", 0))
            r = float(elem.attrib.get("r", 0))
            d = f"M {cx-r} {cy} A {r} {r} 0 1 0 {cx+r} {cy} A {r} {r} 0 1 0 {cx-r} {cy} Z"
            items.append({"d": d, "fill": elem.attrib.get("fill", "#000000"), "fill_rule": "nonzero"})
    return vb_w, vb_h, items


def make_recolored_svg(src_svg: Path, out_svg: Path, color_map: dict[str, str] | None = None,
                       mono_color: str | None = None, tile_bg: str | None = None,
                       tile_scale: float = 0.64, small_stroke_boost: float = 0.0,
                       tile_border: str | None = None) -> None:
    vb_w, vb_h, items = extract_paths(src_svg)
    lines = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {int(vb_w)} {int(vb_h)}" width="{int(vb_w)}" height="{int(vb_h)}">',
        '  <title>Clipboard Quick Send</title>',
    ]
    if tile_bg:
        if tile_border:
            sw = vb_w * 0.02
            inset = sw / 2.0
            lines.append(
                f'  <rect x="{inset:.2f}" y="{inset:.2f}" width="{vb_w - sw:.2f}" height="{vb_h - sw:.2f}" '
                f'rx="{int(vb_w*0.22)}" fill="{tile_bg}" stroke="{tile_border}" stroke-width="{sw:.2f}"/>'
            )
        else:
            lines.append(f'  <rect x="0" y="0" width="{int(vb_w)}" height="{int(vb_h)}" rx="{int(vb_w*0.22)}" fill="{tile_bg}"/>')
        pad = (1.0 - tile_scale) * vb_w / 2.0
        lines.append(f'  <g transform="translate({pad:.2f},{pad:.2f}) scale({tile_scale:.4f})">')
    for it in items:
        fill = it["fill"]
        if mono_color:
            fill = mono_color
        elif color_map:
            fill = color_map.get(fill.lower(), fill)
        fr = ' fill-rule="evenodd"' if it["fill_rule"] == "evenodd" else ""
        stroke = f' stroke="{fill}" stroke-width="{small_stroke_boost:g}" stroke-linejoin="round"' if small_stroke_boost > 0 else ""
        lines.append(f'  <path fill="{fill}"{fr}{stroke} d="{it["d"]}"/>')
    if tile_bg:
        lines.append("  </g>")
    lines.append("</svg>\n")
    out_svg.parent.mkdir(parents=True, exist_ok=True)
    out_svg.write_text("\n".join(lines), encoding="utf-8")


def write_android_vectors() -> None:
    vb_w, vb_h, items = extract_paths(MASTER_SVG)

    def emit_vector(path_out: Path, canvas_dp: int, scale: float, force_color: str | None) -> None:
        path_out.parent.mkdir(parents=True, exist_ok=True)
        tx = (canvas_dp - vb_w * (canvas_dp / vb_w) * scale) / 2.0
        ty = tx
        s = (canvas_dp / vb_w) * scale
        buf = [
            f'<vector xmlns:android="http://schemas.android.com/apk/res/android"',
            f'    android:width="{canvas_dp}dp"',
            f'    android:height="{canvas_dp}dp"',
            f'    android:viewportWidth="{vb_w:g}"',
            f'    android:viewportHeight="{vb_h:g}">',
        ]
        # Scale inside viewport using group around 256x256
        offset = (vb_w * (1.0 - scale)) / 2.0
        buf.append(
            f'    <group android:translateX="{offset:.3f}" android:translateY="{offset:.3f}" '
            f'android:scaleX="{scale:.4f}" android:scaleY="{scale:.4f}">'
        )
        for it in items:
            fill = force_color if force_color else it["fill"]
            fill_type = ' android:fillType="evenOdd"' if it["fill_rule"] == "evenodd" else ""
            buf.append(f'        <path android:fillColor="{fill}"{fill_type} android:pathData="{it["d"]}"/>')
        buf.append("    </group>")
        buf.append("</vector>\n")
        path_out.write_text("\n".join(buf), encoding="utf-8")

    # Adaptive icon foreground (full two-tone Dot Matrix inside 62% safe zone on Ice Surface #F8FAFC background)
    emit_vector(ANDROID_RES / "drawable" / "ic_launcher_foreground.xml", 108, 0.62, None)
    # Monochrome themed icon (Android 13+) keeps solid single color
    emit_vector(ANDROID_RES / "drawable" / "ic_launcher_monochrome.xml", 108, 0.62, BRAND_WHITE)
    # Full-color brand logo vector for in-app header
    emit_vector(ANDROID_RES / "drawable" / "ic_brand_logo.xml", 48, 0.90, None)

    bg_xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        "<resources>\n"
        f'    <color name="ic_launcher_background">{BRAND_ICE}</color>\n'
        "</resources>\n"
    )
    (ANDROID_RES / "values").mkdir(parents=True, exist_ok=True)
    (ANDROID_RES / "values" / "ic_launcher_background.xml").write_text(bg_xml, encoding="utf-8")

    anydpi = ANDROID_RES / "mipmap-anydpi-v26"
    anydpi.mkdir(parents=True, exist_ok=True)
    adaptive_xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
        '    <background android:drawable="@color/ic_launcher_background"/>\n'
        '    <foreground android:drawable="@drawable/ic_launcher_foreground"/>\n'
        '    <monochrome android:drawable="@drawable/ic_launcher_monochrome"/>\n'
        "</adaptive-icon>\n"
    )
    (anydpi / "ic_launcher.xml").write_text(adaptive_xml, encoding="utf-8")
    (anydpi / "ic_launcher_round.xml").write_text(adaptive_xml, encoding="utf-8")


def build_rounded_mask(size: int, radius: int) -> Image.Image:
    mask = Image.new("L", (size, size), 0)
    draw = ImageDraw.Draw(mask)
    draw.rounded_rectangle([(0, 0), (size - 1, size - 1)], radius=radius, fill=255)
    return mask


def sync_all() -> None:
    if not MASTER_SVG.exists():
        raise FileNotFoundError(f"Missing master logo: {MASTER_SVG}")

    browser = find_browser()
    DIST_DIR.mkdir(parents=True, exist_ok=True)
    WINDOWS_ASSETS.mkdir(parents=True, exist_ok=True)

    # 1. Derive all SVG variants strictly from MASTER_SVG (branding/logo.svg single source of truth).
    #    - Windows app.ico (Option B): original colors (#14212B + #0D9488) directly on transparent background.
    #    - Android launcher tile (logo-app-tile.svg): Ice Surface #F8FAFC tile preserving two-tone clarity.
    win_app_svg = DIST_DIR / "logo-win-app.svg"
    win_app_small_svg = DIST_DIR / "logo-win-app-small.svg"
    app_tile_svg = DIST_DIR / "logo-app-tile.svg"
    app_tile_small_svg = DIST_DIR / "logo-app-tile-small.svg"
    tray_light_svg = DIST_DIR / "logo-tray-light.svg"
    tray_dark_svg = DIST_DIR / "logo-tray-dark.svg"
    make_recolored_svg(MASTER_SVG, win_app_svg)
    make_recolored_svg(MASTER_SVG, win_app_small_svg, small_stroke_boost=2.5)
    make_recolored_svg(MASTER_SVG, app_tile_svg, tile_bg=BRAND_ICE, tile_scale=0.72, tile_border="#CBD5E1")
    make_recolored_svg(MASTER_SVG, app_tile_small_svg, tile_bg=BRAND_ICE, tile_scale=0.76, small_stroke_boost=2.5, tile_border="#CBD5E1")
    make_recolored_svg(MASTER_SVG, tray_light_svg, small_stroke_boost=3.0)
    make_recolored_svg(MASTER_SVG, tray_dark_svg, color_map={BRAND_SLATE.lower(): BRAND_ICE, BRAND_TEAL.lower(): BRAND_MINT}, small_stroke_boost=3.0)
    make_recolored_svg(MASTER_SVG, DIST_DIR / "logo-mono.svg", mono_color=BRAND_TEAL)

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        win_512 = td_path / "win_512.png"
        win_small_64 = td_path / "win_small_64.png"
        tile_512 = td_path / "tile_512.png"
        tray_light_64 = td_path / "tray_light_64.png"
        tray_dark_64 = td_path / "tray_dark_64.png"
        wizard_mark_512 = td_path / "wizard_mark_512.png"
        brand_512 = td_path / "brand_512.png"

        wizard_mark_svg = td_path / "wizard_mark.svg"
        make_recolored_svg(MASTER_SVG, wizard_mark_svg, color_map={BRAND_SLATE.lower(): BRAND_ICE, BRAND_TEAL.lower(): BRAND_MINT})

        render_svg_to_png(browser, win_app_svg, win_512, 512)
        render_svg_to_png(browser, win_app_small_svg, win_small_64, 64)
        render_svg_to_png(browser, app_tile_svg, tile_512, 512)
        render_svg_to_png(browser, tray_light_svg, tray_light_64, 64)
        render_svg_to_png(browser, tray_dark_svg, tray_dark_64, 64)
        render_svg_to_png(browser, wizard_mark_svg, wizard_mark_512, 512)
        render_svg_to_png(browser, MASTER_SVG, brand_512, 512)

        # Save preview PNGs in branding/dist/
        shutil.copy2(tile_512, DIST_DIR / "app-icon-512.png")
        shutil.copy2(brand_512, DIST_DIR / "logo-512.png")

        win_img_big = Image.open(win_512).convert("RGBA")
        win_img_small = Image.open(win_small_64).convert("RGBA")
        tile_img_big = Image.open(tile_512).convert("RGBA")
        tray_l_img = Image.open(tray_light_64).convert("RGBA")
        tray_d_img = Image.open(tray_dark_64).convert("RGBA")
        wizard_mark_img = Image.open(wizard_mark_512).convert("RGBA")

        # 2. Windows multi-size app.ico (transparent background, original #14212B + #0D9488 colors)
        app_sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
        ico_base = win_img_big.resize((256, 256), Image.Resampling.LANCZOS)
        ico_small = [
            win_img_small.resize((16, 16), Image.Resampling.LANCZOS),
            win_img_small.resize((24, 24), Image.Resampling.LANCZOS),
            win_img_small.resize((32, 32), Image.Resampling.LANCZOS),
            win_img_big.resize((48, 48), Image.Resampling.LANCZOS),
            win_img_big.resize((64, 64), Image.Resampling.LANCZOS),
            win_img_big.resize((128, 128), Image.Resampling.LANCZOS),
        ]
        ico_base.save(
            WINDOWS_ASSETS / "app.ico",
            format="ICO",
            sizes=app_sizes,
            append_images=ico_small,
        )

        # Windows light & dark System Tray icons
        tray_sizes = [(16, 16), (24, 24), (32, 32), (48, 48)]
        for fname, src_img in [("tray-light.ico", tray_l_img), ("tray-dark.ico", tray_d_img)]:
            tray_base = src_img.resize((48, 48), Image.Resampling.LANCZOS)
            tray_small = [src_img.resize((s, s), Image.Resampling.LANCZOS) for s in (16, 24, 32)]
            tray_base.save(WINDOWS_ASSETS / fname, format="ICO", sizes=tray_sizes, append_images=tray_small)

        # 3. Inno Setup wizard BMPs (WizardImageFile 164x314, WizardSmallImageFile 55x58)
        #    Note: BMP has no alpha channel; place transparent mark directly without a white box!
        wizard = Image.new("RGB", (164, 314), (20, 33, 43))  # Deep Slate #14212B
        accent = Image.new("RGB", (164, 8), (13, 148, 136))  # Teal top accent bar
        wizard.paste(accent, (0, 0))
        badge = wizard_mark_img.resize((104, 104), Image.Resampling.LANCZOS)
        wizard.paste(badge, (30, 82), badge)
        wizard.save(WINDOWS_ASSETS / "installer-wizard.bmp", format="BMP")

        small_bmp = Image.new("RGB", (55, 58), (255, 255, 255))
        small_badge = win_img_big.resize((46, 46), Image.Resampling.LANCZOS)
        small_bmp.paste(small_badge, (4, 6), small_badge)
        small_bmp.save(WINDOWS_ASSETS / "installer-small.bmp", format="BMP")

        # 4. Android WebP launcher icons (legacy & round fallbacks)
        densities = {
            "mipmap-mdpi": 48,
            "mipmap-hdpi": 72,
            "mipmap-xhdpi": 96,
            "mipmap-xxhdpi": 144,
            "mipmap-xxxhdpi": 192,
        }
        for folder, px in densities.items():
            d = ANDROID_RES / folder
            d.mkdir(parents=True, exist_ok=True)
            sq = tile_img_big.resize((px, px), Image.Resampling.LANCZOS)
            sq.save(d / "ic_launcher.webp", format="WEBP", lossless=True)

            # Circular version for ic_launcher_round.webp
            circ = Image.new("RGBA", (px, px), (248, 250, 252, 255))
            circ_mask = Image.new("L", (px, px), 0)
            ImageDraw.Draw(circ_mask).ellipse([(0, 0), (px - 1, px - 1)], fill=255)
            inner_logo = Image.open(DIST_DIR / "app-icon-512.png").convert("RGBA").resize((px, px), Image.Resampling.LANCZOS)
            circ.paste(inner_logo, (0, 0), inner_logo)
            out_round = Image.new("RGBA", (px, px), (0, 0, 0, 0))
            out_round.paste(circ, (0, 0), circ_mask)
            out_round.save(d / "ic_launcher_round.webp", format="WEBP", lossless=True)

    # 5. Android VectorDrawable XML adaptive icons
    write_android_vectors()
    print("Synced branding assets successfully:")
    print(f"  - Windows icons: {WINDOWS_ASSETS}")
    print(f"  - Android resources: {ANDROID_RES}")
    print(f"  - Brand previews/SVGs: {DIST_DIR}")


if __name__ == "__main__":
    sync_all()
