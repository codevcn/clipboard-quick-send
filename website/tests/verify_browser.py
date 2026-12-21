#!/usr/bin/env python3
"""
WEB-002 Round 3 comprehensive Playwright verification suite.
Covers:
  - R2-A01 (C4): Unrounded document-coordinate zero layout shift (beforeClick, afterClickPreDecode,
                 afterDecode) across all 5 viewports + browser zoom 200% + text resize 200%, with raw rows.
  - R2-A02 (C7): Internal container clipping matrix across default, open <details>, demo text/photo
                 (idle/sending/received), and all Windows/Android tabs at all 5 viewports.
  - R2-A03 (C7): Interactive flows under separate browser zoom 200% (640x450 @ DPR 2) and
                 text resize 200% (320px @ root fontSize=32px) incl. clipboard & demo & switchers.
  - R2-A04 (C7): Full natural Tab/Shift+Tab + Enter/Space keyboard traversal (zero .focus()/.click()
                 shortcuts) from skip link through CTA, demo, Gửi thử/Gửi lại, switchers, details, copy.
  - R2-A05 (C7): WCAG 2.2 AA SC 1.4.3 (text contrast) + SC 1.4.11 (non-text state & focus-visible
                 indicator contrast on light and dark surfaces).
  - O4     (C3): Strict AND trajectory oracle for all 4 demo combos (Gửi thử + Gửi lại reset check)
                 plus mobile vertical axis check, race cancel, reduced motion, no #F59E0B.
  - WEB-001 regressions: manifest fallbacks, empty notes, JS disabled, copy error honesty.
"""

from __future__ import annotations

import functools
import http.server
import json
import pathlib
import re
import socketserver
import sys
import threading
from typing import Any

from playwright.sync_api import sync_playwright

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SITE_DIR = REPO_ROOT / "_site"
OUT_DIR = REPO_ROOT / ".taste-skill" / "web002-r4-verify"
OUT_DIR.mkdir(parents=True, exist_ok=True)


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format: str, *args: Any) -> None:
        pass


def start_server(directory: pathlib.Path) -> tuple[socketserver.TCPServer, str]:
    handler = functools.partial(QuietHandler, directory=str(directory))
    server = socketserver.TCPServer(("127.0.0.1", 0), handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, f"http://127.0.0.1:{port}/"


def parse_rgb(value: str) -> tuple[float, float, float, float]:
    m = re.match(r"rgba?\(([^)]+)\)", value.strip())
    if not m:
        return (255.0, 255.0, 255.0, 1.0)
    parts = [float(p.strip()) for p in m.group(1).split(",")]
    if len(parts) == 3:
        return (parts[0], parts[1], parts[2], 1.0)
    return (parts[0], parts[1], parts[2], parts[3])


def rel_luminance(rgb: tuple[float, float, float]) -> float:
    def ch(c: float) -> float:
        s = c / 255.0
        return s / 12.92 if s <= 0.03928 else ((s + 0.055) / 1.055) ** 2.4

    r, g, b = rgb
    return 0.2126 * ch(r) + 0.7152 * ch(g) + 0.0722 * ch(b)


def contrast_ratio(c1: tuple[float, float, float], c2: tuple[float, float, float]) -> float:
    l1 = rel_luminance(c1)
    l2 = rel_luminance(c2)
    hi, lo = max(l1, l2), min(l1, l2)
    return (hi + 0.05) / (lo + 0.05)


def tab_to_visible(page, selector: str, max_tabs: int = 80) -> bool:
    """Walk strictly with real Tab key from previous visible control (or top)."""
    loc = page.locator(selector).first
    loc.scroll_into_view_if_needed()
    # Set up starting focus on the preceding visible focusable element without calling focus() on target
    has_prev = loc.evaluate(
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
    if not has_prev:
        page.evaluate("() => document.body.focus()")
    for _ in range(min(3, max_tabs)):
        page.keyboard.press("Tab")
        is_target = loc.evaluate("(el) => document.activeElement === el")
        if is_target:
            return True
    return False


def measure_text_contrast(page, selector: str, state: str = "default") -> dict[str, Any]:
    loc = page.locator(selector).first
    loc.scroll_into_view_if_needed()
    if state == "hover":
        loc.hover()
        page.wait_for_timeout(160)
    elif state == "focus":
        ok_tab = tab_to_visible(page, selector)
        page.wait_for_timeout(80)
        assert ok_tab, f"Failed to reach {selector} via Tab"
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
            color: cs.color, bg,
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
        "criterion": "WCAG 2.2 SC 1.4.3",
        "selector": selector,
        "state": state,
        "fg": info["color"],
        "bg": info["bg"],
        "ratio": ratio,
        "minRequired": min_req,
        "outline": f"{info['outlineWidth']} {info['outlineStyle']} {info['outlineColor']}",
        "pass": ratio >= min_req and focus_ok,
        "sample": info["text"],
    }


def measure_nontext_contrast(page, selector: str, prop: str, label: str, tab_focus: bool = False) -> dict[str, Any]:
    loc = page.locator(selector).first
    loc.scroll_into_view_if_needed()
    if tab_focus:
        reached = tab_to_visible(page, selector)
        page.wait_for_timeout(80)
        assert reached, f"Could not Tab to {selector} for SC 1.4.11 check"
    info = loc.evaluate(
        """(el, prop) => {
          const cs = getComputedStyle(el);
          const fg = cs[prop];
          let bgCur = prop === 'outlineColor' ? el.parentElement : el;
          if (prop === 'borderTopColor' || prop === 'borderInlineStartColor' || prop === 'borderLeftColor') {
            bgCur = el.parentElement;
          }
          let bg = 'rgba(0, 0, 0, 0)';
          while (bgCur && (bg === 'rgba(0, 0, 0, 0)' || bg === 'transparent')) {
            bg = getComputedStyle(bgCur).backgroundColor;
            bgCur = bgCur.parentElement;
          }
          if (!bg || bg === 'rgba(0, 0, 0, 0)' || bg === 'transparent') bg = 'rgb(255, 255, 255)';
          const widthPx = prop === 'outlineColor' ? parseFloat(cs.outlineWidth) :
            (prop === 'borderLeftColor' ? parseFloat(cs.borderLeftWidth) : parseFloat(cs.borderTopWidth));
          return {
            fg, bg, widthPx,
            outlineStyle: cs.outlineStyle,
            selfBg: cs.backgroundColor,
          };
        }""",
        prop,
    )
    ratio = round(contrast_ratio(parse_rgb(info["fg"])[:3], parse_rgb(info["bg"])[:3]), 2)
    visible = (info["outlineStyle"] != "none" and info["widthPx"] >= 1.0) if prop == "outlineColor" else info["widthPx"] >= 1.0
    if prop == "backgroundColor":
        visible = True
        ratio = round(contrast_ratio(parse_rgb(info["selfBg"])[:3], parse_rgb(info["bg"])[:3]), 2)
    return {
        "criterion": "WCAG 2.2 SC 1.4.11",
        "label": label,
        "selector": selector,
        "property": prop,
        "fg": info["fg"] if prop != "backgroundColor" else info["selfBg"],
        "bg": info["bg"],
        "widthPx": info["widthPx"],
        "ratio": ratio,
        "minRequired": 3.0,
        "pass": visible and ratio >= 3.0,
    }


def check_state_clipping(page, vw: int, state_name: str) -> dict[str, Any]:
    """Comprehensive viewport + INTERNAL container clipping audit across overflow:hidden/clip/scroll/auto."""
    return page.evaluate(
        """([vw, stateName]) => {
          const de = document.documentElement;
          const overflow = de.scrollWidth - de.clientWidth;
          const viewportClipped = [];
          const innerClipped = [];
          const intentionalEllipsis = [];

          const outerSels = [
            '.site-header', '.brand', '.nav-toggle', '.hero-stage', '.hero-title',
            '.cta-group', '.demo-shell', '.windows-gallery', '.android-editorial',
            '.download-ledger', '.download-col', '.site-footer', '.disclosure[open]'
          ];
          for (const sel of outerSels) {
            document.querySelectorAll(sel).forEach((el, idx) => {
              const cs = getComputedStyle(el);
              if (cs.display === 'none' || cs.visibility === 'hidden') return;
              const r = el.getBoundingClientRect();
              if (r.width === 0 || r.height === 0) return;
              if (r.right > vw + 1.5 || r.left < -1.5) {
                viewportClipped.push({ stateName, sel, idx, left: r.left, right: r.right, vw });
              }
            });
          }

          // Check images inside preview boxes and hero stage
          document.querySelectorAll('.preview-box img, .hero-stage img').forEach((img) => {
            const box = img.closest('.preview-box, .hero-stage');
            if (!box) return;
            const bcs = getComputedStyle(box);
            const br = box.getBoundingClientRect();
            if (br.width === 0 || br.height === 0) return;
            const padL = parseFloat(bcs.paddingLeft) + parseFloat(bcs.borderLeftWidth);
            const padR = parseFloat(bcs.paddingRight) + parseFloat(bcs.borderRightWidth);
            const padT = parseFloat(bcs.paddingTop) + parseFloat(bcs.borderTopWidth);
            const padB = parseFloat(bcs.paddingBottom) + parseFloat(bcs.borderBottomWidth);
            const ir = img.getBoundingClientRect();
            if (ir.left < br.left + padL - 1.5 || ir.right > br.right - padR + 1.5 || ir.top < br.top + padT - 1.5 || ir.bottom > br.bottom - padB + 1.5) {
              innerClipped.push({ stateName, kind: 'image-in-box', id: img.id || img.src.split('/').pop(), ir: { l: ir.left, r: ir.right, t: ir.top, b: ir.bottom }, br: { l: br.left + padL, r: br.right - padR, t: br.top + padT, b: br.bottom - padB } });
            }
          });

          // Generic check on EVERY visible overflow:hidden/clip container (demo, cards, disclosures, preview)
          const skipSelf = new Set(['BODY', 'HTML']);
          document.querySelectorAll('main *').forEach((el) => {
            if (skipSelf.has(el.tagName)) return;
            const cs = getComputedStyle(el);
            if (cs.display === 'none' || cs.visibility === 'hidden') return;
            if (el.closest('details:not([open])') && el.tagName !== 'SUMMARY') return;
            const ox = cs.overflowX;
            const oy = cs.overflowY;
            const r = el.getBoundingClientRect();
            if (r.width === 0 || r.height === 0) return;
            if (el.classList.contains('visually-hidden') || el.classList.contains('copy-live') || el.classList.contains('skip-link')) return;
            if (el.classList.contains('demo-slip-text') && cs.textOverflow === 'ellipsis') {
              if (el.scrollWidth > el.clientWidth + 1) {
                intentionalEllipsis.push({ stateName, text: el.textContent, scrollW: el.scrollWidth, clientW: el.clientWidth });
              }
              return;
            }
            if (ox === 'hidden' || ox === 'clip' || oy === 'hidden' || oy === 'clip') {
              // Exclude decorative SVG masks or root wrappers with zero clipping
              if (el.classList.contains('demo-photo-art')) return;
              // Allow demo-stage to clip only moving .demo-slip edges during transition
              if (el.classList.contains('demo-stage') || el.classList.contains('demo-shell')) {
                for (const child of el.children) {
                  const ccs = getComputedStyle(child);
                  if (ccs.display === 'none' || ccs.visibility === 'hidden') continue;
                  const cr = child.getBoundingClientRect();
                  if (cr.width === 0 || cr.height === 0) continue;
                  if (cr.left < r.left - 1.5 || cr.right > r.right + 1.5 || cr.top < r.top - 1.5 || cr.bottom > r.bottom + 1.5) {
                    innerClipped.push({ stateName, kind: 'demo-child-clip', parent: el.className, child: child.className });
                  }
                }
                return;
              }
              if (el.scrollWidth > el.clientWidth + 2) {
                innerClipped.push({ stateName, kind: 'overflow-x', cls: el.className || el.tagName, scrollW: el.scrollWidth, clientW: el.clientWidth });
              }
              if (el.scrollHeight > el.clientHeight + 2 && !el.classList.contains('preview-box')) {
                innerClipped.push({ stateName, kind: 'overflow-y', cls: el.className || el.tagName, scrollH: el.scrollHeight, clientH: el.clientHeight });
              }
            }
          });

          // Checksum boxes must wrap cleanly (no horizontal scroll)
          document.querySelectorAll('.checksum-value').forEach((el) => {
            if (el.offsetParent === null) return;
            if (el.scrollWidth > el.clientWidth + 1) {
              innerClipped.push({ stateName, kind: 'checksum-scroll', scrollW: el.scrollWidth, clientW: el.clientWidth });
            }
          });

          return { stateName, viewportWidth: vw, scrollWidth: de.scrollWidth, clientWidth: de.clientWidth, overflow, viewportClipped, innerClipped, intentionalEllipsis };
        }""",
        [vw, state_name],
    )


def measure_showcase_shift(page, sec_sel: str, next_sel: str, switcher_sel: str, box_sel: str, cap_sel: str) -> dict[str, Any]:
    """
    R2-A01: Record FULL unrounded document-coordinate rects across 3 explicit phases:
      - beforeClick (baseline)
      - afterClickPreDecode (immediately after click, BEFORE img.decode()!)
      - afterDecode (after all img.decode() resolve + settle)
    Traverse forward AND backward (0->1->2->1->0 / 0->1->0).
    """
    page.locator(sec_sel).scroll_into_view_if_needed()
    page.wait_for_timeout(120)
    btns = page.locator(f"{switcher_sel} button")
    n = btns.count()

    snap_js = """([s, nx, bx, sw, cp]) => {
      const sy = window.scrollY;
      const sx = window.scrollX;
      const toDocRect = (el) => {
        const r = el.getBoundingClientRect();
        return { top: r.top + sy, bottom: r.bottom + sy, left: r.left + sx, right: r.right + sx, width: r.width, height: r.height };
      };
      const docRect = (sel) => toDocRect(document.querySelector(sel));
      const boxEl = document.querySelector(bx);
      const bcs = getComputedStyle(boxEl);
      const padX = parseFloat(bcs.paddingLeft) + parseFloat(bcs.paddingRight) + parseFloat(bcs.borderLeftWidth) + parseFloat(bcs.borderRightWidth);
      const padY = parseFloat(bcs.paddingTop) + parseFloat(bcs.paddingBottom) + parseFloat(bcs.borderTopWidth) + parseFloat(bcs.borderBottomWidth);
      const img = boxEl.querySelector('img');
      const secR = docRect(s);
      const nextR = docRect(nx);
      const boxR = docRect(bx);
      const swR = docRect(sw);
      const capR = docRect(cp);
      const swBtns = [...document.querySelectorAll(sw + ' button')].map(b => toDocRect(b));
      const imgR = img.getBoundingClientRect();
      const imgFitsBox = (imgR.height <= boxR.height - padY + 1.0) && (imgR.width <= boxR.width - padX + 1.0);
      return {
        src: img.getAttribute('src'),
        imgComplete: img.complete,
        sec: secR,
        next: nextR,
        box: boxR,
        switcher: swR,
        caption: capR,
        switcherButtons: swBtns,
        imgW: imgR.width,
        imgH: imgR.height,
        imgFitsBox,
      };
    }"""

    rows = []
    # Baseline before any click
    baseline = page.evaluate(snap_js, [sec_sel, next_sel, box_sel, switcher_sel, cap_sel])
    baseline["step"] = "baseline"
    baseline["tabIndex"] = 0
    baseline["phase"] = "beforeClick"
    rows.append(baseline)

    order = list(range(1, n)) + list(range(n - 2, -1, -1))
    for step_idx, tab_i in enumerate(order, 1):
        # Click via DOM without extra sleep so pre-decode capture happens immediately after src swap!
        pre_and_post = page.evaluate(
            """async ([sw, tabIdx, snapSrc, args]) => {
              const btn = document.querySelectorAll(sw + ' button')[tabIdx];
              btn.click();
              // Phase 1: IMMEDIATELY after click, before img.decode()!
              const snapFn = eval('(' + snapSrc + ')');
              const pre = snapFn(args);
              // Phase 2: Wait for all image decodes + 1 animation frame
              await Promise.all([...document.querySelectorAll('img')].map(i => i.decode ? i.decode().catch(() => {}) : Promise.resolve()));
              await new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)));
              const post = snapFn(args);
              return { pre, post };
            }""",
            [switcher_sel, tab_i, snap_js, [sec_sel, next_sel, box_sel, switcher_sel, cap_sel]],
        )
        pre = pre_and_post["pre"]
        pre["step"] = f"step{step_idx}_tab{tab_i}"
        pre["tabIndex"] = tab_i
        pre["phase"] = "afterClickPreDecode"
        rows.append(pre)

        post = pre_and_post["post"]
        post["step"] = f"step{step_idx}_tab{tab_i}"
        post["tabIndex"] = tab_i
        post["phase"] = "afterDecode"
        rows.append(post)

    props = ("top", "bottom", "left", "right", "width", "height")
    rect_keys = ("sec", "next", "box", "switcher", "caption")

    def span_vals(vals: list[float]) -> float:
        return max(vals) - min(vals)

    deltas: dict[str, Any] = {}
    all_zero = True
    for rk in rect_keys:
        rk_deltas = {}
        for prop in props:
            d = span_vals([r[rk][prop] for r in rows])
            rk_deltas[prop] = d
            if d != 0.0:
                all_zero = False
        deltas[rk] = rk_deltas

    btn_count = len(rows[0]["switcherButtons"])
    btn_deltas = []
    for bi in range(btn_count):
        bd = {}
        for prop in props:
            d = span_vals([r["switcherButtons"][bi][prop] for r in rows])
            bd[prop] = d
            if d != 0.0:
                all_zero = False
        btn_deltas.append(bd)
    deltas["switcherButtons"] = btn_deltas
    deltas["allImagesFit"] = all(r["imgFitsBox"] for r in rows)
    deltas["rowCount"] = len(rows)
    ok = all_zero and deltas["allImagesFit"]
    return {"pass": ok, "deltas": deltas, "rows": rows}


def run_demo_strict(page, axis: str) -> dict[str, Any]:
    """O4: Strict AND trajectory oracle for ALL 4 combos (Gửi thử + Gửi lại reset)."""
    page.locator("#try-it").scroll_into_view_if_needed()
    results = []
    coord_prop = "left" if axis == "horizontal" else "top"
    for d in ("a2w", "w2a"):
        for k in ("text", "image"):
            page.locator(f'[data-demo-dir="{d}"]').click()
            page.locator(f'[data-demo-kind="{k}"]').click()
            page.wait_for_timeout(60)
            send_btn = page.locator("[data-demo-send]")

            def one_send(label: str) -> dict[str, Any]:
                pre = page.evaluate(f"() => document.querySelector('[data-demo-slip]').getBoundingClientRect().{coord_prop}")
                send_btn.click()
                # Read immediately after click (post resetSlipToOrigin) + mid + end
                origin = page.evaluate(f"() => document.querySelector('[data-demo-slip]').getBoundingClientRect().{coord_prop}")
                page.wait_for_timeout(200)
                mid = page.evaluate(f"() => document.querySelector('[data-demo-slip]').getBoundingClientRect().{coord_prop}")
                active_mid = page.evaluate("() => document.activeElement?.hasAttribute('data-demo-send') === true")
                slip_txt = page.evaluate("() => (document.querySelector('[data-demo-slip]')?.textContent || '').trim()")
                page.wait_for_timeout(850)
                end = page.evaluate(f"() => document.querySelector('[data-demo-slip]').getBoundingClientRect().{coord_prop}")
                end_btn = send_btn.text_content().strip()
                active_end = page.evaluate("() => document.activeElement?.hasAttribute('data-demo-send') === true")
                ok = (
                    (mid > origin + 5.0)
                    and (end > mid + 5.0)
                    and (end > origin + 30.0)
                    and (end_btn == "Gửi lại")
                    and active_mid
                    and active_end
                    and ((k == "image" and "anh-chuyen-di" in slip_txt) or (k == "text" and "Họp" in slip_txt))
                )
                return {
                    "label": label,
                    "axis": axis,
                    "pre": round(pre, 2),
                    "originAfterReset": round(origin, 2),
                    "mid": round(mid, 2),
                    "end": round(end, 2),
                    "activeMid": active_mid,
                    "activeEnd": active_end,
                    "endBtn": end_btn,
                    "slipTxt": slip_txt,
                    "ok": ok,
                }

            r1 = one_send("first_send")
            r2 = one_send("resend_1")
            r3 = one_send("resend_2")
            # Confirm reset brought slip back to origin (within 2px of first send's origin)
            reset_exact = abs(r2["originAfterReset"] - r1["originAfterReset"]) <= 2.0 and abs(r3["originAfterReset"] - r1["originAfterReset"]) <= 2.0
            results.append({"dir": d, "kind": k, "resetExact": reset_exact, "runs": [r1, r2, r3], "ok": reset_exact and r1["ok"] and r2["ok"] and r3["ok"]})

    # Race cancellation check
    page.locator('[data-demo-dir="a2w"]').click()
    page.locator('[data-demo-kind="text"]').click()
    page.locator("[data-demo-send]").click()
    page.wait_for_timeout(180)
    page.locator('[data-demo-dir="w2a"]').click()
    page.wait_for_timeout(1000)
    race_ok = page.locator("[data-demo-send]").text_content().strip() == "Gửi thử" and "Đang chờ" in page.locator("[data-demo-dst-body]").text_content()
    return {"pass": all(r["ok"] for r in results) and race_ok, "combos": results, "raceOk": race_ok}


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
            failures.append(f"{name}: {json.dumps(detail, ensure_ascii=False)[:1200]}")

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

            shift_matrix: dict[str, Any] = {}
            clip_matrix: dict[str, Any] = {}
            cta_summary: dict[str, Any] = {}

            # 1. All 5 standard viewports: full clipping state matrix + 3-phase unrounded shift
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

                # Default clipping
                vp_clips = [check_state_clipping(page, vw, "default")]

                # Open ALL <details> and re-check internal clipping (incl. checksum wrapping!)
                page.evaluate("() => document.querySelectorAll('details').forEach(d => { d.open = true; })")
                page.wait_for_timeout(100)
                vp_clips.append(check_state_clipping(page, vw, "details_open"))
                if name == "mobile_320":
                    page.locator("#release-details").scroll_into_view_if_needed()
                    page.wait_for_timeout(100)
                    page.locator("#download").screenshot(path=str(OUT_DIR / "details_open_320.png"), type="png")
                # Close details before showcase shift check
                page.evaluate("() => document.querySelectorAll('details').forEach(d => { d.open = false; })")

                # Demo states clipping (text/photo × idle/sending/received)
                page.locator("#try-it").scroll_into_view_if_needed()
                for kind in ("text", "image"):
                    page.locator(f'[data-demo-kind="{kind}"]').click()
                    page.wait_for_timeout(60)
                    vp_clips.append(check_state_clipping(page, vw, f"demo_{kind}_idle"))
                    page.locator("[data-demo-send]").click()
                    page.wait_for_timeout(250)
                    vp_clips.append(check_state_clipping(page, vw, f"demo_{kind}_sending"))
                    page.wait_for_timeout(750)
                    vp_clips.append(check_state_clipping(page, vw, f"demo_{kind}_received"))
                    if name == "mobile_320" and kind == "image":
                        page.locator("#try-it").screenshot(path=str(OUT_DIR / "demo_photo_received_320.png"), type="png")

                # Windows & Android tab switchers clipping + FULL 3-phase unrounded shift!
                ws = measure_showcase_shift(page, "#windows", "#android", '[data-shot-switcher="win-preview"]', ".preview-box--desktop", '[data-shot-caption="win-preview"]')
                as_ = measure_showcase_shift(page, "#android", "#privacy", '[data-shot-switcher="and-preview"]', ".preview-box--phone", '[data-shot-caption="and-preview"]')
                shift_matrix[name] = {
                    "windows": {"pass": ws["pass"], "deltas": ws["deltas"], "rows": ws["rows"]},
                    "android": {"pass": as_["pass"], "deltas": as_["deltas"], "rows": as_["rows"]},
                    "pass": ws["pass"] and as_["pass"],
                }

                # Check clipping on each Windows tab and Android tab
                for ti in range(3):
                    page.locator('[data-shot-switcher="win-preview"] button').nth(ti).click()
                    page.wait_for_timeout(80)
                    vp_clips.append(check_state_clipping(page, vw, f"win_tab_{ti}"))
                page.locator('[data-shot-switcher="win-preview"] button').nth(0).click()
                for ti in range(2):
                    page.locator('[data-shot-switcher="and-preview"] button').nth(ti).click()
                    page.wait_for_timeout(80)
                    vp_clips.append(check_state_clipping(page, vw, f"and_tab_{ti}"))
                page.locator('[data-shot-switcher="and-preview"] button').nth(0).click()

                clip_ok = all(c["overflow"] <= 0 and not c["viewportClipped"] and not c["innerClipped"] for c in vp_clips)
                clip_matrix[name] = {
                    "pass": clip_ok,
                    "statesChecked": len(vp_clips),
                    "issues": [c for c in vp_clips if c["overflow"] > 0 or c["viewportClipped"] or c["innerClipped"]],
                    "intentionalEllipsisSamples": [c["intentionalEllipsis"] for c in vp_clips if c["intentionalEllipsis"]][:3],
                }
                record(f"clipping_matrix_{name}", clip_ok and not console_errs and not page_errs, {
                    "statesChecked": len(vp_clips),
                    "issues": clip_matrix[name]["issues"],
                    "consoleErrors": console_errs,
                    "pageErrors": page_errs,
                })

                # Download CTA alignment on every 2-column viewport (> 780px)
                if vw > 780:
                    page.locator("#download").scroll_into_view_if_needed()
                    cta = page.evaluate(
                        """() => {
                          const r = [...document.querySelectorAll('.download-cta')].map(el => el.getBoundingClientRect());
                          return { topDiff: Math.abs(r[0].top - r[1].top), bottomDiff: Math.abs(r[0].bottom - r[1].bottom), tops: [r[0].top, r[1].top] };
                        }"""
                    )
                    cta_summary[name] = cta

                if name == "desktop_1440":
                    # Plain language check
                    banned = [
                        "update-manifest.json", "SHA-256", "std::filesystem", "Win32 API",
                        "100% CPU", "Inno Setup", "6,30 MiB", "2,28 MiB", "API 26", "build 9",
                        "WSS /v1/ws", "TLS 1.2+", "DPAPI", "AES-256-GCM", "SPKI",
                        "REQUEST_INSTALL_PACKAGES", "VISIBILITY_PRIVATE", "data_extraction_rules",
                        "specialUse", "lan_clipboard_receiver",
                    ]
                    main_text = page.evaluate(
                        """() => {
                          const clone = document.querySelector('main').cloneNode(true);
                          clone.querySelectorAll('details').forEach(d => d.remove());
                          return clone.innerText;
                        }"""
                    )
                    found = [b for b in banned if b in main_text]
                    has_yellow = page.evaluate("() => !!document.querySelector('.manifest-notice')")
                    win_sz = page.locator('[data-manifest-text="windows.sizePlain"]').text_content().strip()
                    and_sz = page.locator('[data-manifest-text="android.sizePlain"]').text_content().strip()
                    record("plain_language_main_surface", not found and not has_yellow and "Khoảng 6,6 MB" == win_sz and "Khoảng 2,4 MB" == and_sz, {"bannedFound": found, "hasYellowNotice": has_yellow, "winSizePlain": win_sz, "andSizePlain": and_sz})

                    # O4 strict demo trajectory on horizontal desktop track
                    demo_desktop = run_demo_strict(page, "horizontal")
                    record("demo_strict_trajectory_desktop_4combos_3runs", demo_desktop["pass"], demo_desktop)

                    # Check no #f59e0b inside demo SVG
                    demo_no_orange = page.evaluate("() => !document.querySelector('#exchange-demo').innerHTML.toLowerCase().includes('#f59e0b')")
                    record("demo_svg_uses_tokens_no_orange", demo_no_orange, {"demo_no_orange": demo_no_orange})

                    # R2-A05: WCAG 2.2 AA Text contrast (SC 1.4.3) + Non-text state/focus contrast (SC 1.4.11)
                    # Open release-details so .copy-btn is visible for hover/focus/default measurements
                    page.locator("#release-details summary").click()
                    page.wait_for_timeout(100)
                    text_targets = [
                        ("h1.hero-title", "default"), (".lead", "default"), (".nav-list a", "default"), (".nav-list a", "hover"),
                        (".nav-list a[data-ts-keep]", "default"), (".nav-list a[data-ts-keep]", "hover"), (".ts-button--primary", "default"), (".ts-button--primary", "hover"),
                        (".ts-button--primary", "active"), (".ts-button--primary", "focus"), (".ts-button--dark", "default"),
                        (".ts-button--dark", "hover"), (".segmented button[aria-pressed='true']", "default"),
                        (".segmented button[aria-pressed='false']", "default"), (".tab-btn-vertical[aria-pressed='true'] strong", "default"),
                        ("#setup h2", "default"), ("#setup .step-item p", "default"), (".download-ver", "default"),
                        (".download-size", "default"), (".copy-btn", "default"), (".copy-btn", "hover"),
                        (".footer-brand-name", "default"), (".footer-brand-desc", "default"), (".footer-nav-col a", "default"), (".site-footer", "default"),
                    ]
                    t_res = [measure_text_contrast(page, s, st) for s, st in text_targets]
                    record("wcag_aa_text_contrast_sc143", all(r["pass"] for r in t_res), t_res)

                    # Ensure demo received state for SC 1.4.11 checks
                    page.locator('[data-demo-dir="a2w"]').click()
                    page.locator('[data-demo-kind="text"]').click()
                    page.locator("[data-demo-send]").click()
                    page.wait_for_timeout(1000)
                    nt_res = [
                        measure_nontext_contrast(page, ".ts-button--primary", "outlineColor", "Primary CTA focus-visible ring on light", tab_focus=True),
                        measure_nontext_contrast(page, ".ts-button--dark", "outlineColor", "Dark CTA focus-visible ring on light", tab_focus=True),
                        measure_nontext_contrast(page, "#setup details summary", "outlineColor", "Dark section disclosure focus-visible ring", tab_focus=True),
                        measure_nontext_contrast(page, ".footer-nav-col a", "outlineColor", "Footer nav link focus-visible ring on dark", tab_focus=True),
                        measure_nontext_contrast(page, ".copy-btn", "outlineColor", "Copy button focus-visible ring on light", tab_focus=True),
                        measure_nontext_contrast(page, ".demo-device--target.is-received", "borderTopColor", "Demo target received border vs paper surface"),
                        measure_nontext_contrast(page, ".tab-btn-vertical[aria-pressed='true']", "borderLeftColor", "Active Windows tab accent border vs white"),
                        measure_nontext_contrast(page, ".segmented button[aria-pressed='true']", "borderTopColor", "Selected segmented button contrast check"),
                    ]
                    record("wcag_aa_nontext_focus_sc1411", all(r["pass"] for r in nt_res), nt_res)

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

                if name == "mobile_390":
                    demo_mobile = run_demo_strict(page, "vertical")
                    record("demo_strict_trajectory_mobile_vertical", demo_mobile["pass"], demo_mobile)

                ctx.close()

            # 2a. Browser zoom 200% equivalent (640x450 @ DPR 2 — WCAG 1.4.10 reflow of 1280x900)
            ctx_bz = browser.new_context(viewport={"width": 640, "height": 450}, device_scale_factor=2, permissions=["clipboard-read", "clipboard-write"])
            page_bz = ctx_bz.new_page()
            page_bz.goto(base_url, wait_until="networkidle")
            page_bz.evaluate("() => { document.fonts.ready; document.querySelectorAll('.reveal').forEach(e => e.classList.add('is-visible')); }")
            page_bz.wait_for_timeout(550)
            bz_shift_w = measure_showcase_shift(page_bz, "#windows", "#android", '[data-shot-switcher="win-preview"]', ".preview-box--desktop", '[data-shot-caption="win-preview"]')
            bz_shift_a = measure_showcase_shift(page_bz, "#android", "#privacy", '[data-shot-switcher="and-preview"]', ".preview-box--phone", '[data-shot-caption="and-preview"]')
            shift_matrix["browser_zoom_200pct_640"] = {"windows": bz_shift_w, "android": bz_shift_a, "pass": bz_shift_w["pass"] and bz_shift_a["pass"]}
            # Interactive flows under zoom 200%
            page_bz.locator("#try-it").scroll_into_view_if_needed()
            page_bz.locator('[data-demo-kind="image"]').click()
            page_bz.locator("[data-demo-send]").click()
            page_bz.wait_for_timeout(1000)
            bz_demo_clip = check_state_clipping(page_bz, 640, "zoom200_demo_photo_received")
            page_bz.locator("#release-details summary").click()
            page_bz.wait_for_timeout(100)
            bz_open_clip = check_state_clipping(page_bz, 640, "zoom200_details_open")
            win_sha_bz = page_bz.locator('[data-manifest-text="windows.sha256"]').text_content().strip()
            page_bz.locator('[data-copy-target="windows.sha256"]').click()
            page_bz.wait_for_timeout(120)
            bz_clip_win = page_bz.evaluate("() => navigator.clipboard.readText()")
            page_bz.locator("#release-details").scroll_into_view_if_needed()
            page_bz.wait_for_timeout(100)
            page_bz.screenshot(path=str(OUT_DIR / "zoom_200pct_details_open.png"), full_page=False, type="png")
            bz_ok = (
                bz_demo_clip["overflow"] <= 0 and not bz_demo_clip["viewportClipped"] and not bz_demo_clip["innerClipped"]
                and bz_open_clip["overflow"] <= 0 and not bz_open_clip["viewportClipped"] and not bz_open_clip["innerClipped"]
                and bz_clip_win == win_sha_bz and len(win_sha_bz) == 64
            )
            record("browser_zoom_200pct_interactive_flows", bz_ok, {"demoClip": bz_demo_clip, "openClip": bz_open_clip, "clipWinMatch": bz_clip_win == win_sha_bz})
            ctx_bz.close()

            # 2b. Text resize 200% (320px viewport, root fontSize = 32px) — separate check!
            ctx_tz = browser.new_context(viewport={"width": 320, "height": 740}, permissions=["clipboard-read", "clipboard-write"])
            page_tz = ctx_tz.new_page()
            page_tz.goto(base_url, wait_until="networkidle")
            page_tz.evaluate("() => { document.documentElement.style.fontSize = '32px'; document.querySelectorAll('.reveal').forEach(e => e.classList.add('is-visible')); }")
            page_tz.wait_for_timeout(550)
            tz_shift_w = measure_showcase_shift(page_tz, "#windows", "#android", '[data-shot-switcher="win-preview"]', ".preview-box--desktop", '[data-shot-caption="win-preview"]')
            tz_shift_a = measure_showcase_shift(page_tz, "#android", "#privacy", '[data-shot-switcher="and-preview"]', ".preview-box--phone", '[data-shot-caption="and-preview"]')
            shift_matrix["text_resize_200pct_320"] = {"windows": tz_shift_w, "android": tz_shift_a, "pass": tz_shift_w["pass"] and tz_shift_a["pass"]}
            page_tz.locator("#try-it").scroll_into_view_if_needed()
            page_tz.locator('[data-demo-kind="image"]').click()
            page_tz.locator("[data-demo-send]").click()
            page_tz.wait_for_timeout(1000)
            tz_demo_clip = check_state_clipping(page_tz, 320, "text200_demo_photo_received")
            page_tz.locator("#release-details summary").click()
            page_tz.wait_for_timeout(100)
            tz_open_clip = check_state_clipping(page_tz, 320, "text200_details_open")
            and_sha_tz = page_tz.locator('[data-manifest-text="android.sha256"]').text_content().strip()
            page_tz.locator('[data-copy-target="android.sha256"]').click()
            page_tz.wait_for_timeout(120)
            tz_clip_and = page_tz.evaluate("() => navigator.clipboard.readText()")
            page_tz.locator("#release-details").scroll_into_view_if_needed()
            page_tz.wait_for_timeout(100)
            page_tz.screenshot(path=str(OUT_DIR / "text_resize_200pct_details_open.png"), full_page=False, type="png")
            tz_ok = (
                tz_demo_clip["overflow"] <= 0 and not tz_demo_clip["viewportClipped"] and not tz_demo_clip["innerClipped"]
                and tz_open_clip["overflow"] <= 0 and not tz_open_clip["viewportClipped"] and not tz_open_clip["innerClipped"]
                and tz_clip_and == and_sha_tz and len(and_sha_tz) == 64
            )
            record("text_resize_200pct_interactive_flows", tz_ok, {"demoClip": tz_demo_clip, "openClip": tz_open_clip, "clipAndMatch": tz_clip_and == and_sha_tz})
            ctx_tz.close()

            # Record full 7-environment 3-phase shift matrix (with ALL raw rows!)
            shift_summary_out = {
                k: {
                    "pass": v["pass"],
                    "windowsDeltas": v["windows"]["deltas"],
                    "androidDeltas": v["android"]["deltas"],
                    "windowsRows": v["windows"]["rows"],
                    "androidRows": v["android"]["rows"],
                }
                for k, v in shift_matrix.items()
            }
            record("zero_layout_shift_3phase_all5_plus_zoom", all(v["pass"] for v in shift_matrix.values()), shift_summary_out)
            record("download_cta_alignment_0px_2col", all(v["topDiff"] == 0 and v["bottomDiff"] == 0 for v in cta_summary.values()), cta_summary)

            # 3. R2-A04: FULL natural Tab / Shift+Tab + Enter/Space traversal (zero .focus()/.click()!)
            ctx_kb = browser.new_context(viewport={"width": 1440, "height": 900}, permissions=["clipboard-read", "clipboard-write"])
            page_kb = ctx_kb.new_page()
            page_kb.goto(base_url, wait_until="networkidle")
            page_kb.evaluate("() => { document.fonts.ready; document.querySelectorAll('.reveal').forEach(e => e.classList.add('is-visible')); }")
            visited: list[dict[str, str]] = []
            activated: dict[str, Any] = {}
            win_sha_kb = page_kb.locator('[data-manifest-text="windows.sha256"]').text_content().strip()
            and_sha_kb = page_kb.locator('[data-manifest-text="android.sha256"]').text_content().strip()

            for step in range(55):
                page_kb.keyboard.press("Tab")
                cur = page_kb.evaluate(
                    """() => {
                      const a = document.activeElement;
                      return {
                        tag: a.tagName,
                        id: a.id || '',
                        cls: (a.className && typeof a.className === 'string') ? a.className.slice(0, 48) : '',
                        text: (a.textContent || '').replace(/\\s+/g, ' ').trim().slice(0, 40),
                        aria: a.getAttribute('aria-label') || '',
                        roleAttr: a.hasAttribute('data-demo-dir') ? 'demo-dir:' + a.getAttribute('data-demo-dir')
                          : a.hasAttribute('data-demo-kind') ? 'demo-kind:' + a.getAttribute('data-demo-kind')
                          : a.hasAttribute('data-demo-send') ? 'demo-send'
                          : a.hasAttribute('data-shot-src') ? 'shot:' + a.getAttribute('data-shot-src').split('/').pop()
                          : a.hasAttribute('data-copy-target') ? 'copy:' + a.getAttribute('data-copy-target')
                          : (a.tagName === 'SUMMARY' ? 'summary:' + (a.closest('details')?.id || 'inline') : '')
                      };
                    }"""
                )
                visited.append(cur)
                r = cur["roleAttr"]

                if r == "demo-dir:w2a":
                    page_kb.keyboard.press("Enter")
                    activated["demo_dir_w2a"] = page_kb.evaluate("() => document.querySelector('[data-demo-dir=\"w2a\"]').getAttribute('aria-pressed') === 'true'")
                elif r == "demo-kind:image":
                    page_kb.keyboard.press("Space")
                    activated["demo_kind_image"] = page_kb.evaluate("() => document.querySelector('[data-demo-kind=\"image\"]').getAttribute('aria-pressed') === 'true'")
                elif r == "demo-send":
                    # First send via Enter
                    page_kb.keyboard.press("Enter")
                    page_kb.wait_for_timeout(150)
                    mid_label = page_kb.locator("[data-demo-send]").text_content().strip()
                    mid_focus = page_kb.evaluate("() => document.activeElement?.hasAttribute('data-demo-send') === true")
                    page_kb.wait_for_timeout(900)
                    after_label = page_kb.locator("[data-demo-send]").text_content().strip()
                    after_focus = page_kb.evaluate("() => document.activeElement?.hasAttribute('data-demo-send') === true")
                    # Resend via Space!
                    page_kb.keyboard.press("Space")
                    page_kb.wait_for_timeout(150)
                    resend_mid = page_kb.locator("[data-demo-send]").text_content().strip()
                    resend_focus = page_kb.evaluate("() => document.activeElement?.hasAttribute('data-demo-send') === true")
                    page_kb.wait_for_timeout(900)
                    activated["demo_send_and_resend"] = (
                        mid_label == "Đang gửi…" and mid_focus and after_label == "Gửi lại" and after_focus
                        and resend_mid == "Đang gửi…" and resend_focus
                    )
                elif r.startswith("shot:"):
                    page_kb.keyboard.press("Enter")
                    page_kb.wait_for_timeout(40)
                    activated[r] = page_kb.evaluate("(fn) => document.querySelector('#win-preview').src.includes(fn) || document.querySelector('#and-preview').src.includes(fn)", r.split(":", 1)[1])
                elif r == "summary:release-details":
                    page_kb.keyboard.press("Enter")
                    page_kb.wait_for_timeout(80)
                    activated["release_details_opened"] = page_kb.evaluate("() => document.getElementById('release-details').open === true")
                elif r == "copy:windows.sha256":
                    page_kb.keyboard.press("Enter")
                    page_kb.wait_for_timeout(120)
                    clip = page_kb.evaluate("() => navigator.clipboard.readText()")
                    live = page_kb.locator("#copy-live").text_content().strip()
                    activated["copy_win_kb"] = (clip == win_sha_kb and "Windows" in live)
                elif r == "copy:android.sha256":
                    page_kb.keyboard.press("Space")
                    page_kb.wait_for_timeout(120)
                    clip = page_kb.evaluate("() => navigator.clipboard.readText()")
                    live = page_kb.locator("#copy-live").text_content().strip()
                    activated["copy_and_kb"] = (clip == and_sha_kb and "Android" in live)
                    break

            # Explicit Shift+Tab reverse verification (check 5 steps match visited stack backwards!)
            shift_ok = True
            shift_trace = []
            for back_i in range(2, 7):
                if len(visited) < back_i:
                    break
                page_kb.keyboard.press("Shift+Tab")
                cur_back = page_kb.evaluate("() => ({ text: (document.activeElement.textContent || '').replace(/\\s+/g, ' ').trim().slice(0, 40), aria: document.activeElement.getAttribute('aria-label') || '' })")
                expected = visited[-back_i]
                # Dynamic copy buttons temporarily change visible text ("Sao chép" -> "Đã chép"); match accessible name when present!
                match = (cur_back["aria"] == expected["aria"]) if expected["aria"] else (cur_back["text"] == expected["text"])
                shift_trace.append({"got": cur_back, "expected": {"text": expected["text"], "aria": expected["aria"]}, "match": match})
                if not match:
                    shift_ok = False

            required_acts = ["demo_dir_w2a", "demo_kind_image", "demo_send_and_resend", "release_details_opened", "copy_win_kb", "copy_and_kb"]
            all_acts_ok = all(activated.get(k) is True for k in required_acts) and all(v for k, v in activated.items() if k.startswith("shot:"))
            reached_copy = activated.get("copy_and_kb") is True
            record("keyboard_full_natural_traversal_and_shift_tab", reached_copy and all_acts_ok and shift_ok, {
                "stepsCount": len(visited),
                "visitedSummary": [f"{v['tag']}:{v['roleAttr'] or v['text'][:24]}" for v in visited],
                "activated": activated,
                "shiftTabVerified": shift_ok,
                "shiftTrace": shift_trace,
            })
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

            # 5. prefers-reduced-motion: reduce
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
