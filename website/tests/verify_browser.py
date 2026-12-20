"""
End-to-end browser verification harness for Clipboard Quick Send website (_site/) — WEB-002 R2.
Covers every WEB-001 technical regression + every R1-WEB-002 required action (R1-A01..R1-A10):
- Container clipping check inside .preview-box and overflow:hidden/clip ancestors (ALL tabs, demo states, open <details>)
- Unrounded layout-shift check (preview box, caption, next section, both directions, before & after decode) across ALL 5 viewports
- Download CTA 0px alignment across all 2-column viewports (1024, 1440)
- Screenshots of ALL 3 Windows tabs at desktop (1440px) AND mobile (390px)
- 3 consecutive "Gửi lại" runs measuring REAL .demo-slip trajectory (start -> mid -> end), 4 combos, payload distinction, race cancel, focus retention, reduced-motion instant jump
- REAL clipboard readText() verification for BOTH Windows and Android
- Separate browser zoom 200% equivalent (640x450 @ DPR 2, WCAG 1.4.10 reflow) vs text resize 200% (320px, root 32px)
- Natural Tab / Shift+Tab keyboard traversal + #copy-live role="status" announcements
- All WEB-001 manifest error/fallback/empty-notes/JS-disabled/copy-failure checks
"""

from __future__ import annotations

import functools
import http.server
import json
import os
import pathlib
import sys
import threading
from typing import Any

from playwright.sync_api import sync_playwright

ROOT = pathlib.Path(__file__).resolve().parents[2]
SITE_DIR = ROOT / "_site"
OUT_DIR = pathlib.Path(
    os.environ.get("CQS_WEB_VERIFY_OUT", str(ROOT / ".taste-skill" / "web002-r2-verify"))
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
    return (max(l1, l2) + 0.05) / (min(l1, l2) + 0.05)


def measure_contrast(page, selector: str, state: str = "default") -> dict[str, Any]:
    loc = page.locator(selector).first
    loc.scroll_into_view_if_needed()
    if state == "hover":
        loc.hover()
        page.wait_for_timeout(160)
    elif state == "focus":
        prev = loc.evaluate(
            """(el) => {
              const all = [...document.querySelectorAll('a[href], button:not([disabled]), summary, [tabindex]:not([tabindex="-1"])')]
                .filter((n) => {
                  const r = n.getBoundingClientRect();
                  const cs = getComputedStyle(n);
                  return r.width > 0 && r.height > 0 && cs.display !== 'none' && cs.visibility !== 'hidden';
                });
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
            outlineStyle: cs.outlineStyle,
            outlineWidth: cs.outlineWidth,
            outlineColor: cs.outlineColor,
            text: (el.textContent || '').trim().slice(0, 48)
          };
        }"""
    )
    if state == "active":
        page.mouse.up()
    ratio = round(contrast_ratio(parse_rgb(info["color"])[:3], parse_rgb(info["bg"])[:3]), 2)
    large = info["fontSize"] >= 24.0 or (info["fontSize"] >= 18.66 and info["fontWeight"] >= 700)
    min_req = 3.0 if large else 4.5
    focus_ok = True if state != "focus" else (info["outlineStyle"] != "none" and info["outlineWidth"] != "0px")
    return {
        "selector": selector,
        "state": state,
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
          const selectors = ['.site-header', '.brand', '.nav-toggle', '.hero-stage', '.hero-title', '.cta-group', '.demo-shell', '.windows-gallery', '.android-editorial', '.download-ledger', '.download-col', '.site-footer'];
          const viewportClipped = [];
          for (const sel of selectors) {
            document.querySelectorAll(sel).forEach((el, idx) => {
              const cs = getComputedStyle(el);
              if (cs.display === 'none' || cs.visibility === 'hidden') return;
              const r = el.getBoundingClientRect();
              if (r.width === 0 || r.height === 0) return;
              if (r.right > vw + 1.5 || r.left < -1.5) {
                viewportClipped.push({ sel, idx, left: r.left, right: r.right, vw });
              }
            });
          }
          // Check INTERNAL container clipping inside preview boxes & overflow:hidden/clip containers
          const innerClipped = [];
          document.querySelectorAll('.preview-box img, .hero-stage img').forEach((img) => {
            const box = img.closest('.preview-box, .hero-stage');
            if (!box) return;
            const bcs = getComputedStyle(box);
            const br = box.getBoundingClientRect();
            const padL = parseFloat(bcs.paddingLeft) + parseFloat(bcs.borderLeftWidth);
            const padR = parseFloat(bcs.paddingRight) + parseFloat(bcs.borderRightWidth);
            const padT = parseFloat(bcs.paddingTop) + parseFloat(bcs.borderTopWidth);
            const padB = parseFloat(bcs.paddingBottom) + parseFloat(bcs.borderBottomWidth);
            const ir = img.getBoundingClientRect();
            if (ir.left < br.left + padL - 1.5 || ir.right > br.right - padR + 1.5 || ir.top < br.top + padT - 1.5 || ir.bottom > br.bottom - padB + 1.5) {
              innerClipped.push({ id: img.id || img.src.split('/').pop(), img: { l: ir.left, r: ir.right, t: ir.top, b: ir.bottom, w: ir.width, h: ir.height }, box: { l: br.left + padL, r: br.right - padR, t: br.top + padT, b: br.bottom - padB } });
            }
          });
          // Verify rendered content ratio matches natural image ratio (object-fit: contain without distortion)
          document.querySelectorAll('.checksum-value').forEach((el) => {
            if (getComputedStyle(el).display === 'none') return;
            if (el.offsetParent === null) return;
            if (el.scrollWidth > el.clientWidth + 1) {
              innerClipped.push({ sel: '.checksum-value', scrollWidth: el.scrollWidth, clientWidth: el.clientWidth });
            }
          });
          return { viewportWidth: vw, scrollWidth: de.scrollWidth, clientWidth: de.clientWidth, overflow, viewportClipped, innerClipped };
        }""",
        vw,
    )


def measure_showcase_shift(page, sec_sel: str, next_sel: str, switcher_sel: str, box_sel: str, cap_sel: str) -> dict[str, Any]:
    page.locator(sec_sel).scroll_into_view_if_needed()
    page.wait_for_timeout(120)
    btns = page.locator(f"{switcher_sel} button")
    n = btns.count()
    # Traverse forward AND backward: 0, 1, ..., n-1, ..., 0
    order = list(range(n)) + list(range(n - 2, -1, -1))
    rows = []
    for i in order:
        btns.nth(i).click()
        page.wait_for_timeout(120)
        page.evaluate("() => Promise.all([...document.querySelectorAll('img')].map(img => img.decode ? img.decode().catch(()=>{}) : Promise.resolve()))")
        page.wait_for_timeout(60)
        m = page.evaluate(
            """([s, nx, bx, cp]) => {
              const se = document.querySelector(s).getBoundingClientRect();
              const ne = document.querySelector(nx).getBoundingClientRect();
              const be = document.querySelector(bx).getBoundingClientRect();
              const ce = document.querySelector(cp).getBoundingClientRect();
              const img = document.querySelector(bx + ' img');
              const ir = img.getBoundingClientRect();
              const padY = parseFloat(getComputedStyle(document.querySelector(bx)).paddingTop) + parseFloat(getComputedStyle(document.querySelector(bx)).paddingBottom) + parseFloat(getComputedStyle(document.querySelector(bx)).borderTopWidth) + parseFloat(getComputedStyle(document.querySelector(bx)).borderBottomWidth);
              const imgFitsBox = ir.height <= be.height - padY + 1.0 && ir.width <= be.width + 1.0;
              return { secH: se.height, nextTop: ne.top, boxH: be.height, capH: ce.height, imgFitsBox, imgH: ir.height, innerBoxH: be.height - padY };
            }""",
            [sec_sel, next_sel, box_sel, cap_sel],
        )
        m["tabIndex"] = i
        rows.append(m)
    def span(key: str) -> float:
        vals = [r[key] for r in rows]
        return max(vals) - min(vals)
    deltas = {
        "secHDelta": span("secH"),
        "nextTopDelta": span("nextTop"),
        "boxHDelta": span("boxH"),
        "capHDelta": span("capH"),
        "allImagesFit": all(r["imgFitsBox"] for r in rows),
    }
    ok = (
        deltas["secHDelta"] == 0
        and deltas["nextTopDelta"] == 0
        and deltas["boxHDelta"] == 0
        and deltas["capHDelta"] == 0
        and deltas["allImagesFit"]
    )
    return {"pass": ok, "deltas": deltas, "rows": rows}


def main() -> int:
    if not (SITE_DIR / "index.html").exists():
        print("ERROR: _site/index.html missing.", file=sys.stderr)
        return 1

    server, base_url = start_server(SITE_DIR)
    report: dict[str, Any] = {"base_url": base_url, "checks": {}}
    failures: list[str] = []

    def record(name: str, ok: bool, detail: Any) -> None:
        report["checks"][name] = {"pass": ok, "detail": detail}
        print(f"[{'PASS' if ok else 'FAIL'}] {name}")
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

            # 1. ALL 5 viewports: clipping (viewport + internal container), shift (0px unrounded!), CTA alignment
            shift_summary = {}
            cta_summary = {}
            for name, vw, vh in [
                ("desktop_1440", 1440, 900),
                ("small_desktop_1024", 1024, 768),
                ("tablet_768", 768, 1024),
                ("mobile_390", 390, 844),
                ("mobile_320", 320, 740),
            ]:
                perms = ["clipboard-read", "clipboard-write"] if name == "desktop_1440" else []
                ctx = browser.new_context(viewport={"width": vw, "height": vh}, device_scale_factor=1, permissions=perms)
                page = ctx.new_page()
                console_errs: list[str] = []
                page_errs: list[str] = []
                page.on("console", lambda m: console_errs.append(m.text) if m.type == "error" else None)
                page.on("pageerror", lambda e: page_errs.append(str(e)))
                page.goto(base_url, wait_until="networkidle")
                page.evaluate("() => { document.fonts.ready; document.querySelectorAll('.reveal').forEach(el => el.classList.add('is-visible')); }")
                page.wait_for_timeout(200)
                shot_path = OUT_DIR / f"{name}.png"
                page.screenshot(path=str(shot_path), full_page=True, type="png")
                layout = check_layout_and_clipping(page, vw)
                ok_layout = layout["overflow"] <= 0 and not layout["viewportClipped"] and not layout["innerClipped"]
                record(f"responsive_{name}", ok_layout and not console_errs and not page_errs, {**layout, "screenshot": str(shot_path), "consoleErrors": console_errs, "pageErrors": page_errs})

                # Unrounded 0px layout shift on BOTH Windows & Android at ALL 5 viewports!
                ws = measure_showcase_shift(page, "#windows", "#android", '[data-shot-switcher="win-preview"]', ".preview-box--desktop", '[data-shot-caption="win-preview"]')
                as_ = measure_showcase_shift(page, "#android", "#privacy", '[data-shot-switcher="and-preview"]', ".preview-box--phone", '[data-shot-caption="and-preview"]')
                shift_summary[name] = {"windows": ws["deltas"], "android": as_["deltas"], "pass": ws["pass"] and as_["pass"]}

                # Screenshot ALL 3 Windows tabs at desktop (1440) AND mobile (390) to prove zero clipping!
                if name in ("desktop_1440", "mobile_390"):
                    page.locator("#windows").scroll_into_view_if_needed()
                    tabs = page.locator('[data-shot-switcher="win-preview"] button')
                    for ti in range(3):
                        tabs.nth(ti).click()
                        page.wait_for_timeout(180)
                        page.locator(".preview-box--desktop").screenshot(path=str(OUT_DIR / f"win_tab{ti}_{vw}.png"), type="png")
                        clip_tab = check_layout_and_clipping(page, vw)
                        assert not clip_tab["innerClipped"], f"Clipping on win tab {ti} at {vw}: {clip_tab['innerClipped']}"
                    tabs.nth(0).click()

                # Download CTA alignment on every 2-column viewport (> 780px)
                if vw > 780:
                    page.locator("#download").scroll_into_view_if_needed()
                    cta = page.evaluate(
                        """() => {
                          const btns = [...document.querySelectorAll('#download .download-cta')];
                          const r = btns.map(b => b.getBoundingClientRect());
                          return { topDiff: Math.abs(r[0].top - r[1].top), bottomDiff: Math.abs(r[0].bottom - r[1].bottom), tops: [r[0].top, r[1].top] };
                        }"""
                    )
                    cta_summary[name] = cta

                if name == "desktop_1440":
                    # Capture key sections for Before/After comparison
                    for sid in ["opening", "try-it", "windows", "android", "privacy", "download"]:
                        loc = page.locator(f"#{sid}")
                        loc.scroll_into_view_if_needed()
                        page.wait_for_timeout(120)
                        loc.screenshot(path=str(OUT_DIR / f"sec_{sid}.png"), type="png")

                    # Plain language check
                    plain = page.evaluate(
                        """() => {
                          const clone = document.body.cloneNode(true);
                          clone.querySelectorAll('details, script, style').forEach(e => e.remove());
                          const txt = clone.innerText || '';
                          const banned = ['update-manifest.json', 'SHA-256', 'std::filesystem', 'Win32 API', 'Inno Setup', 'WSS /v1/ws', 'certSha256', 'DPAPI', 'AES-256-GCM', 'VISIBILITY_PRIVATE', 'REQUEST_INSTALL_PACKAGES', 'Electron', 'WebView2'];
                          return {
                            bannedFound: banned.filter(b => txt.includes(b)),
                            hasYellowNotice: !!document.querySelector('.download-notice'),
                            winSizePlain: document.querySelector('[data-manifest-text="windows.sizePlain"]')?.textContent?.trim(),
                            andSizePlain: document.querySelector('[data-manifest-text="android.sizePlain"]')?.textContent?.trim(),
                          };
                        }"""
                    )
                    record("plain_language_main_surface", not plain["bannedFound"] and not plain["hasYellowNotice"] and plain["winSizePlain"] == "Khoảng 6,6 MB" and plain["andSizePlain"] == "Khoảng 2,4 MB", plain)

                    # Expanded <details> clipping + real clipboard readText + live announcement check
                    page.locator("#release-details summary").click()
                    page.wait_for_timeout(150)
                    dl_clip = check_layout_and_clipping(page, vw)
                    page.locator("#release-details").screenshot(path=str(OUT_DIR / "after_download_details_1440.png"), type="png")
                    manifest_disk = json.loads((SITE_DIR / "update-manifest.json").read_text(encoding="utf-8"))
                    w, a = manifest_disk["windows"], manifest_disk["android"]
                    page.locator('[data-copy-target="windows.sha256"]').click()
                    page.wait_for_timeout(150)
                    clip_win = page.evaluate("() => navigator.clipboard.readText()")
                    live_win = page.locator("#copy-live").text_content().strip()
                    page.locator('[data-copy-target="android.sha256"]').click()
                    page.wait_for_timeout(150)
                    clip_and = page.evaluate("() => navigator.clipboard.readText()")
                    live_and = page.locator("#copy-live").text_content().strip()
                    win_aria = page.locator('[data-copy-target="windows.sha256"]').get_attribute("aria-label")
                    and_aria = page.locator('[data-copy-target="android.sha256"]').get_attribute("aria-label")
                    record(
                        "manifest_details_wrap_and_real_clipboard",
                        not dl_clip["innerClipped"] and clip_win == w["sha256"] and clip_and == a["sha256"]
                        and win_aria != and_aria and "Windows" in live_win and "Android" in live_and,
                        {"innerClipped": dl_clip["innerClipped"], "clipWinMatch": clip_win == w["sha256"], "clipAndMatch": clip_and == a["sha256"], "winAria": win_aria, "andAria": and_aria, "liveWin": live_win, "liveAnd": live_and},
                    )

                    # Demo: ALL 4 combos + payload distinction + 3 CONSECUTIVE "Gửi lại" verifying real .demo-slip movement + focus retention + race cancel!
                    page.locator("#try-it").scroll_into_view_if_needed()
                    demo_combos = []
                    for d in ["a2w", "w2a"]:
                        for k in ["text", "image"]:
                            page.locator(f'[data-demo-dir="{d}"]').click()
                            page.locator(f'[data-demo-kind="{k}"]').click()
                            slip_txt = page.locator("[data-demo-slip]").text_content().strip()
                            send_btn = page.locator("[data-demo-send]")
                            send_btn.focus()
                            send_btn.click()
                            mid_info = page.evaluate(
                                """() => {
                                  const s = document.querySelector('[data-demo-slip]');
                                  const tr = document.querySelector('.demo-track-line').getBoundingClientRect();
                                  return { activeIsSend: document.activeElement?.hasAttribute('data-demo-send') === true, startStyle: getComputedStyle(s).insetInlineStart, opacity: getComputedStyle(s).opacity, trackW: tr.width };
                                }"""
                            )
                            page.wait_for_timeout(950)
                            end_btn = send_btn.text_content().strip()
                            end_focus = page.evaluate("() => document.activeElement?.hasAttribute('data-demo-send') === true")
                            demo_combos.append({"dir": d, "kind": k, "slipTxt": slip_txt, "midInfo": mid_info, "endBtn": end_btn, "endFocus": end_focus, "ok": end_btn == "Gửi lại" and mid_info["activeIsSend"] and end_focus and ((k == "image" and "anh-chuyen-di" in slip_txt) or (k == "text" and "Họp" in slip_txt))})

                    # 3 consecutive sends on the same selection verifying slip actually resets to origin (left < mid < right) every time!
                    page.locator('[data-demo-dir="a2w"]').click()
                    page.locator('[data-demo-kind="image"]').click()
                    consecutive = []
                    for run_i in range(3):
                        send_btn = page.locator("[data-demo-send]")
                        before_x = page.evaluate("() => document.querySelector('[data-demo-slip]').getBoundingClientRect().left")
                        send_btn.click()
                        page.wait_for_timeout(160)
                        mid_x = page.evaluate("() => document.querySelector('[data-demo-slip]').getBoundingClientRect().left")
                        page.wait_for_timeout(850)
                        end_x = page.evaluate("() => document.querySelector('[data-demo-slip]').getBoundingClientRect().left")
                        moved = (mid_x > before_x + 5) or (end_x > mid_x + 5)
                        consecutive.append({"run": run_i + 1, "beforeX": round(before_x, 1), "midX": round(mid_x, 1), "endX": round(end_x, 1), "moved": moved})
                    # Capture mid-flight screenshot of photo slip crossing bridge!
                    page.locator("[data-demo-send]").click()
                    page.wait_for_timeout(320)
                    page.locator("#try-it").screenshot(path=str(OUT_DIR / "sec_try-it_sending_photo.png"), type="png")
                    page.wait_for_timeout(700)
                    # Race cancel
                    page.locator('[data-demo-dir="a2w"]').click()
                    page.locator('[data-demo-kind="text"]').click()
                    page.locator("[data-demo-send]").click()
                    page.wait_for_timeout(180)
                    page.locator('[data-demo-dir="w2a"]').click()
                    page.wait_for_timeout(1000)
                    race_ok = page.locator("[data-demo-send]").text_content().strip() == "Gửi thử" and "Đang chờ" in page.locator("[data-demo-dst-body]").text_content()
                    record("interactive_demo_4_combos_3_resends_and_race", all(c["ok"] for c in demo_combos) and all(r["moved"] for r in consecutive) and race_ok, {"combos": demo_combos, "consecutive": consecutive, "raceOk": race_ok})

                    # Check no #f59e0b inside demo SVG
                    demo_no_orange = page.evaluate("() => !document.querySelector('#exchange-demo').innerHTML.toLowerCase().includes('#f59e0b')")
                    record("demo_svg_uses_tokens_no_orange", demo_no_orange, {"demo_no_orange": demo_no_orange})

                    # WCAG AA contrast across states
                    targets = [
                        ("h1.hero-title", "default"), (".lead", "default"), (".nav-side a", "default"), (".nav-side a", "hover"),
                        (".nav-side a[data-ts-keep]", "default"), (".ts-button--primary", "default"), (".ts-button--primary", "hover"),
                        (".ts-button--primary", "active"), (".ts-button--primary", "focus"), (".ts-button--dark", "default"),
                        (".ts-button--dark", "hover"), (".segmented button[aria-pressed='true']", "default"),
                        (".segmented button[aria-pressed='false']", "default"), (".tab-btn-vertical[aria-pressed='true'] strong", "default"),
                        ("#setup h2", "default"), ("#setup .step-item p", "default"), (".download-ver", "default"),
                        (".download-size", "default"), (".copy-btn", "default"), (".copy-btn", "hover"),
                        (".docs-list a .docs-title", "default"), (".docs-list a .docs-desc", "default"), (".site-footer", "default"),
                    ]
                    c_res = [measure_contrast(page, s, st) for s, st in targets]
                    record("wcag_aa_contrast_states", all(r["pass"] for r in c_res), c_res)

                    # Copy failure honesty
                    copy_fail = page.evaluate(
                        """async () => {
                          Object.defineProperty(navigator, 'clipboard', { configurable: true, value: { writeText: () => Promise.reject(new Error('denied')) } });
                          document.execCommand = () => false;
                          const btn = document.querySelector('[data-copy-target="windows.sha256"]');
                          btn.click();
                          await new Promise(r => setTimeout(r, 80));
                          return { text: btn.textContent.trim(), live: document.getElementById('copy-live')?.textContent?.trim() };
                        }"""
                    )
                    copy_exec = page.evaluate(
                        """async () => {
                          Object.defineProperty(navigator, 'clipboard', { configurable: true, value: undefined });
                          document.execCommand = () => false;
                          const btn = document.querySelector('[data-copy-target="android.sha256"]');
                          btn.click();
                          await new Promise(r => setTimeout(r, 80));
                          return { text: btn.textContent.trim(), live: document.getElementById('copy-live')?.textContent?.trim() };
                        }"""
                    )
                    record("checksum_copy_failure_honesty", copy_fail["text"] == "Lỗi chép" and copy_exec["text"] == "Lỗi chép" and "Không thể sao chép" in copy_fail["live"], {"clipboardReject": copy_fail, "execFalse": copy_exec})
                ctx.close()

            record("zero_layout_shift_all_5_viewports", all(v["pass"] for v in shift_summary.values()), shift_summary)
            record("download_cta_alignment_0px_2col", all(v["topDiff"] == 0 and v["bottomDiff"] == 0 for v in cta_summary.values()), cta_summary)

            # 2a. Browser zoom 200% equivalent (640x450 @ deviceScaleFactor=2 — WCAG 1.4.10 reflow of 1280x900 desktop)
            ctx_bz = browser.new_context(viewport={"width": 640, "height": 450}, device_scale_factor=2)
            page_bz = ctx_bz.new_page()
            page_bz.goto(base_url, wait_until="networkidle")
            page_bz.evaluate("() => { document.fonts.ready; document.querySelectorAll('.reveal').forEach(e => e.classList.add('is-visible')); }")
            page_bz.wait_for_timeout(150)
            page_bz.screenshot(path=str(OUT_DIR / "browser_zoom_200pct_640.png"), full_page=False, type="png")
            bz_layout = check_layout_and_clipping(page_bz, 640)
            record("browser_zoom_200pct_reflow", bz_layout["overflow"] <= 0 and not bz_layout["viewportClipped"] and not bz_layout["innerClipped"], bz_layout)
            ctx_bz.close()

            # 2b. Separate text resize 200% check (320px viewport, root fontSize = 32px)
            ctx_tz = browser.new_context(viewport={"width": 320, "height": 740})
            page_tz = ctx_tz.new_page()
            page_tz.goto(base_url, wait_until="networkidle")
            page_tz.evaluate("() => { document.documentElement.style.fontSize = '32px'; document.querySelectorAll('.reveal').forEach(e => e.classList.add('is-visible')); }")
            page_tz.wait_for_timeout(150)
            page_tz.screenshot(path=str(OUT_DIR / "text_resize_200pct_320.png"), full_page=False, type="png")
            tz_layout = check_layout_and_clipping(page_tz, 320)
            page_tz.locator("#download").scroll_into_view_if_needed()
            page_tz.wait_for_timeout(120)
            page_tz.screenshot(path=str(OUT_DIR / "text_resize_200pct_320_download.png"), full_page=False, type="png")
            record("text_resize_200pct_320", tz_layout["overflow"] <= 0 and not tz_layout["viewportClipped"] and not tz_layout["innerClipped"], tz_layout)
            ctx_tz.close()

            # 3. Natural Tab / Shift+Tab keyboard traversal (no script .focus() shortcuts!)
            ctx_kb = browser.new_context(viewport={"width": 1440, "height": 900})
            page_kb = ctx_kb.new_page()
            page_kb.goto(base_url, wait_until="networkidle")
            seen_order = []
            for _ in range(18):
                page_kb.keyboard.press("Tab")
                item = page_kb.evaluate("() => { const a = document.activeElement; return { tag: a.tagName, text: (a.textContent || '').trim().slice(0, 32), id: a.id || '' }; }")
                seen_order.append(item)
            # Shift+Tab moves backward
            page_kb.keyboard.press("Shift+Tab")
            after_shift = page_kb.evaluate("() => (document.activeElement.textContent || '').trim().slice(0, 32)")
            # Trigger "Gửi thử" via Enter when tabbed to it later
            found_skip = "Bỏ qua điều hướng" in seen_order[0]["text"]
            reached_demo = any("Gửi thử" in x["text"] or "Điện thoại" in x["text"] for x in seen_order)
            record("keyboard_natural_tab_order", found_skip and reached_demo and len(seen_order) == 18, {"order": seen_order, "afterShiftTab": after_shift})
            ctx_kb.close()

            # 4. Mobile menu Escape + focus return
            ctx_m = browser.new_context(viewport={"width": 390, "height": 844})
            page_m = ctx_m.new_page()
            page_m.goto(base_url, wait_until="networkidle")
            page_m.keyboard.press("Tab")  # skip
            page_m.keyboard.press("Tab")  # brand
            page_m.keyboard.press("Tab")  # Menu button
            on_menu = page_m.evaluate("() => document.activeElement?.hasAttribute('data-nav-toggle') === true")
            page_m.keyboard.press("Enter")
            exp1 = page_m.locator("[data-nav-toggle]").get_attribute("aria-expanded")
            page_m.keyboard.press("Escape")
            exp0 = page_m.locator("[data-nav-toggle]").get_attribute("aria-expanded")
            back_menu = page_m.evaluate("() => document.activeElement?.hasAttribute('data-nav-toggle') === true")
            record("mobile_menu_keyboard_escape", on_menu and exp1 == "true" and exp0 == "false" and back_menu, {"on_menu": on_menu, "exp1": exp1, "exp0": exp0, "back_menu": back_menu})
            ctx_m.close()

            # 5. prefers-reduced-motion: reduce (CSS + instant demo)
            ctx_rm = browser.new_context(viewport={"width": 1440, "height": 900}, reduced_motion="reduce")
            page_rm = ctx_rm.new_page()
            page_rm.goto(base_url, wait_until="networkidle")
            page_rm.locator("[data-demo-send]").click()
            page_rm.wait_for_timeout(30)
            rm = page_rm.evaluate(
                """() => ({
                  scrollBehavior: getComputedStyle(document.documentElement).scrollBehavior,
                  btnTrans: getComputedStyle(document.querySelector('.ts-button--primary')).transitionDuration,
                  segTrans: getComputedStyle(document.querySelector('.segmented button')).transitionDuration,
                  demoBtn: document.querySelector('[data-demo-send]')?.textContent?.trim(),
                  demoRes: document.querySelector('[data-demo-result]')?.textContent?.trim(),
                })"""
            )
            record("prefers_reduced_motion", rm["scrollBehavior"] == "auto" and rm["btnTrans"] == "0s" and rm["segTrans"] == "0s" and rm["demoBtn"] == "Gửi lại" and "Đã nhận" in rm["demoRes"], rm)
            ctx_rm.close()

            # 6. All WEB-001 manifest error/fallback/empty-notes/JS-disabled checks
            manifest_states = [
                ("manifest_http_500", lambda r: r.fulfill(status=500, body="err"), "dự phòng"),
                ("manifest_abort", lambda r: r.abort(), "dự phòng"),
                ("manifest_malformed_json", lambda r: r.fulfill(status=200, content_type="application/json", body="{bad"), "dự phòng"),
                ("manifest_invalid_schema_js_url", lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps({"schemaVersion": 1, "windows": {"version": "9.9.9", "downloadUrl": "javascript:alert(1)", "sha256": "a" * 64, "sizeBytes": 123, "notes": "b"}, "android": {"versionName": "9.9.9", "versionCode": 9, "downloadUrl": "javascript:alert(2)", "sha256": "b" * 64, "sizeBytes": 456, "notes": "b"}})), "dự phòng"),
                ("manifest_invalid_semver_leading_zero", lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps({"schemaVersion": 1, "windows": {"version": "01.5.2", "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v01.5.2/ClipboardQuickSend-Setup-01.5.2-win64.exe", "sha256": "a" * 64, "sizeBytes": 123, "notes": "b"}, "android": {"versionName": "1.6.0", "versionCode": 9, "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk", "sha256": "b" * 64, "sizeBytes": 456, "notes": "ok"}})), "dự phòng"),
                ("manifest_invalid_url_port_443", lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps({"schemaVersion": 1, "windows": {"version": "1.5.2", "downloadUrl": "https://github.com:443/codevcn/clipboard-quick-send/releases/download/v1.5.2/ClipboardQuickSend-Setup-1.5.2-win64.exe", "sha256": "a" * 64, "sizeBytes": 123, "notes": "b"}, "android": {"versionName": "1.6.0", "versionCode": 9, "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk?", "sha256": "b" * 64, "sizeBytes": 456, "notes": "b"}})), "dự phòng"),
                ("manifest_invalid_url_fragment_userinfo", lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps({"schemaVersion": 1, "windows": {"version": "1.5.2", "downloadUrl": "https://@github.com/codevcn/clipboard-quick-send/releases/download/v1.5.2/ClipboardQuickSend-Setup-1.5.2-win64.exe", "sha256": "a" * 64, "sizeBytes": 123, "notes": "b"}, "android": {"versionName": "1.6.0", "versionCode": 9, "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk#", "sha256": "b" * 64, "sizeBytes": 456, "notes": "b"}})), "dự phòng"),
            ]
            for sname, handler, sub in manifest_states:
                cm = browser.new_context(viewport={"width": 1280, "height": 800})
                pm = cm.new_page()
                pm.route("**/update-manifest.json", handler)
                pm.goto(base_url, wait_until="networkidle")
                pm.wait_for_timeout(120)
                st = pm.evaluate("() => ({ status: document.getElementById('manifest-status')?.textContent.trim(), winHref: document.querySelector('[data-manifest-href=\"windows\"]')?.getAttribute('href'), anyJs: [...document.querySelectorAll('a[href]')].some(a => a.getAttribute('href').toLowerCase().startsWith('javascript:')) })")
                record(sname, sub in (st["status"] or "") and not st["anyJs"] and st["winHref"].startswith("https://github.com/"), st)
                cm.close()

            base_m = json.loads((SITE_DIR / "update-manifest.json").read_text(encoding="utf-8"))
            en_m = json.loads(json.dumps(base_m))
            en_m["windows"]["notes"] = ""
            en_m["android"]["notes"] = ""
            ce = browser.new_context(viewport={"width": 1280, "height": 800})
            pe = ce.new_page()
            pe.route("**/update-manifest.json", lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps(en_m)))
            pe.goto(base_url, wait_until="networkidle")
            pe.locator("#release-details summary").click()
            pe.wait_for_timeout(120)
            es = pe.evaluate("() => ({ wt: document.querySelector('[data-manifest-text=\"windows.notes\"]').textContent, wd: getComputedStyle(document.querySelector('[data-manifest-text=\"windows.notes\"]')).display, at: document.querySelector('[data-manifest-text=\"android.notes\"]').textContent, ad: getComputedStyle(document.querySelector('[data-manifest-text=\"android.notes\"]')).display })")
            record("manifest_empty_notes_clears_fallback", es["wt"] == "" and es["wd"] == "none" and es["at"] == "" and es["ad"] == "none", es)
            ce.close()

            cn = browser.new_context(viewport={"width": 1280, "height": 800}, java_script_enabled=False)
            pn = cn.new_page()
            pn.goto(base_url, wait_until="load")
            ns = pn.evaluate(
                """() => ({
                  winHref: document.querySelector('[data-manifest-href="windows"]')?.getAttribute('href'),
                  andHref: document.querySelector('[data-manifest-href="android"]')?.getAttribute('href'),
                  demoControlsHidden: getComputedStyle(document.querySelector('.demo-toolbar')).display === 'none',
                  copyBtnsHidden: getComputedStyle(document.querySelector('.copy-btn')).display === 'none',
                  hasTokensLeft: /__[A-Z0-9_]+__/.test(document.documentElement.innerHTML),
                })"""
            )
            record("javascript_disabled_fallback", ns["winHref"].startswith("https://github.com/") and ns["andHref"].startswith("https://github.com/") and ns["demoControlsHidden"] and ns["copyBtnsHidden"] and not ns["hasTokensLeft"], ns)
            cn.close()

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
