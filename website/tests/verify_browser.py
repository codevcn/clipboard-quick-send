"""
End-to-end browser verification harness for Clipboard Quick Send website (_site/).
Covers WEB-001 technical regressions (C6) + all WEB-002 Taste Skill & UX criteria (C1-C7):
- Plain language main surface (jargon & yellow manifest pill absent outside <details>)
- Responsive PNGs & clipping checks at 320, 390, 768, 1024, 1440px + per-section 1440px shots
- 200% text zoom at 320px (top + Download section)
- Exact 0px layout shift on Windows (3 tabs) and Android (2 tabs) showcase switchers
- Exact 0px desktop vertical alignment of Windows & Android Download CTAs
- Wrapped SHA-256 checksums (zero horizontal scrollbar) + distinct aria-labels + REAL clipboard readText check
- All 4 interactive demo combinations (idle -> sending -> received -> "Gửi lại") + rapid race-cancellation safety + reduced motion instant result
- WCAG AA contrast across default/hover/active/selected/focus-visible states
- Keyboard navigation (Tab, Shift+Tab, Enter, Space, Escape) across menu, demo, tabs, disclosures
- Manifest states: live 200, HTTP 500, abort, malformed JSON, javascript:, 01.5.2, :443, ?, #, @, empty notes, JS disabled, copy failure honesty
Uses Python stdlib + Playwright only (zero website runtime dependencies).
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
    os.environ.get("CQS_WEB_VERIFY_OUT", str(ROOT / ".taste-skill" / "web002-verify"))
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
            '.hero-stage',
            '.hero-title',
            '.cta-group',
            '.demo-shell',
            '.windows-gallery',
            '.android-editorial',
            '.download-ledger',
            '.download-col',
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
          const brandSpan = document.querySelector('.brand span');
          let brandOverflow = false;
          if (brandSpan) {
            const range = document.createRange();
            range.selectNodeContents(brandSpan);
            brandOverflow = [...range.getClientRects()].some((rc) => rc.right > vw + 1.5 || rc.left < -1.5);
          }
          return { viewportWidth: vw, scrollWidth: de.scrollWidth, clientWidth: de.clientWidth, overflow, clipped, brandOverflow };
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

            # 1. Responsive full-page screenshots across ALL 5 requested viewports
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
                ok_layout = layout["overflow"] <= 0 and not layout["clipped"] and not layout["brandOverflow"]
                record(
                    f"responsive_{name}",
                    ok_layout and not console_errs and not page_errs,
                    {**layout, "screenshot": str(shot_path), "bytes": shot_path.stat().st_size, "consoleErrors": console_errs, "pageErrors": page_errs},
                )

                if name == "desktop_1440":
                    # Capture individual section screenshots for thorough visual review
                    for sid in ["opening", "try-it", "setup", "windows", "android", "privacy", "download", "docs"]:
                        loc = page.locator(f"#{sid}")
                        loc.scroll_into_view_if_needed()
                        page.wait_for_timeout(120)
                        loc.screenshot(path=str(OUT_DIR / f"sec_{sid}.png"), type="png")

                    # Plain-language main surface check (when all <details> are closed)
                    plain_info = page.evaluate(
                        """() => {
                          const clone = document.body.cloneNode(true);
                          clone.querySelectorAll('details, script, style').forEach(el => el.remove());
                          const text = clone.innerText || '';
                          const banned = ['update-manifest.json', 'SHA-256', 'std::filesystem', 'Win32 API', 'Inno Setup', 'WSS /v1/ws', 'certSha256', 'DPAPI', 'AES-256-GCM', 'VISIBILITY_PRIVATE', 'REQUEST_INSTALL_PACKAGES', 'Electron', 'WebView2'];
                          const found = banned.filter(b => text.includes(b));
                          return {
                            bannedFound: found,
                            hasYellowNotice: !!document.querySelector('.download-notice'),
                            winSizePlain: document.querySelector('[data-manifest-text="windows.sizePlain"]')?.textContent?.trim(),
                            andSizePlain: document.querySelector('[data-manifest-text="android.sizePlain"]')?.textContent?.trim(),
                          };
                        }"""
                    )
                    record(
                        "plain_language_main_surface",
                        len(plain_info["bannedFound"]) == 0
                        and not plain_info["hasYellowNotice"]
                        and plain_info["winSizePlain"] == "Khoảng 6,6 MB"
                        and plain_info["andSizePlain"] == "Khoảng 2,4 MB",
                        plain_info,
                    )

                    # Vietnamese font check
                    font_info = page.evaluate(
                        """() => {
                          const loaded = [...document.fonts].filter(f => f.status === 'loaded');
                          const sample = 'Gửi chữ và ảnh giữa điện thoại và máy tính — ăâđêôơư ệồử';
                          return {
                            loadedCount: loaded.length,
                            check400: document.fonts.check('400 16px "Be Vietnam Pro"', sample),
                            check700: document.fonts.check('700 32px "Be Vietnam Pro"', sample),
                          };
                        }"""
                    )
                    record("vietnamese_fonts_loaded", font_info["loadedCount"] >= 8 and font_info["check400"] and font_info["check700"], font_info)

                    # Download CTA vertical alignment = 0px on desktop
                    page.locator("#download").scroll_into_view_if_needed()
                    page.wait_for_timeout(120)
                    cta_align = page.evaluate(
                        """() => {
                          const btns = [...document.querySelectorAll('#download .download-cta')];
                          const tops = btns.map(b => Math.round(b.getBoundingClientRect().top * 10) / 10);
                          const bottoms = btns.map(b => Math.round(b.getBoundingClientRect().bottom * 10) / 10);
                          return { count: btns.length, tops, bottoms, topDiffPx: Math.abs(tops[0] - tops[1]), bottomDiffPx: Math.abs(bottoms[0] - bottoms[1]) };
                        }"""
                    )
                    record("download_cta_alignment_0px", cta_align["count"] == 2 and cta_align["topDiffPx"] == 0 and cta_align["bottomDiffPx"] == 0, cta_align)

                    # Zero layout shift across Windows (3 tabs) and Android (2 tabs)
                    def measure_shift(sec_sel: str, next_sel: str, switcher_sel: str) -> dict[str, Any]:
                        page.locator(sec_sel).scroll_into_view_if_needed()
                        page.wait_for_timeout(150)
                        btns = page.locator(f"{switcher_sel} button")
                        n = btns.count()
                        rows = []
                        for i in range(n):
                            btns.nth(i).click()
                            page.wait_for_timeout(200)
                            # Wait for image decode
                            page.evaluate("""() => Promise.all([...document.querySelectorAll('img')].map(img => img.decode ? img.decode().catch(()=>{}) : Promise.resolve()))""")
                            m = page.evaluate(
                                """([s, nx]) => {
                                  const se = document.querySelector(s).getBoundingClientRect();
                                  const ne = document.querySelector(nx).getBoundingClientRect();
                                  return { secH: Math.round(se.height * 10) / 10, nextTop: Math.round(ne.top * 10) / 10 };
                                }""",
                                [sec_sel, next_sel],
                            )
                            rows.append(m)
                        h_diff = max(r["secH"] for r in rows) - min(r["secH"] for r in rows)
                        t_diff = max(r["nextTop"] for r in rows) - min(r["nextTop"] for r in rows)
                        btns.nth(0).click()
                        return {"rows": rows, "heightDeltaPx": round(h_diff, 1), "nextTopDeltaPx": round(t_diff, 1)}

                    win_shift = measure_shift("#windows", "#android", '[data-shot-switcher="win-preview"]')
                    and_shift = measure_shift("#android", "#privacy", '[data-shot-switcher="and-preview"]')
                    record("zero_layout_shift_showcases", win_shift["heightDeltaPx"] == 0 and and_shift["heightDeltaPx"] == 0, {"windows": win_shift, "android": and_shift})

                    # Open <details id="release-details"> to check manifest consistency, wrapped SHA-256, aria-labels & REAL clipboard write!
                    page.locator("#release-details summary").click()
                    page.wait_for_timeout(150)
                    manifest_disk = json.loads((SITE_DIR / "update-manifest.json").read_text(encoding="utf-8"))
                    w, a = manifest_disk["windows"], manifest_disk["android"]
                    page.locator("#release-details").screenshot(path=str(OUT_DIR / "after_download_details_1440.png"), type="png")
                    dl_check = page.evaluate(
                        """() => {
                          const winShaEl = document.querySelector('[data-manifest-text="windows.sha256"]');
                          const andShaEl = document.querySelector('[data-manifest-text="android.sha256"]');
                          const winCopy = document.querySelector('[data-copy-target="windows.sha256"]');
                          const andCopy = document.querySelector('[data-copy-target="android.sha256"]');
                          return {
                            winHrefs: [...document.querySelectorAll('[data-manifest-href="windows"]')].map(e => e.getAttribute('href')),
                            andHrefs: [...document.querySelectorAll('[data-manifest-href="android"]')].map(e => e.getAttribute('href')),
                            winSha: winShaEl?.textContent?.trim(),
                            andSha: andShaEl?.textContent?.trim(),
                            winShaNoScroll: winShaEl ? winShaEl.scrollWidth <= winShaEl.clientWidth + 1 : false,
                            andShaNoScroll: andShaEl ? andShaEl.scrollWidth <= andShaEl.clientWidth + 1 : false,
                            winAria: winCopy?.getAttribute('aria-label'),
                            andAria: andCopy?.getAttribute('aria-label'),
                            verify: document.querySelector('[data-manifest-text="verify.commands"]')?.textContent?.trim(),
                            status: document.getElementById('manifest-status')?.textContent?.trim(),
                          };
                        }"""
                    )
                    # Click Windows copy button and READ REAL clipboard text!
                    page.locator('[data-copy-target="windows.sha256"]').click()
                    page.wait_for_timeout(200)
                    clip_win = page.evaluate("() => navigator.clipboard.readText()")
                    page.locator('[data-copy-target="android.sha256"]').click()
                    page.wait_for_timeout(200)
                    clip_and = page.evaluate("() => navigator.clipboard.readText()")
                    ok_dl = (
                        all(h == w["downloadUrl"] for h in dl_check["winHrefs"])
                        and all(h == a["downloadUrl"] for h in dl_check["andHrefs"])
                        and dl_check["winSha"] == w["sha256"]
                        and dl_check["andSha"] == a["sha256"]
                        and dl_check["winShaNoScroll"]
                        and dl_check["andShaNoScroll"]
                        and dl_check["winAria"] != dl_check["andAria"]
                        and bool(dl_check["winAria"]) and bool(dl_check["andAria"])
                        and clip_win == w["sha256"]
                        and clip_and == a["sha256"]
                        and "Get-FileHash" in dl_check["verify"]
                        and "sha256sum" in dl_check["verify"]
                        and "shasum -a 256" in dl_check["verify"]
                        and "Đã cập nhật thông tin mới nhất" in dl_check["status"]
                    )
                    record("manifest_details_wrap_and_real_clipboard", ok_dl, {**dl_check, "clipWinMatch": clip_win == w["sha256"], "clipAndMatch": clip_and == a["sha256"]})

                    # Interactive demo: ALL 4 combinations + real "Gửi thử" -> "Đang gửi…" -> "Gửi lại" + race safety
                    page.locator("#try-it").scroll_into_view_if_needed()
                    demo_combos = []
                    for d in ["a2w", "w2a"]:
                        for k in ["text", "image"]:
                            page.locator(f'[data-demo-dir="{d}"]').click()
                            page.locator(f'[data-demo-kind="{k}"]').click()
                            init_btn = page.locator("[data-demo-send]").text_content().strip()
                            page.locator("[data-demo-send]").click()
                            mid_btn = page.locator("[data-demo-send]").text_content().strip()
                            page.wait_for_timeout(950)
                            end_btn = page.locator("[data-demo-send]").text_content().strip()
                            end_res = page.locator("[data-demo-result]").text_content().strip()
                            dst_has_svg = page.locator("[data-demo-dst-body] svg").count() > 0
                            demo_combos.append({
                                "dir": d, "kind": k, "initBtn": init_btn, "midBtn": mid_btn,
                                "endBtn": end_btn, "endRes": end_res, "dstHasSvg": dst_has_svg,
                                "ok": init_btn == "Gửi thử" and "Đang gửi" in mid_btn and end_btn == "Gửi lại" and "Đã nhận" in end_res and (k == "text" or dst_has_svg),
                            })
                    # Race cancellation test: start sending, immediately switch dir while in-flight, verify it stays idle after 1000ms
                    page.locator('[data-demo-dir="a2w"]').click()
                    page.locator('[data-demo-kind="text"]').click()
                    page.locator("[data-demo-send]").click()
                    page.wait_for_timeout(180)
                    page.locator('[data-demo-dir="w2a"]').click()
                    page.wait_for_timeout(1000)
                    race_btn = page.locator("[data-demo-send]").text_content().strip()
                    race_dst = page.locator("[data-demo-dst-body]").text_content().strip()
                    race_ok = race_btn == "Gửi thử" and "Đang chờ" in race_dst
                    # Screenshot demo received state (photo)
                    page.locator('[data-demo-dir="w2a"]').click()
                    page.locator('[data-demo-kind="image"]').click()
                    page.locator("[data-demo-send]").click()
                    page.wait_for_timeout(950)
                    page.locator("#try-it").screenshot(path=str(OUT_DIR / "sec_try-it_received_photo.png"), type="png")
                    record("interactive_demo_4_combos_and_race", all(c["ok"] for c in demo_combos) and race_ok, {"combos": demo_combos, "raceOk": race_ok, "raceBtn": race_btn, "raceDst": race_dst})

                    # WCAG AA contrast across states (default, hover, active, selected, focus-visible)
                    contrast_targets = [
                        ("h1.hero-title", "default"),
                        (".lead", "default"),
                        (".nav-side a", "default"),
                        (".nav-side a", "hover"),
                        (".nav-side a[data-ts-keep]", "default"),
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
                        (".tab-btn-vertical[aria-pressed='true'] strong", "default"),
                        (".tab-btn-vertical[aria-pressed='false'] span", "default"),
                        ("#setup h2", "default"),
                        ("#setup .step-item p", "default"),
                        (".download-ver", "default"),
                        (".download-size", "default"),
                        (".copy-btn", "default"),
                        (".copy-btn", "hover"),
                        (".docs-list a .docs-title", "default"),
                        (".docs-list a .docs-desc", "default"),
                        (".site-footer", "default"),
                    ]
                    c_results = [measure_contrast(page, sel, st) for sel, st in contrast_targets]
                    record("wcag_aa_contrast_states", all(r["pass"] for r in c_results), c_results)

                    # Copy failure honesty (clipboard reject & execCommand=false -> "Lỗi chép")
                    copy_fail_res = page.evaluate(
                        """async () => {
                          Object.defineProperty(navigator, 'clipboard', { configurable: true, value: { writeText: () => Promise.reject(new Error('denied')) } });
                          document.execCommand = () => false;
                          const btn = document.querySelector('[data-copy-target="windows.sha256"]');
                          btn.click();
                          await new Promise(r => setTimeout(r, 80));
                          return { text: btn.textContent.trim(), hasCopiedClass: btn.classList.contains('is-copied') };
                        }"""
                    )
                    copy_exec_false_res = page.evaluate(
                        """async () => {
                          Object.defineProperty(navigator, 'clipboard', { configurable: true, value: undefined });
                          document.execCommand = () => false;
                          const btn = document.querySelector('[data-copy-target="android.sha256"]');
                          btn.click();
                          await new Promise(r => setTimeout(r, 80));
                          return { text: btn.textContent.trim(), hasCopiedClass: btn.classList.contains('is-copied') };
                        }"""
                    )
                    record(
                        "checksum_copy_failure_honesty",
                        copy_fail_res["text"] == "Lỗi chép" and not copy_fail_res["hasCopiedClass"]
                        and copy_exec_false_res["text"] == "Lỗi chép" and not copy_exec_false_res["hasCopiedClass"],
                        {"clipboardReject": copy_fail_res, "execCommandFalse": copy_exec_false_res},
                    )
                ctx.close()

            # 2. 200% text zoom reflow at 320px (top + Download section)
            ctx_z = browser.new_context(viewport={"width": 320, "height": 740})
            page_z = ctx_z.new_page()
            page_z.goto(base_url, wait_until="networkidle")
            page_z.evaluate("() => { document.documentElement.style.fontSize = '32px'; document.querySelectorAll('.reveal').forEach(el => el.classList.add('is-visible')); }")
            page_z.wait_for_timeout(150)
            page_z.screenshot(path=str(OUT_DIR / "reflow_320_200pct.png"), full_page=False, type="png")
            zoom_layout = check_layout_and_clipping(page_z, 320)
            page_z.locator("#download").scroll_into_view_if_needed()
            page_z.wait_for_timeout(120)
            page_z.screenshot(path=str(OUT_DIR / "reflow_320_200pct_download.png"), full_page=False, type="png")
            record("reflow_320_text_zoom_200pct", zoom_layout["overflow"] <= 0 and not zoom_layout["brandOverflow"] and not zoom_layout["clipped"], zoom_layout)
            ctx_z.close()

            # 3. prefers-reduced-motion: reduce (CSS transitions disabled + demo skips straight to received!)
            ctx_rm = browser.new_context(viewport={"width": 1440, "height": 900}, reduced_motion="reduce")
            page_rm = ctx_rm.new_page()
            page_rm.goto(base_url, wait_until="networkidle")
            page_rm.locator("[data-demo-send]").click()
            page_rm.wait_for_timeout(30)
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
                    demoInstantBtn: document.querySelector('[data-demo-send]')?.textContent?.trim(),
                    demoInstantResult: document.querySelector('[data-demo-result]')?.textContent?.trim(),
                  };
                }"""
            )
            record(
                "prefers_reduced_motion",
                rm_info["scrollBehavior"] == "auto"
                and rm_info["btnTransitionDuration"] == "0s"
                and rm_info["segTransitionDuration"] == "0s"
                and rm_info["revealTransform"] == "none"
                and rm_info["demoInstantBtn"] == "Gửi lại"
                and "Đã nhận" in (rm_info["demoInstantResult"] or ""),
                rm_info,
            )
            ctx_rm.close()

            # 4. Keyboard navigation (Tab, Shift+Tab, Enter, Space, Escape)
            ctx_kb = browser.new_context(viewport={"width": 390, "height": 844})
            page_kb = ctx_kb.new_page()
            page_kb.goto(base_url, wait_until="networkidle")
            page_kb.keyboard.press("Tab")
            skip_cls = page_kb.evaluate("() => document.activeElement?.className || ''")
            toggle = page_kb.locator("[data-nav-toggle]")
            toggle.focus()
            page_kb.keyboard.press("Enter")
            exp_open = toggle.get_attribute("aria-expanded")
            page_kb.keyboard.press("Escape")
            exp_closed = toggle.get_attribute("aria-expanded")
            focus_back = page_kb.evaluate("() => document.activeElement?.hasAttribute('data-nav-toggle') === true")
            page_kb.keyboard.press("Shift+Tab")
            shift_cls = page_kb.evaluate("() => document.activeElement?.className || ''")
            page_kb.locator('[data-demo-dir="w2a"]').focus()
            page_kb.keyboard.press("Space")
            dir_pressed = page_kb.locator('[data-demo-dir="w2a"]').get_attribute("aria-pressed")
            page_kb.locator('[data-shot-switcher="win-preview"] button').nth(2).focus()
            page_kb.keyboard.press("Enter")
            win_src = page_kb.locator("#win-preview").get_attribute("src")
            page_kb.locator("#release-details summary").focus()
            page_kb.keyboard.press("Enter")
            dl_open = page_kb.locator("#release-details").evaluate("el => el.open")
            record(
                "keyboard_navigation",
                "skip-link" in skip_cls and exp_open == "true" and exp_closed == "false" and focus_back
                and "brand" in shift_cls and dir_pressed == "true" and "windows_settings.png" in (win_src or "") and dl_open is True,
                {"skip_cls": skip_cls, "exp_open": exp_open, "exp_closed": exp_closed, "focus_back": focus_back, "shift_cls": shift_cls, "dir_pressed": dir_pressed, "win_src": win_src, "dl_open": dl_open},
            )
            ctx_kb.close()

            # 5. Manifest error & fallback states (preserving ALL WEB-001 checks)
            manifest_states = [
                ("manifest_http_500", lambda r: r.fulfill(status=500, body="Internal Error"), "dự phòng"),
                ("manifest_abort", lambda r: r.abort(), "dự phòng"),
                ("manifest_malformed_json", lambda r: r.fulfill(status=200, content_type="application/json", body="{bad"), "dự phòng"),
                (
                    "manifest_invalid_schema_js_url",
                    lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps({
                        "schemaVersion": 1,
                        "windows": {"version": "9.9.9", "downloadUrl": "javascript:alert(1)", "sha256": "a" * 64, "sizeBytes": 123, "notes": "bad"},
                        "android": {"versionName": "9.9.9", "versionCode": 99, "downloadUrl": "javascript:alert(2)", "sha256": "b" * 64, "sizeBytes": 456, "notes": "bad"},
                    })),
                    "dự phòng",
                ),
                (
                    "manifest_invalid_semver_leading_zero",
                    lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps({
                        "schemaVersion": 1,
                        "windows": {"version": "01.5.2", "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v01.5.2/ClipboardQuickSend-Setup-01.5.2-win64.exe", "sha256": "a" * 64, "sizeBytes": 123, "notes": "bad"},
                        "android": {"versionName": "1.6.0", "versionCode": 9, "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk", "sha256": "b" * 64, "sizeBytes": 456, "notes": "ok"},
                    })),
                    "dự phòng",
                ),
                (
                    "manifest_invalid_url_port_443",
                    lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps({
                        "schemaVersion": 1,
                        "windows": {"version": "1.5.2", "downloadUrl": "https://github.com:443/codevcn/clipboard-quick-send/releases/download/v1.5.2/ClipboardQuickSend-Setup-1.5.2-win64.exe", "sha256": "a" * 64, "sizeBytes": 123, "notes": "bad"},
                        "android": {"versionName": "1.6.0", "versionCode": 9, "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk?", "sha256": "b" * 64, "sizeBytes": 456, "notes": "bad"},
                    })),
                    "dự phòng",
                ),
                (
                    "manifest_invalid_url_fragment_userinfo",
                    lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps({
                        "schemaVersion": 1,
                        "windows": {"version": "1.5.2", "downloadUrl": "https://@github.com/codevcn/clipboard-quick-send/releases/download/v1.5.2/ClipboardQuickSend-Setup-1.5.2-win64.exe", "sha256": "a" * 64, "sizeBytes": 123, "notes": "bad"},
                        "android": {"versionName": "1.6.0", "versionCode": 9, "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk#", "sha256": "b" * 64, "sizeBytes": 456, "notes": "bad"},
                    })),
                    "dự phòng",
                ),
            ]
            for sname, handler, expected_sub in manifest_states:
                ctx_m = browser.new_context(viewport={"width": 1280, "height": 800})
                page_m = ctx_m.new_page()
                page_m.route("**/update-manifest.json", handler)
                page_m.goto(base_url, wait_until="networkidle")
                page_m.wait_for_timeout(150)
                st = page_m.evaluate(
                    """() => ({
                      status: document.getElementById('manifest-status')?.textContent.trim(),
                      winHref: document.querySelector('[data-manifest-href="windows"]')?.getAttribute('href'),
                      anyJsHref: [...document.querySelectorAll('a[href]')].some(a => a.getAttribute('href').toLowerCase().startsWith('javascript:'))
                    })"""
                )
                record(sname, expected_sub in (st["status"] or "") and "Đã cập nhật thông tin mới nhất" not in (st["status"] or "") and not st["anyJsHref"] and st["winHref"].startswith("https://github.com/"), st)
                ctx_m.close()

            # 6. Empty notes clears fallback notes
            base_manifest = json.loads((SITE_DIR / "update-manifest.json").read_text(encoding="utf-8"))
            en_m = json.loads(json.dumps(base_manifest))
            en_m["windows"]["notes"] = ""
            en_m["android"]["notes"] = ""
            ctx_en = browser.new_context(viewport={"width": 1280, "height": 800})
            page_en = ctx_en.new_page()
            page_en.route("**/update-manifest.json", lambda r: r.fulfill(status=200, content_type="application/json", body=json.dumps(en_m)))
            page_en.goto(base_url, wait_until="networkidle")
            page_en.locator("#release-details summary").click()
            page_en.wait_for_timeout(150)
            en_state = page_en.evaluate(
                """() => {
                  const wn = document.querySelector('[data-manifest-text="windows.notes"]');
                  const an = document.querySelector('[data-manifest-text="android.notes"]');
                  return { winNotesText: wn?.textContent, winDisplay: wn ? getComputedStyle(wn).display : null, andNotesText: an?.textContent, andDisplay: an ? getComputedStyle(an).display : null };
                }"""
            )
            record("manifest_empty_notes_clears_fallback", en_state["winNotesText"] == "" and en_state["winDisplay"] == "none" and en_state["andNotesText"] == "" and en_state["andDisplay"] == "none", en_state)
            ctx_en.close()

            # 7. JavaScript disabled fallback
            ctx_nojs = browser.new_context(viewport={"width": 1280, "height": 800}, java_script_enabled=False)
            page_nojs = ctx_nojs.new_page()
            page_nojs.goto(base_url, wait_until="load")
            nojs_state = page_nojs.evaluate(
                """() => ({
                  winHref: document.querySelector('[data-manifest-href="windows"]')?.getAttribute('href'),
                  andHref: document.querySelector('[data-manifest-href="android"]')?.getAttribute('href'),
                  winSizePlain: document.querySelector('[data-manifest-text="windows.sizePlain"]')?.textContent?.trim(),
                  andSizePlain: document.querySelector('[data-manifest-text="android.sizePlain"]')?.textContent?.trim(),
                  winShaLen: (document.querySelector('[data-manifest-text="windows.sha256"]')?.textContent?.trim() || '').length,
                  andShaLen: (document.querySelector('[data-manifest-text="android.sha256"]')?.textContent?.trim() || '').length,
                  status: document.getElementById('manifest-status')?.textContent?.trim(),
                  hasTokensLeft: /__[A-Z0-9_]+__/.test(document.documentElement.innerHTML),
                })"""
            )
            record(
                "javascript_disabled_fallback",
                nojs_state["winHref"].startswith("https://github.com/")
                and nojs_state["andHref"].startswith("https://github.com/")
                and nojs_state["winSizePlain"] == "Khoảng 6,6 MB"
                and nojs_state["andSizePlain"] == "Khoảng 2,4 MB"
                and nojs_state["winShaLen"] == 64
                and nojs_state["andShaLen"] == 64
                and "Đã cập nhật thông tin mới nhất" not in nojs_state["status"]
                and not nojs_state["hasTokensLeft"],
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
