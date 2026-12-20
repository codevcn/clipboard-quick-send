"""
End-to-end browser verification harness for Clipboard Quick Send website (_site/).
Covers R1-A03 (manifest states, JS disabled, empty notes, checksum copy failure)
and R1-A06 (320/768/1440 full-page PNGs, scrollWidth + bounding-box clipping,
200% text zoom at 320px, WCAG AA contrast across states, prefers-reduced-motion,
keyboard navigation, and Vietnamese Be Vietnam Pro font verification).
Uses Python stdlib + Playwright only (zero website runtime dependencies).
"""

from __future__ import annotations

import functools
import http.server
import json
import math
import os
import pathlib
import sys
import threading
from typing import Any

from playwright.sync_api import sync_playwright

ROOT = pathlib.Path(__file__).resolve().parents[2]
SITE_DIR = ROOT / "_site"
OUT_DIR = pathlib.Path(
    os.environ.get("CQS_WEB_VERIFY_OUT", str(ROOT / ".taste-skill" / "verify-r2"))
)
OUT_DIR.mkdir(parents=True, exist_ok=True)


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format: str, *args: Any) -> None:
        return


def start_server(directory: pathlib.Path) -> tuple[http.server.ThreadingHTTPServer, str]:
    handler = functools.partial(QuietHandler, directory=str(directory))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, f"http://127.0.0.1:{port}/"


def parse_rgb(color: str) -> tuple[int, int, int, float]:
    color = color.strip()
    if color.startswith("rgba(") and color.endswith(")"):
        parts = [float(x.strip()) for x in color[5:-1].split(",")]
        return int(parts[0]), int(parts[1]), int(parts[2]), parts[3]
    if color.startswith("rgb(") and color.endswith(")"):
        parts = [float(x.strip()) for x in color[4:-1].split(",")]
        return int(parts[0]), int(parts[1]), int(parts[2]), 1.0
    return 0, 0, 0, 0.0


def rel_luminance(rgb: tuple[int, int, int]) -> float:
    def ch(v: int) -> float:
        s = v / 255.0
        return s / 12.92 if s <= 0.03928 else ((s + 0.055) / 1.055) ** 2.4

    r, g, b = rgb
    return 0.2126 * ch(r) + 0.7152 * ch(g) + 0.0722 * ch(b)


def contrast_ratio(fg: tuple[int, int, int], bg: tuple[int, int, int]) -> float:
    l1, l2 = rel_luminance(fg), rel_luminance(bg)
    hi, lo = max(l1, l2), min(l1, l2)
    return (hi + 0.05) / (lo + 0.05)


def measure_contrast(page, selector: str, state: str = "default") -> dict[str, Any]:
    loc = page.locator(selector).first
    loc.scroll_into_view_if_needed()
    if state == "hover":
        loc.hover()
        page.wait_for_timeout(180)
    elif state == "focus":
        # Trigger genuine keyboard focus-visible ring (not script focus alone)
        prev = loc.evaluate(
            """(el) => {
              const all = [...document.querySelectorAll('a[href], button:not([disabled]), summary, [tabindex]:not([tabindex="-1"])')];
              const idx = all.indexOf(el);
              if (idx > 0) { all[idx - 1].focus(); return true; }
              return false;
            }"""
        )
        if prev:
            page.keyboard.press("Tab")
        else:
            loc.focus()
        page.wait_for_timeout(80)
    elif state == "active":
        box = loc.bounding_box()
        if box:
            page.mouse.move(box["x"] + box["width"] / 2, box["y"] + box["height"] / 2)
            page.mouse.down()
            page.wait_for_timeout(120)
    info = loc.evaluate(
        """(el) => {
          const cs = getComputedStyle(el);
          let bg = cs.backgroundColor;
          let cur = el;
          while (cur && (bg === 'rgba(0, 0, 0, 0)' || bg === 'transparent')) {
            cur = cur.parentElement;
            if (cur) bg = getComputedStyle(cur).backgroundColor;
          }
          if (!bg || bg === 'rgba(0, 0, 0, 0)' || bg === 'transparent') bg = 'rgb(255, 255, 255)';
          return {
            color: cs.color,
            bg,
            fontSize: parseFloat(cs.fontSize),
            fontWeight: parseInt(cs.fontWeight, 10) || 400,
            outlineColor: cs.outlineColor,
            outlineWidth: cs.outlineWidth,
            outlineStyle: cs.outlineStyle,
            text: (el.textContent || '').trim().slice(0, 48)
          };
        }"""
    )
    if state == "active":
        page.mouse.up()
    fg_rgb = parse_rgb(info["color"])[:3]
    bg_rgb = parse_rgb(info["bg"])[:3]
    ratio = round(contrast_ratio(fg_rgb, bg_rgb), 2)
    large = info["fontSize"] >= 24.0 or (info["fontSize"] >= 18.66 and info["fontWeight"] >= 700)
    min_req = 3.0 if large else 4.5
    focus_ok = True
    if state == "focus":
        focus_ok = info["outlineStyle"] != "none" and info["outlineWidth"] != "0px"
    return {
        "selector": selector,
        "state": state,
        "fg": info["color"],
        "bg": info["bg"],
        "fontSize": info["fontSize"],
        "fontWeight": info["fontWeight"],
        "ratio": ratio,
        "minRequired": min_req,
        "outline": f"{info['outlineWidth']} {info['outlineStyle']} {info['outlineColor']}",
        "pass": ratio >= min_req and focus_ok,
        "sample": info["text"],
    }


def check_layout_and_clipping(page, vw: int) -> dict[str, Any]:
    return page.evaluate(
        """(vw) => {
          const de = document.documentElement;
          const overflow = de.scrollWidth - de.clientWidth;
          const selectors = [
            '.site-header',
            '.brand',
            '.nav-toggle',
            '.hero-title',
            '.cta-group',
            '.demo-shell',
            '.download-panel',
            '.checksum-row',
            '.checksum-value',
            '.verify-details',
            '.site-footer'
          ];
          const clipped = [];
          for (const sel of selectors) {
            document.querySelectorAll(sel).forEach((el, idx) => {
              const cs = getComputedStyle(el);
              if (cs.display === 'none' || cs.visibility === 'hidden') return;
              const r = el.getBoundingClientRect();
              if (r.width === 0 || r.height === 0) return;
              if (r.right > vw + 1.5 || r.left < -1.5) {
                clipped.push({ sel, idx, left: Math.round(r.left * 10) / 10, right: Math.round(r.right * 10) / 10, vw });
              }
            });
          }
          // Check text-level horizontal overflow on header brand specifically
          const brandSpan = document.querySelector('.brand span');
          let brandOverflow = false;
          if (brandSpan) {
            const range = document.createRange();
            range.selectNodeContents(brandSpan);
            const rects = [...range.getClientRects()];
            brandOverflow = rects.some((rc) => rc.right > vw + 1.5 || rc.left < -1.5);
          }
          return {
            viewportWidth: vw,
            scrollWidth: de.scrollWidth,
            clientWidth: de.clientWidth,
            overflow,
            clipped,
            brandOverflow
          };
        }""",
        vw,
    )


def main() -> int:
    if not (SITE_DIR / "index.html").exists():
        print("ERROR: _site/index.html missing; run node website/build-site.mjs first.", file=sys.stderr)
        return 1

    server, base_url = start_server(SITE_DIR)
    report: dict[str, Any] = {"base_url": base_url, "checks": {}}
    failures: list[str] = []

    def record(name: str, ok: bool, detail: Any) -> None:
        report["checks"][name] = {"pass": ok, "detail": detail}
        status = "PASS" if ok else "FAIL"
        print(f"[{status}] {name}")
        if not ok:
            failures.append(f"{name}: {json.dumps(detail, ensure_ascii=False)}")

    try:
        with sync_playwright() as p:
            exe_candidates = [
                r"C:\Program Files\Google\Chrome\Application\chrome.exe",
                r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
                "/usr/bin/google-chrome",
                "/usr/bin/chromium",
            ]
            exe = next((c for c in exe_candidates if pathlib.Path(c).exists()), None)
            browser = p.chromium.launch(executable_path=exe) if exe else p.chromium.launch()

            # 1. Responsive screenshots + clipping + font + live manifest (1440, 768, 320)
            responsive_results = {}
            for name, vw, vh in [
                ("desktop_1440", 1440, 900),
                ("tablet_768", 768, 1024),
                ("mobile_320", 320, 740),
            ]:
                ctx = browser.new_context(viewport={"width": vw, "height": vh}, device_scale_factor=1)
                page = ctx.new_page()
                console_errs: list[str] = []
                page_errs: list[str] = []
                page.on("console", lambda m: console_errs.append(m.text) if m.type == "error" else None)
                page.on("pageerror", lambda e: page_errs.append(str(e)))
                page.goto(base_url, wait_until="networkidle")
                page.evaluate("() => document.fonts.ready")
                # Force reveals visible for full-page inspection
                page.evaluate(
                    """() => {
                      document.querySelectorAll('.reveal').forEach(el => el.classList.add('is-visible'));
                    }"""
                )
                page.wait_for_timeout(200)
                shot_path = OUT_DIR / f"{name}.png"
                page.screenshot(path=str(shot_path), full_page=True, type="png")
                layout = check_layout_and_clipping(page, vw)
                ok_layout = layout["overflow"] <= 0 and not layout["clipped"] and not layout["brandOverflow"]
                responsive_results[name] = {
                    **layout,
                    "screenshot": str(shot_path),
                    "bytes": shot_path.stat().st_size,
                    "consoleErrors": console_errs,
                    "pageErrors": page_errs,
                }
                record(
                    f"responsive_{name}",
                    ok_layout and not console_errs and not page_errs,
                    responsive_results[name],
                )
                if name == "desktop_1440":
                    # Vietnamese font verification
                    font_info = page.evaluate(
                        """() => {
                          const loaded = [...document.fonts]
                            .filter(f => f.status === 'loaded')
                            .map(f => ({ family: f.family, weight: f.weight, unicodeRange: f.unicodeRange }));
                          const vnSample = 'Truyền clipboard qua Wi-Fi nội bộ — Tiếng Việt ăâđêôơư ệồử';
                          const check400 = document.fonts.check('400 16px "Be Vietnam Pro"', vnSample);
                          const check700 = document.fonts.check('700 32px "Be Vietnam Pro"', vnSample);
                          const h1Font = getComputedStyle(document.querySelector('h1')).fontFamily;
                          return { loadedCount: loaded.length, loaded, check400, check700, h1Font };
                        }"""
                    )
                    record(
                        "vietnamese_fonts_loaded",
                        font_info["loadedCount"] >= 8 and font_info["check400"] and font_info["check700"],
                        font_info,
                    )

                    # Live manifest consistency check (Hero vs Download vs SHA vs Notes)
                    manifest_disk = json.loads((SITE_DIR / "update-manifest.json").read_text(encoding="utf-8"))
                    consistency = page.evaluate(
                        """() => ({
                          winHrefs: [...document.querySelectorAll('[data-manifest-href="windows"]')].map(e => e.getAttribute('href')),
                          andHrefs: [...document.querySelectorAll('[data-manifest-href="android"]')].map(e => e.getAttribute('href')),
                          winVers: [...document.querySelectorAll('[data-manifest-text="windows.version"]')].map(e => e.textContent.trim()),
                          andVers: [...document.querySelectorAll('[data-manifest-text="android.version"]')].map(e => e.textContent.trim()),
                          winMeta: document.querySelector('[data-manifest-text="windows.meta"]')?.textContent.trim(),
                          andMeta: document.querySelector('[data-manifest-text="android.meta"]')?.textContent.trim(),
                          winNotes: document.querySelector('[data-manifest-text="windows.notes"]')?.textContent.trim(),
                          andNotes: document.querySelector('[data-manifest-text="android.notes"]')?.textContent.trim(),
                          winSha: document.querySelector('[data-manifest-text="windows.sha256"]')?.textContent.trim(),
                          andSha: document.querySelector('[data-manifest-text="android.sha256"]')?.textContent.trim(),
                          verify: document.querySelector('[data-manifest-text="verify.commands"]')?.textContent.trim(),
                          status: document.getElementById('manifest-status')?.textContent.trim()
                        })"""
                    )
                    w, a = manifest_disk["windows"], manifest_disk["android"]
                    ok_sync = (
                        all(h == w["downloadUrl"] for h in consistency["winHrefs"])
                        and len(consistency["winHrefs"]) == 2
                        and all(h == a["downloadUrl"] for h in consistency["andHrefs"])
                        and len(consistency["andHrefs"]) == 2
                        and all(v == f"v{w['version']}" for v in consistency["winVers"])
                        and all(v == f"v{a['versionName']}" for v in consistency["andVers"])
                        and f"build {a['versionCode']}" in consistency["andMeta"]
                        and consistency["winSha"] == w["sha256"]
                        and consistency["andSha"] == a["sha256"]
                        and "Get-FileHash" in consistency["verify"]
                        and "sha256sum" in consistency["verify"]
                        and "shasum -a 256" in consistency["verify"]
                        and "Đã đồng bộ trực tiếp" in consistency["status"]
                    )
                    record("manifest_live_consistency", ok_sync, consistency)

                    # WCAG AA contrast across states
                    contrast_targets = [
                        ("h1.hero-title", "default"),
                        (".lead", "default"),
                        (".nav-links a", "default"),
                        (".nav-links a", "hover"),
                        (".nav-links a[data-ts-keep]", "default"),
                        (".ts-button--primary", "default"),
                        (".ts-button--primary", "hover"),
                        (".ts-button--primary", "active"),
                        (".ts-button--primary", "focus"),
                        (".ts-button--dark", "default"),
                        (".ts-button--dark", "hover"),
                        (".ts-button--dark", "active"),
                        (".segmented button[aria-pressed='true']", "default"),
                        (".segmented button[aria-pressed='false']", "default"),
                        (".segmented button[aria-pressed='false']", "hover"),
                        ("#steps h2", "default"),
                        ("#steps .step-item p", "default"),
                        ("#steps .steps-note", "default"),
                        (".download-notice", "default"),
                        (".download-version", "default"),
                        (".download-meta", "default"),
                        (".copy-btn", "default"),
                        (".copy-btn", "hover"),
                        (".docs-list a .docs-title", "default"),
                        (".docs-list a .docs-desc", "default"),
                        (".site-footer", "default"),
                    ]
                    c_results = [measure_contrast(page, sel, st) for sel, st in contrast_targets]
                    ok_contrast = all(r["pass"] for r in c_results)
                    record("wcag_aa_contrast_states", ok_contrast, c_results)

                    # Copy failure check: both clipboard API reject and execCommand false -> "Lỗi chép"
                    copy_fail_res = page.evaluate(
                        """async () => {
                          Object.defineProperty(navigator, 'clipboard', {
                            configurable: true,
                            value: { writeText: () => Promise.reject(new Error('denied')) }
                          });
                          document.execCommand = () => false;
                          const btn = document.querySelector('[data-copy-target="windows.sha256"]');
                          btn.click();
                          await new Promise(r => setTimeout(r, 80));
                          return { text: btn.textContent.trim(), hasCopiedClass: btn.classList.contains('is-copied') };
                        }"""
                    )
                    # Note: when navigator.clipboard exists and rejects, copyTextSafe throws -> "Lỗi chép".
                    # Also test execCommand=false fallback path directly when navigator.clipboard is undefined!
                    copy_exec_false_res = page.evaluate(
                        """async () => {
                          Object.defineProperty(navigator, 'clipboard', {
                            configurable: true,
                            value: undefined
                          });
                          document.execCommand = () => false;
                          const btn = document.querySelector('[data-copy-target="android.sha256"]');
                          btn.click();
                          await new Promise(r => setTimeout(r, 80));
                          return { text: btn.textContent.trim(), hasCopiedClass: btn.classList.contains('is-copied') };
                        }"""
                    )
                    record(
                        "checksum_copy_failure_honesty",
                        copy_fail_res["text"] == "Lỗi chép"
                        and not copy_fail_res["hasCopiedClass"]
                        and copy_exec_false_res["text"] == "Lỗi chép"
                        and not copy_exec_false_res["hasCopiedClass"],
                        {"clipboardReject": copy_fail_res, "execCommandFalse": copy_exec_false_res},
                    )
                ctx.close()

            # 2. 200% text zoom reflow at 320px
            ctx_z = browser.new_context(viewport={"width": 320, "height": 740})
            page_z = ctx_z.new_page()
            page_z.goto(base_url, wait_until="networkidle")
            page_z.evaluate(
                """() => {
                  document.documentElement.style.fontSize = '32px';
                  document.querySelectorAll('.reveal').forEach(el => el.classList.add('is-visible'));
                }"""
            )
            page_z.wait_for_timeout(150)
            zoom_shot = OUT_DIR / "reflow_320_200pct.png"
            page_z.screenshot(path=str(zoom_shot), full_page=False, type="png")
            zoom_layout = check_layout_and_clipping(page_z, 320)
            zoom_layout["screenshot"] = str(zoom_shot)
            # Also capture 320px 200% zoom Download section (R2-O03 extra evidence)
            page_z.locator("#download").scroll_into_view_if_needed()
            page_z.wait_for_timeout(120)
            zoom_dl_shot = OUT_DIR / "reflow_320_200pct_download.png"
            page_z.screenshot(path=str(zoom_dl_shot), full_page=False, type="png")
            zoom_layout["downloadScreenshot"] = str(zoom_dl_shot)
            # Flag exact brand/header/panel/checksum clipping
            record(
                "reflow_320_text_zoom_200pct",
                zoom_layout["overflow"] <= 0 and not zoom_layout["brandOverflow"] and not zoom_layout["clipped"],
                zoom_layout,
            )
            ctx_z.close()

            # 3. prefers-reduced-motion: reduce check
            ctx_rm = browser.new_context(viewport={"width": 1440, "height": 900}, reduced_motion="reduce")
            page_rm = ctx_rm.new_page()
            page_rm.goto(base_url, wait_until="networkidle")
            rm_info = page_rm.evaluate(
                """() => {
                  const btn = document.querySelector('.ts-button--primary');
                  const seg = document.querySelector('.segmented button');
                  const rev = document.querySelector('.reveal');
                  return {
                    scrollBehavior: getComputedStyle(document.documentElement).scrollBehavior,
                    btnTransitionDuration: getComputedStyle(btn).transitionDuration,
                    segTransitionDuration: getComputedStyle(seg).transitionDuration,
                    revealTransform: getComputedStyle(rev).transform,
                    hasActiveNoneRule: [...document.styleSheets].some(ss => {
                      try {
                        return [...ss.cssRules].some(r =>
                          r.type === CSSRule.MEDIA_RULE &&
                          r.conditionText.includes('prefers-reduced-motion: reduce') &&
                          [...r.cssRules].some(ir => ir.selectorText?.includes('.ts-button:active') && ir.style?.transform === 'none')
                        );
                      } catch { return false; }
                    })
                  };
                }"""
            )
            record(
                "prefers_reduced_motion",
                rm_info["scrollBehavior"] == "auto"
                and rm_info["btnTransitionDuration"] == "0s"
                and rm_info["segTransitionDuration"] == "0s"
                and rm_info["revealTransform"] == "none"
                and rm_info["hasActiveNoneRule"],
                rm_info,
            )
            ctx_rm.close()

            # 4. Keyboard navigation across menu, demo, switcher, copy, details
            ctx_kb = browser.new_context(viewport={"width": 390, "height": 844})
            page_kb = ctx_kb.new_page()
            page_kb.goto(base_url, wait_until="networkidle")
            # Tab to skip link then brand then Menu button
            page_kb.keyboard.press("Tab")
            skip_focused = page_kb.evaluate("() => document.activeElement?.className || ''")
            toggle = page_kb.locator("[data-nav-toggle]")
            toggle.focus()
            page_kb.keyboard.press("Enter")
            expanded_open = toggle.get_attribute("aria-expanded")
            page_kb.keyboard.press("Escape")
            expanded_closed = toggle.get_attribute("aria-expanded")
            focus_returned = page_kb.evaluate("() => document.activeElement?.hasAttribute('data-nav-toggle') === true")

            # Shift+Tab works
            page_kb.keyboard.press("Shift+Tab")
            shift_tab_target = page_kb.evaluate("() => document.activeElement?.className || ''")

            # Demo direction + kind via Space/Enter
            dir_btn = page_kb.locator('[data-demo-dir="w2a"]')
            dir_btn.focus()
            page_kb.keyboard.press("Space")
            dir_pressed = dir_btn.get_attribute("aria-pressed")
            kind_btn = page_kb.locator('[data-demo-kind="image"]')
            kind_btn.focus()
            page_kb.keyboard.press("Enter")
            kind_pressed = kind_btn.get_attribute("aria-pressed")
            demo_channel = page_kb.locator("[data-demo-channel]").text_content().strip()

            # Screenshot switcher via Enter
            win_tab = page_kb.locator('[data-shot-switcher="win-preview"] button').nth(2)
            win_tab.focus()
            page_kb.keyboard.press("Enter")
            win_src = page_kb.locator("#win-preview").get_attribute("src")

            # Details verify toggle via Enter
            summary = page_kb.locator(".verify-details summary")
            summary.focus()
            page_kb.keyboard.press("Enter")
            details_open = page_kb.locator(".verify-details").evaluate("el => el.open")

            kb_detail = {
                "skip_focused": skip_focused,
                "expanded_open": expanded_open,
                "expanded_closed": expanded_closed,
                "focus_returned": focus_returned,
                "shift_tab_target": shift_tab_target,
                "dir_pressed": dir_pressed,
                "kind_pressed": kind_pressed,
                "demo_channel": demo_channel,
                "win_src": win_src,
                "details_open": details_open,
            }
            record(
                "keyboard_navigation",
                "skip-link" in skip_focused
                and expanded_open == "true"
                and expanded_closed == "false"
                and focus_returned
                and "brand" in shift_tab_target
                and dir_pressed == "true"
                and kind_pressed == "true"
                and "HTTPS" in demo_channel
                and "windows_settings.png" in (win_src or "")
                and details_open is True,
                kb_detail,
            )
            ctx_kb.close()

            # 5. Manifest error & fallback states
            manifest_states = [
                ("manifest_http_500", lambda r: r.fulfill(status=500, body="Internal Error"), "dự phòng"),
                ("manifest_abort", lambda r: r.abort(), "dự phòng"),
                ("manifest_malformed_json", lambda r: r.fulfill(status=200, content_type="application/json", body="{bad"), "dự phòng"),
                (
                    "manifest_invalid_schema_js_url",
                    lambda r: r.fulfill(
                        status=200,
                        content_type="application/json",
                        body=json.dumps({
                            "schemaVersion": 1,
                            "windows": {
                                "version": "9.9.9",
                                "downloadUrl": "javascript:alert(1)",
                                "sha256": "a" * 64,
                                "sizeBytes": 123,
                                "notes": "bad",
                            },
                            "android": {
                                "versionName": "9.9.9",
                                "versionCode": 99,
                                "downloadUrl": "javascript:alert(2)",
                                "sha256": "b" * 64,
                                "sizeBytes": 456,
                                "notes": "bad",
                            },
                        }),
                    ),
                    "dự phòng",
                ),
                (
                    "manifest_invalid_semver_leading_zero",
                    lambda r: r.fulfill(
                        status=200,
                        content_type="application/json",
                        body=json.dumps({
                            "schemaVersion": 1,
                            "windows": {
                                "version": "01.5.2",
                                "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v01.5.2/ClipboardQuickSend-Setup-01.5.2-win64.exe",
                                "sha256": "a" * 64,
                                "sizeBytes": 123,
                                "notes": "bad",
                            },
                            "android": {
                                "versionName": "1.6.0",
                                "versionCode": 9,
                                "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk",
                                "sha256": "b" * 64,
                                "sizeBytes": 456,
                                "notes": "ok",
                            },
                        }),
                    ),
                    "dự phòng",
                ),
                (
                    "manifest_invalid_url_port_443",
                    lambda r: r.fulfill(
                        status=200,
                        content_type="application/json",
                        body=json.dumps({
                            "schemaVersion": 1,
                            "windows": {
                                "version": "1.5.2",
                                "downloadUrl": "https://github.com:443/codevcn/clipboard-quick-send/releases/download/v1.5.2/ClipboardQuickSend-Setup-1.5.2-win64.exe",
                                "sha256": "a" * 64,
                                "sizeBytes": 123,
                                "notes": "bad",
                            },
                            "android": {
                                "versionName": "1.6.0",
                                "versionCode": 9,
                                "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk?",
                                "sha256": "b" * 64,
                                "sizeBytes": 456,
                                "notes": "bad",
                            },
                        }),
                    ),
                    "dự phòng",
                ),
                (
                    "manifest_invalid_url_fragment_userinfo",
                    lambda r: r.fulfill(
                        status=200,
                        content_type="application/json",
                        body=json.dumps({
                            "schemaVersion": 1,
                            "windows": {
                                "version": "1.5.2",
                                "downloadUrl": "https://@github.com/codevcn/clipboard-quick-send/releases/download/v1.5.2/ClipboardQuickSend-Setup-1.5.2-win64.exe",
                                "sha256": "a" * 64,
                                "sizeBytes": 123,
                                "notes": "bad",
                            },
                            "android": {
                                "versionName": "1.6.0",
                                "versionCode": 9,
                                "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk#",
                                "sha256": "b" * 64,
                                "sizeBytes": 456,
                                "notes": "bad",
                            },
                        }),
                    ),
                    "dự phòng",
                ),
            ]
            for sname, handler, expected_status_sub in manifest_states:
                ctx_m = browser.new_context(viewport={"width": 1280, "height": 800})
                page_m = ctx_m.new_page()
                page_m.route("**/update-manifest.json", handler)
                page_m.goto(base_url, wait_until="networkidle")
                page_m.wait_for_timeout(150)
                st = page_m.evaluate(
                    """() => ({
                      status: document.getElementById('manifest-status')?.textContent.trim(),
                      winHref: document.querySelector('[data-manifest-href="windows"]')?.getAttribute('href'),
                      andHref: document.querySelector('[data-manifest-href="android"]')?.getAttribute('href'),
                      anyJsHref: [...document.querySelectorAll('a[href]')].some(a => a.getAttribute('href').toLowerCase().startsWith('javascript:'))
                    })"""
                )
                record(
                    sname,
                    expected_status_sub in (st["status"] or "")
                    and "Đã đồng bộ trực tiếp" not in (st["status"] or "")
                    and st["anyJsHref"] is False
                    and st["winHref"].startswith("https://github.com/"),
                    st,
                )
                ctx_m.close()

            # 6. Valid manifest with EMPTY notes clears stale fallback notes
            base_manifest = json.loads((SITE_DIR / "update-manifest.json").read_text(encoding="utf-8"))
            empty_notes_manifest = json.loads(json.dumps(base_manifest))
            empty_notes_manifest["windows"]["notes"] = ""
            empty_notes_manifest["android"]["notes"] = ""
            ctx_en = browser.new_context(viewport={"width": 1280, "height": 800})
            page_en = ctx_en.new_page()
            page_en.route(
                "**/update-manifest.json",
                lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps(empty_notes_manifest)),
            )
            page_en.goto(base_url, wait_until="networkidle")
            page_en.wait_for_timeout(150)
            en_state = page_en.evaluate(
                """() => {
                  const wn = document.querySelector('[data-manifest-text="windows.notes"]');
                  const an = document.querySelector('[data-manifest-text="android.notes"]');
                  return {
                    winNotesText: wn?.textContent,
                    winNotesDisplay: wn ? getComputedStyle(wn).display : null,
                    andNotesText: an?.textContent,
                    andNotesDisplay: an ? getComputedStyle(an).display : null
                  };
                }"""
            )
            record(
                "manifest_empty_notes_clears_fallback",
                en_state["winNotesText"] == ""
                and en_state["winNotesDisplay"] == "none"
                and en_state["andNotesText"] == ""
                and en_state["andNotesDisplay"] == "none",
                en_state,
            )
            ctx_en.close()

            # 7. JavaScript disabled check
            ctx_nojs = browser.new_context(viewport={"width": 1280, "height": 800}, java_script_enabled=False)
            page_nojs = ctx_nojs.new_page()
            page_nojs.goto(base_url, wait_until="load")
            nojs_state = page_nojs.evaluate(
                """() => ({
                  winHref: document.querySelector('[data-manifest-href="windows"]')?.getAttribute('href'),
                  andHref: document.querySelector('[data-manifest-href="android"]')?.getAttribute('href'),
                  winVer: document.querySelector('[data-manifest-text="windows.version"]')?.textContent.trim(),
                  andVer: document.querySelector('[data-manifest-text="android.version"]')?.textContent.trim(),
                  winShaLen: (document.querySelector('[data-manifest-text="windows.sha256"]')?.textContent.trim() || '').length,
                  andShaLen: (document.querySelector('[data-manifest-text="android.sha256"]')?.textContent.trim() || '').length,
                  status: document.getElementById('manifest-status')?.textContent.trim(),
                  hasTokensLeft: /__[A-Z_]+__/.test(document.documentElement.innerHTML),
                  navLinksVisible: getComputedStyle(document.querySelector('.nav-links')).display !== 'none'
                })"""
            )
            record(
                "javascript_disabled_fallback",
                nojs_state["winHref"].startswith("https://github.com/")
                and nojs_state["andHref"].startswith("https://github.com/")
                and nojs_state["winShaLen"] == 64
                and nojs_state["andShaLen"] == 64
                and "Đã đồng bộ trực tiếp" not in nojs_state["status"]
                and nojs_state["hasTokensLeft"] is False
                and nojs_state["navLinksVisible"] is True,
                nojs_state,
            )
            ctx_nojs.close()

            browser.close()
    finally:
        server.shutdown()

    out_json = OUT_DIR / "browser_verify_report.json"
    out_json.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"REPORT_SAVED={out_json}")
    if failures:
        print("FAILURES:")
        for f in failures:
            print(" -", f)
        return 1
    print(f"ALL_BROWSER_CHECKS_PASSED={len(report['checks'])}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
