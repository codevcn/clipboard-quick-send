/*
 * 5-step interactive workflow visualizer powered by self-hosted Anime.js v5.1.0.
 *
 * Text flow (Văn bản):
 *   0. Hand sweeps to select URL -> Android floating context menu -> taps "Sao chép" -> "Đã sao chép"
 *   1. Hand taps prominent "Gửi đến máy tính" button on mobile wireframe
 *   2. URL packet glides over Wi-Fi bridge (dynamic rects, opacity-only chevron wave)
 *   3. Desktop receives URL into Clipboard slot ("Đã vào Clipboard")
 *   4. Pointer clicks paste box -> context menu (Ctrl+C disabled, Ctrl+V, Ctrl+Shift+V)
 *      -> pointer clicks "Dán" -> "Đã dán xong"
 *
 * Image flow (Hình ảnh):
 *   0. Hand taps "Chia sẻ" button on image card -> Share Sheet slides up inside phone wireframe
 *   1. Hand selects "Clipboard Quick Send" inside Share Sheet
 *   2. Image packet glides over Wi-Fi bridge
 *   3. Desktop receives image into Clipboard slot (unchanged visual)
 *   4. Pointer clicks paste box -> same context menu -> pointer clicks "Dán" -> "Đã dán xong"
 *
 * Strictly zero hardcoded color hexes (reads tokens.css) and honors prefers-reduced-motion: reduce.
 */

import { createTimeline, cubicBezier, set, spring, stagger } from "./vendor/anime.esm.min.js";

const SAMPLE_URL = "https://example.com/bai-viet";
const SAMPLE_URL_SHORT = "example.com/bai-viet";
const SAMPLE_IMAGE_TITLE = "anh-chup.jpg";
const SAMPLE_IMAGE_META = "Ảnh mẫu · khoảng 1,8 MB";

const FLOW_META = {
  text: [
    {
      label: "Chép trên điện thoại",
      icon: "clipboard-copy",
      hint: "Bước 1 / 5",
      bridge: "Cùng mạng Wi-Fi",
      bridgeActive: false,
      text: "Bôi đen đường dẫn trên điện thoại rồi nhấn Sao chép trong menu nổi.",
    },
    {
      label: "Nhấn nút Gửi",
      icon: "hand",
      hint: "Bước 2 / 5",
      bridge: "Cùng mạng Wi-Fi",
      bridgeActive: false,
      text: "Mở ứng dụng trên điện thoại và nhấn nút Gửi đến máy tính.",
    },
    {
      label: "Truyền sang máy tính",
      icon: "wifi",
      hint: "Bước 3 / 5",
      bridge: "Đang truyền qua Wi-Fi…",
      bridgeActive: true,
      text: "Dữ liệu truyền thẳng qua mạng Wi-Fi nội bộ tới máy tính — không qua máy chủ trung gian.",
    },
    {
      label: "Đưa vào Clipboard",
      icon: "clipboard-paste",
      hint: "Bước 4 / 5",
      bridge: "Đã tới máy tính",
      bridgeActive: true,
      text: "Ứng dụng trên máy tính nhận dữ liệu và đưa sẵn vào Clipboard.",
    },
    {
      label: "Dán trên máy tính",
      icon: "pointer",
      hint: "Hoàn tất",
      bridge: "Đã tới máy tính",
      bridgeActive: true,
      text: "Trên máy tính, bạn nhấn tổ hợp phím Ctrl+V để dán nội dung.",
    },
  ],
  image: [
    {
      label: "Nhấn nút Chia sẻ",
      icon: "share-2",
      hint: "Bước 1 / 5",
      bridge: "Cùng mạng Wi-Fi",
      bridgeActive: false,
      text: "Mở ảnh trên điện thoại rồi nhấn nút Chia sẻ để bật bảng chọn ứng dụng.",
    },
    {
      label: "Chọn ứng dụng",
      icon: "hand",
      hint: "Bước 2 / 5",
      bridge: "Cùng mạng Wi-Fi",
      bridgeActive: false,
      text: "Trong bảng chia sẻ (Share Sheet), chạm vào Clipboard Quick Send.",
    },
    {
      label: "Truyền sang máy tính",
      icon: "wifi",
      hint: "Bước 3 / 5",
      bridge: "Đang truyền qua Wi-Fi…",
      bridgeActive: true,
      text: "Hình ảnh truyền thẳng qua mạng Wi-Fi nội bộ tới máy tính.",
    },
    {
      label: "Đưa vào Clipboard",
      icon: "clipboard-paste",
      hint: "Bước 4 / 5",
      bridge: "Đã tới máy tính",
      bridgeActive: true,
      text: "Trên máy tính, bạn nhấn tổ hợp phím Ctrl+V để dán nội dung.",
    },
    {
      label: "Dán trên máy tính",
      icon: "pointer",
      hint: "Hoàn tất",
      bridge: "Đã tới máy tính",
      bridgeActive: true,
      text: "Nhấp chuột phải chọn Dán (Ctrl+V) để dán ảnh vào ô bất kỳ trên máy tính.",
    },
  ],
};

const SVG_NS = "http://www.w3.org/2000/svg";

function readToken(name, fallback) {
  const val = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
  return val || fallback;
}

function makeSvg(viewBox, strokeWidth = "2") {
  const svg = document.createElementNS(SVG_NS, "svg");
  svg.setAttribute("viewBox", viewBox);
  svg.setAttribute("fill", "none");
  svg.setAttribute("aria-hidden", "true");
  svg.dataset.sw = strokeWidth;
  return svg;
}

function addStrokePath(parent, d, strokeWidth = "2") {
  const p = document.createElementNS(SVG_NS, "path");
  p.setAttribute("fill", "none");
  p.setAttribute("stroke", "currentColor");
  p.setAttribute("stroke-linecap", "round");
  p.setAttribute("stroke-linejoin", "round");
  p.setAttribute("stroke-width", strokeWidth);
  p.setAttribute("d", d);
  parent.append(p);
  return p;
}

function createIconSvg(name) {
  const svg = makeSvg("0 0 24 24");
  const g = document.createElementNS(SVG_NS, "g");
  g.setAttribute("fill", "none");
  g.setAttribute("stroke", "currentColor");
  g.setAttribute("stroke-linecap", "round");
  g.setAttribute("stroke-linejoin", "round");
  g.setAttribute("stroke-width", name === "pointer" ? "1.44" : "2");

  if (name === "clipboard-copy") {
    addStrokePath(g, "m15 11l-3 3l3 3m1-13h2a2 2 0 0 1 2 2v4m0 4h-8");
    addStrokePath(g, "M8 4H6a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-2");
    const rect = document.createElementNS(SVG_NS, "rect");
    rect.setAttribute("width", "8");
    rect.setAttribute("height", "4");
    rect.setAttribute("x", "8");
    rect.setAttribute("y", "2");
    rect.setAttribute("rx", "1");
    g.append(rect);
  } else if (name === "clipboard-paste") {
    addStrokePath(g, "M12 14h8M16 4h2a2 2 0 0 1 2 2v2.37M17 17l3-3l-3-3");
    addStrokePath(g, "M8 4H6a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-.37");
    const rect = document.createElementNS(SVG_NS, "rect");
    rect.setAttribute("width", "8");
    rect.setAttribute("height", "4");
    rect.setAttribute("x", "8");
    rect.setAttribute("y", "2");
    rect.setAttribute("rx", "1");
    g.append(rect);
  } else if (name === "share-2") {
    for (const [cx, cy] of [[18, 5], [6, 12], [18, 19]]) {
      const c = document.createElementNS(SVG_NS, "circle");
      c.setAttribute("cx", String(cx));
      c.setAttribute("cy", String(cy));
      c.setAttribute("r", "3");
      g.append(c);
    }
    addStrokePath(g, "m8.59 13.51l6.83 3.98m-.01-10.98l-6.82 3.98");
  } else if (name === "hand") {
    addStrokePath(
      g,
      "M20 16V9.5c0-.828-.641-1.5-1.48-1.5C18 8 17 8.3 17 9.5M8 14V5.52M20 16c0 4-3.134 6-7 6s-5.196-1-8.196-6l-1.571-2.605c-.536-.868-.107-1.994.881-2.314a1.66 1.66 0 0 1 1.818.552L8 14.033"
    );
    addStrokePath(
      g,
      "M14 11V7.5A1.5 1.5 0 0 1 15.5 6v0A1.5 1.5 0 0 1 17 7.5V11m-6 0V6.5A1.5 1.5 0 0 1 12.5 5v0A1.5 1.5 0 0 1 14 6.5V11m-6 0V2.5A1.5 1.5 0 0 1 9.5 1v0A1.5 1.5 0 0 1 11 2.5V11"
    );
  } else if (name === "wifi") {
    addStrokePath(g, "M12 20h.01M2 8.82a15 15 0 0 1 20 0M5 12.859a10 10 0 0 1 14 0m-10.5 3.57a5 5 0 0 1 7 0");
  } else if (name === "pointer") {
    addStrokePath(
      g,
      "M5.05 3.04q.14 7.66.11 15.33q1.77-2.02 3.83-3.75q1.07 2.99 2.55 5.8q1.26-.43 2.55-.78q-1.2-2.87-2.46-5.71q2.41-.04 4.81.17Q11.05 8.26 5.05 3.04q.02.66.01 1.31",
      "1.44"
    );
  } else if (name === "file-text") {
    addStrokePath(g, "M6 22a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h8a2.4 2.4 0 0 1 1.704.706l3.588 3.588A2.4 2.4 0 0 1 20 8v12a2 2 0 0 1-2 2z");
    addStrokePath(g, "M14 2v5a1 1 0 0 0 1 1h5M10 9H8m8 4H8m8 4H8");
  } else if (name === "rotate-ccw") {
    addStrokePath(g, "M3 12a9 9 0 1 0 9-9a9.75 9.75 0 0 0-6.74 2.74L3 8");
    addStrokePath(g, "M3 3v5h5");
  } else {
    addStrokePath(g, "M5 5a2 2 0 0 1 3.008-1.728l11.997 6.998a2 2 0 0 1 .003 3.458l-12 7A2 2 0 0 1 5 19z");
  }

  svg.append(g);
  return svg;
}

function createSamplePhotoSvg(size = 48) {
  const svg = document.createElementNS(SVG_NS, "svg");
  svg.setAttribute("viewBox", "0 0 72 72");
  svg.setAttribute("width", String(size));
  svg.setAttribute("height", String(size));
  svg.setAttribute("aria-hidden", "true");

  const sky = document.createElementNS(SVG_NS, "rect");
  sky.setAttribute("width", "72");
  sky.setAttribute("height", "72");
  sky.setAttribute("fill", readToken("--color-brand-soft", "currentColor"));

  const disc = document.createElementNS(SVG_NS, "circle");
  disc.setAttribute("cx", "50");
  disc.setAttribute("cy", "22");
  disc.setAttribute("r", "9");
  disc.setAttribute("fill", readToken("--color-brand-on-dark", "currentColor"));

  const hillBack = document.createElementNS(SVG_NS, "path");
  hillBack.setAttribute("d", "M0 52 L22 32 L44 48 L58 38 L72 52 L72 72 L0 72 Z");
  hillBack.setAttribute("fill", readToken("--color-brand", "currentColor"));

  const hillFront = document.createElementNS(SVG_NS, "path");
  hillFront.setAttribute("d", "M0 60 L18 46 L40 60 L72 48 L72 72 L0 72 Z");
  hillFront.setAttribute("fill", readToken("--color-ink-surface", "currentColor"));

  svg.append(sky, disc, hillBack, hillFront);
  return svg;
}

function renderPhotoCard(container, compact = false, includeShareBtn = false) {
  container.replaceChildren();
  const card = document.createElement("div");
  card.className = "demo-photo-card";

  const art = document.createElement("div");
  art.className = "demo-photo-art";
  art.append(createSamplePhotoSvg(compact ? 36 : 48));

  const meta = document.createElement("div");
  meta.className = "demo-photo-meta";
  const strong = document.createElement("strong");
  strong.textContent = SAMPLE_IMAGE_TITLE;
  meta.append(strong);
  if (!compact) {
    const span = document.createElement("span");
    span.textContent = SAMPLE_IMAGE_META;
    meta.append(span);
  }

  card.append(art, meta);

  if (includeShareBtn) {
    const shareBtn = document.createElement("span");
    shareBtn.className = "flow-share-btn";
    shareBtn.setAttribute("data-flow-share-btn", "");
    shareBtn.setAttribute("aria-hidden", "true");
    const label = document.createElement("span");
    label.textContent = "Chia sẻ";
    shareBtn.append(createIconSvg("share-2"), label);
    card.append(shareBtn);
  }

  container.append(card);
}

function renderUrlSource(container) {
  container.replaceChildren();
  const wrap = document.createElement("span");
  wrap.className = "flow-url-text";
  wrap.setAttribute("data-flow-url-text", "");

  const hl = document.createElement("span");
  hl.className = "flow-url-highlight";
  hl.setAttribute("data-flow-url-highlight", "");
  hl.setAttribute("aria-hidden", "true");

  const label = document.createElement("span");
  label.className = "flow-url-label";
  label.textContent = SAMPLE_URL;

  wrap.append(hl, label);
  container.append(wrap);
}

function renderEmptySlot(container, text) {
  container.replaceChildren();
  const span = document.createElement("span");
  span.className = "wf-clip-empty";
  span.textContent = text;
  container.append(span);
}

function renderPlaceholder(container, text) {
  container.replaceChildren();
  const span = document.createElement("span");
  span.className = "flow-paste-placeholder";
  span.textContent = text;
  container.append(span);
}

function clamp(val, min, max) {
  return Math.max(min, Math.min(max, val));
}

export function initFlowDemo() {
  const root = document.querySelector("[data-flow-demo]");
  if (!root) return;

  const stage = root.querySelector("[data-flow-stage]");
  const packet = root.querySelector("[data-flow-packet]");
  const packetIcon = root.querySelector("[data-flow-packet-icon]");
  const packetText = root.querySelector("[data-flow-packet-text]");
  const hand = root.querySelector("[data-flow-hand]");
  const pointer = root.querySelector("[data-flow-pointer]");
  const ripple = root.querySelector("[data-flow-ripple]");

  const mobileMenu = root.querySelector("[data-flow-mobile-menu]");
  const mobileCopyItem = root.querySelector("[data-flow-mobile-copy-item]");
  const contextMenu = root.querySelector("[data-flow-context-menu]");
  const ctxPasteItem = root.querySelector("[data-flow-ctx-paste]");

  const sourceCard = root.querySelector("[data-flow-source]");
  const sourceBody = root.querySelector("[data-flow-source-body]");
  const copyChip = root.querySelector("[data-flow-copy-chip]");

  const mobileClip = root.querySelector("[data-flow-mobile-clip]");
  const mobileClipBody = root.querySelector("[data-flow-mobile-clip-body]");
  const mobileSubmit = root.querySelector("[data-flow-mobile-submit]");
  const shareSheet = root.querySelector("[data-flow-share-sheet]");
  const shareCqs = root.querySelector("[data-flow-share-cqs]");

  const bridgeBadge = root.querySelector("[data-flow-bridge-badge]");
  const bridgeLabel = root.querySelector("[data-flow-bridge-label]");
  const bridgeTrack = root.querySelector("[data-flow-bridge-track]");
  const chevrons = [...root.querySelectorAll("[data-flow-chevrons] .flow-chevron")];

  const desktopClip = root.querySelector("[data-flow-desktop-clip]");
  const desktopClipBody = root.querySelector("[data-flow-desktop-clip-body]");
  const recvChip = root.querySelector("[data-flow-recv-chip]");

  const pasteTarget = root.querySelector("[data-flow-paste-target]");
  const pasteBody = root.querySelector("[data-flow-paste-body]");
  const pasteChip = root.querySelector("[data-flow-paste-chip]");
  const keycap = root.querySelector("[data-flow-keycap]");

  const progressBar = root.querySelector("[data-flow-progress]");
  const stepBtns = [...root.querySelectorAll("[data-flow-step]")];
  const kindBtns = [...root.querySelectorAll("[data-flow-kind]")];
  const playBtn = root.querySelector("[data-flow-play]");
  const playLabel = root.querySelector("[data-flow-play-label]");
  const resultEl = root.querySelector("[data-flow-result]");
  const hintEl = root.querySelector("[data-flow-step-hint]");

  let kind = "text";
  let currentStep = -1;
  let activeTimeline = null;
  let isPlaying = false;
  let hasAutoPlayed = false;
  let resizeTimer = null;

  const easeOut = cubicBezier(0.22, 1, 0.36, 1);
  const easeTransfer = cubicBezier(0.32, 0.04, 0.16, 1);
  const tapSpring = spring({ bounce: 0.32, duration: 420 });

  function runMiniTimeline(tl) {
    activeTimeline = tl;
    return tl;
  }

  function isReducedMotion() {
    return window.matchMedia("(prefers-reduced-motion: reduce)").matches;
  }

  function getStepMeta() {
    return FLOW_META[kind];
  }

  function updateStepperLabels() {
    const meta = getStepMeta();
    stepBtns.forEach((btn, i) => {
      const item = meta[i];
      if (!item) return;
      const oldSvg = btn.querySelector("svg");
      if (oldSvg) oldSvg.replaceWith(createIconSvg(item.icon));
      const span = btn.querySelector("span");
      if (span) span.textContent = item.label;
    });
  }

  function updatePlayButton(state) {
    if (!playBtn || !playLabel) return;
    const oldSvg = playBtn.querySelector("svg");
    const newSvg = createIconSvg(state === "done" ? "rotate-ccw" : "play");
    newSvg.setAttribute("data-flow-play-icon", "");
    if (oldSvg) oldSvg.replaceWith(newSvg);
    if (state === "playing") {
      playLabel.textContent = "Đang chạy…";
      playBtn.setAttribute("aria-busy", "true");
    } else if (state === "done") {
      playLabel.textContent = "Chạy lại";
      playBtn.removeAttribute("aria-busy");
    } else {
      playLabel.textContent = "Chạy mô phỏng";
      playBtn.removeAttribute("aria-busy");
    }
  }

  function stopTimeline() {
    if (activeTimeline) {
      activeTimeline.cancel();
      activeTimeline = null;
    }
    isPlaying = false;
  }

  function populatePayloadContainers() {
    if (kind === "text") {
      renderUrlSource(sourceBody);
      packetIcon.replaceChildren(createIconSvg("file-text"));
      packetText.textContent = SAMPLE_URL_SHORT;
    } else {
      renderPhotoCard(sourceBody, false, true);
      packetIcon.replaceChildren(createSamplePhotoSvg(18));
      packetText.textContent = SAMPLE_IMAGE_TITLE;
    }
  }

  function fillSlot(container, compact) {
    if (kind === "text") {
      container.textContent = SAMPLE_URL;
    } else {
      renderPhotoCard(container, compact, false);
    }
  }

  function setStepUI(stepIdx) {
    currentStep = stepIdx;
    const meta = getStepMeta()[stepIdx];
    stepBtns.forEach((btn, i) => {
      btn.setAttribute("aria-pressed", String(i === stepIdx));
      btn.classList.toggle("is-done", i < stepIdx);
    });
    if (meta) {
      bridgeLabel.textContent = meta.bridge;
      bridgeBadge.classList.toggle("is-active", meta.bridgeActive);
      resultEl.textContent = meta.text;
      hintEl.textContent = meta.hint;
    }
  }

  function getPointInStage(el, anchorX = 0.5, anchorY = 0.5) {
    const sr = stage.getBoundingClientRect();
    const er = el.getBoundingClientRect();
    return {
      x: er.left - sr.left + er.width * anchorX,
      y: er.top - sr.top + er.height * anchorY,
    };
  }

  function offsetForCenter(el, point) {
    return {
      x: point.x - el.offsetWidth / 2,
      y: point.y - el.offsetHeight / 2,
    };
  }

  function offsetForPointerTip(point) {
    return {
      x: point.x - pointer.offsetWidth * 0.21,
      y: point.y - pointer.offsetHeight * 0.13,
    };
  }

  function placeMobileMenuPos() {
    const sr = stage.getBoundingClientRect();
    const cardRect = sourceCard.getBoundingClientRect();
    const mw = mobileMenu.offsetWidth || 168;
    const mh = mobileMenu.offsetHeight || 32;
    const idealX = cardRect.left - sr.left + cardRect.width / 2 - mw / 2;
    const idealY = cardRect.top - sr.top - mh - 6;
    const x = clamp(idealX, 8, Math.max(8, stage.clientWidth - mw - 8));
    const y = clamp(idealY, 6, Math.max(6, stage.clientHeight - mh - 8));
    return { x, y, w: mw, h: mh };
  }

  function placeContextMenuPos() {
    const sr = stage.getBoundingClientRect();
    const pbRect = pasteBody.getBoundingClientRect();
    const cw = contextMenu.offsetWidth || 280;
    const ch = contextMenu.offsetHeight || 110;
    const idealX = pbRect.left - sr.left + pbRect.width * 0.24;
    const x = clamp(idealX, 8, Math.max(8, stage.clientWidth - cw - 8));
    // Open upward above pasteBody when there isn't enough space below inside stage
    const belowY = pbRect.top - sr.top + pbRect.height * 0.55;
    const aboveY = pbRect.top - sr.top - ch - 6;
    const y = belowY + ch + 8 <= stage.clientHeight ? belowY : clamp(aboveY, 8, Math.max(8, stage.clientHeight - ch - 8));
    return { x, y, w: cw, h: ch };
  }

  function computePoints() {
    const urlEl = sourceBody.querySelector("[data-flow-url-text]") || sourceBody;
    const shareBtnEl = sourceBody.querySelector("[data-flow-share-btn]") || sourceBody;
    return {
      urlStart: getPointInStage(urlEl, 0.08, 0.85),
      urlEnd: getPointInStage(urlEl, 0.92, 0.85),
      shareBtn: getPointInStage(shareBtnEl, 0.88, 0.92),
      shareCqs: getPointInStage(shareCqs, 0.86, 0.92),
      mobileBtn: getPointInStage(mobileSubmit, 0.9, 0.98),
      mobileBtnCenter: getPointInStage(mobileSubmit, 0.5, 0.5),
      bridge: getPointInStage(bridgeTrack, 0.5, 0.5),
      desktopClip: getPointInStage(desktopClip, 0.5, 0.52),
      pasteClick: getPointInStage(pasteBody, 0.56, 0.62),
      pasteIdle: getPointInStage(pasteBody, 0.86, 0.64),
    };
  }

  function getMobileCopyPoint(menuPos) {
    const cw = mobileCopyItem.offsetWidth || 64;
    const ch = mobileCopyItem.offsetHeight || 24;
    return { x: menuPos.x + cw * 0.55, y: menuPos.y + ch * 0.65 };
  }

  function getContextPastePoint(menuPos) {
    // Second row ("Dán") inside 3-row context menu (~42% vertical center)
    return { x: menuPos.x + menuPos.w * 0.28, y: menuPos.y + menuPos.h * 0.48 };
  }

  function resetFxVisibility() {
    const urlHighlight = sourceBody.querySelector("[data-flow-url-highlight]");
    const shareBtn = sourceBody.querySelector("[data-flow-share-btn]");

    set(hand, { opacity: 0, scale: 0.92 });
    set(pointer, { opacity: 0, scale: 0.92 });
    set(packet, { opacity: 0, scale: 0.9 });
    set(ripple, { opacity: 0, scale: 0.3 });
    set(mobileMenu, { opacity: 0, scale: 0.9 });
    set(contextMenu, { opacity: 0, scale: 0.94 });
    set(shareSheet, { opacity: 0, translateY: 22 });
    set(copyChip, { opacity: 0, scale: 0.85 });
    set(recvChip, { opacity: 0, scale: 0.85 });
    set(pasteChip, { opacity: 0, scale: 0.85 });
    set(keycap, { scale: 1 });
    set(mobileSubmit, { translateY: 0, scale: 1 });
    set([mobileClip, desktopClip], { scale: 1 });
    set([mobileClipBody, desktopClipBody, pasteBody], { opacity: 1, translateY: 0 });
    set(chevrons, { opacity: 0.4 });
    if (urlHighlight) set(urlHighlight, { scaleX: 0 });
    if (shareBtn) shareBtn.classList.remove("is-active");
    mobileCopyItem.classList.remove("is-active");
    ctxPasteItem.classList.remove("is-active");
    shareCqs.classList.remove("is-active");
    mobileSubmit.classList.remove("is-pressed");
    sourceCard.classList.remove("is-active");
    mobileClip.classList.remove("is-filled");
    desktopClip.classList.remove("is-filled");
    pasteTarget.classList.remove("is-active");
    bridgeBadge.classList.remove("is-active");
    bridgeLabel.textContent = "Cùng mạng Wi-Fi";
  }

  function applyStaticState(stepIdx) {
    populatePayloadContainers();
    updateStepperLabels();
    resetFxVisibility();

    renderEmptySlot(mobileClipBody, "Chưa có nội dung mới");
    renderEmptySlot(desktopClipBody, "Đang chờ dữ liệu…");
    renderPlaceholder(pasteBody, "Nhấp phải hoặc nhấn Ctrl+V để dán…");

    const pts = computePoints();
    const urlHighlight = sourceBody.querySelector("[data-flow-url-highlight]");
    const shareBtn = sourceBody.querySelector("[data-flow-share-btn]");

    if (kind === "text") {
      if (stepIdx >= 0) {
        if (urlHighlight) set(urlHighlight, { scaleX: 1 });
        sourceCard.classList.add("is-active");
        set(copyChip, { opacity: 1, scale: 1 });
        mobileClip.classList.add("is-filled");
        fillSlot(mobileClipBody, true);
      }
      if (stepIdx === 0) {
        const mPos = placeMobileMenuPos();
        set(mobileMenu, { translateX: mPos.x, translateY: mPos.y, opacity: 1, scale: 1 });
        mobileCopyItem.classList.add("is-active");
        const hPos = offsetForCenter(hand, getMobileCopyPoint(mPos));
        set(hand, { translateX: hPos.x, translateY: hPos.y, opacity: 1, scale: 1 });
      }
      if (stepIdx === 1) {
        const hPos = offsetForCenter(hand, pts.mobileBtn);
        set(hand, { translateX: hPos.x, translateY: hPos.y, opacity: 1, scale: 0.94 });
        set(mobileSubmit, { translateY: 2, scale: 0.96 });
        mobileSubmit.classList.add("is-pressed");
      }
    } else {
      if (stepIdx === 0) {
        if (shareBtn) shareBtn.classList.add("is-active");
        sourceCard.classList.add("is-active");
        set(shareSheet, { opacity: 1, translateY: 0 });
        const hPos = offsetForCenter(hand, pts.shareBtn);
        set(hand, { translateX: hPos.x, translateY: hPos.y, opacity: 1, scale: 1 });
      }
      if (stepIdx === 1) {
        sourceCard.classList.add("is-active");
        set(shareSheet, { opacity: 1, translateY: 0 });
        shareCqs.classList.add("is-active");
        const hPos = offsetForCenter(hand, pts.shareCqs);
        set(hand, { translateX: hPos.x, translateY: hPos.y, opacity: 1, scale: 0.94 });
      }
      if (stepIdx >= 2) {
        sourceCard.classList.add("is-active");
        set(copyChip, { opacity: 1, scale: 1 });
        mobileClip.classList.add("is-filled");
        fillSlot(mobileClipBody, true);
      }
    }

    if (stepIdx === 2) {
      const pPos = offsetForCenter(packet, pts.bridge);
      set(packet, { translateX: pPos.x, translateY: pPos.y, opacity: 1, scale: 1 });
      set(chevrons, { opacity: 1 });
    }

    if (stepIdx >= 3) {
      desktopClip.classList.add("is-filled");
      fillSlot(desktopClipBody, true);
      set(recvChip, { opacity: 1, scale: 1 });
      set(chevrons, { opacity: 0.85 });
    }

    if (stepIdx >= 4) {
      pasteTarget.classList.add("is-active");
      fillSlot(pasteBody, false);
      set(pasteChip, { opacity: 1, scale: 1 });
      const ptrPos = offsetForPointerTip(pts.pasteIdle);
      set(pointer, { translateX: ptrPos.x, translateY: ptrPos.y, opacity: 1, scale: 1 });
    }

    set(progressBar, { scaleX: (stepIdx + 1) / getStepMeta().length });
    setStepUI(stepIdx);
    updatePlayButton(stepIdx === getStepMeta().length - 1 ? "done" : "idle");
  }

  function scheduleDesktopPastePhase(tl, startT, pts) {
    const cPos = placeContextMenuPos();
    const ctxPastePt = getContextPastePoint(cPos);
    const ptrStart = offsetForPointerTip({ x: pts.pasteClick.x + 56, y: pts.pasteClick.y + 38 });
    const ptrClick = offsetForPointerTip(pts.pasteClick);
    const ptrMenu = offsetForPointerTip(ctxPastePt);
    const ptrDone = offsetForPointerTip(pts.pasteIdle);
    const rClick = offsetForCenter(ripple, pts.pasteClick);
    const rMenu = offsetForCenter(ripple, ctxPastePt);

    tl.call(() => setStepUI(4), startT);
    tl.set(pointer, { translateX: ptrStart.x, translateY: ptrStart.y, opacity: 0, scale: 0.92 }, startT);
    tl.add(pointer, { translateX: ptrClick.x, translateY: ptrClick.y, opacity: 1, scale: 1, duration: 380 }, startT);
    // Click inside paste box -> open context menu
    tl.add(pointer, { scale: 0.82, duration: 95 }, startT + 410);
    tl.set(ripple, { translateX: rClick.x, translateY: rClick.y, scale: 0.3, opacity: 0.8 }, startT + 430);
    tl.add(ripple, { scale: 1.75, opacity: 0, duration: 400 }, startT + 430);
    tl.add(pointer, { scale: 1, duration: 200, ease: tapSpring }, startT + 505);
    tl.set(contextMenu, { translateX: cPos.x, translateY: cPos.y, scale: 0.92, opacity: 0 }, startT + 490);
    tl.add(contextMenu, { opacity: 1, scale: 1, duration: 260, ease: tapSpring }, startT + 490);
    // Pointer moves onto "Dán" (Ctrl+V) -> highlights -> clicks
    tl.add(pointer, { translateX: ptrMenu.x, translateY: ptrMenu.y, duration: 360 }, startT + 800);
    tl.call(() => ctxPasteItem.classList.add("is-active"), startT + 1140);
    tl.add(pointer, { scale: 0.82, duration: 95 }, startT + 1220);
    tl.set(ripple, { translateX: rMenu.x, translateY: rMenu.y, scale: 0.3, opacity: 0.8 }, startT + 1240);
    tl.add(ripple, { scale: 1.65, opacity: 0, duration: 360 }, startT + 1240);
    tl.add(pointer, { scale: 1, duration: 220, ease: tapSpring }, startT + 1315);
    tl.add(keycap, { scale: [1, 0.9, 1.08, 1], duration: 380, ease: tapSpring }, startT + 1260);
    // Close context menu -> paste content -> show "Đã dán xong"
    tl.add(contextMenu, { opacity: 0, scale: 0.95, duration: 200 }, startT + 1440);
    tl.call(() => {
      ctxPasteItem.classList.remove("is-active");
      pasteTarget.classList.add("is-active");
      fillSlot(pasteBody, false);
    }, startT + 1480);
    tl.add(pointer, { translateX: ptrDone.x, translateY: ptrDone.y, duration: 300 }, startT + 1500);
    tl.add(pasteBody, { opacity: [0.2, 1], translateY: [6, 0], duration: 300 }, startT + 1490);
    tl.add(pasteChip, { opacity: [0, 1], scale: [0.75, 1], duration: 360, ease: tapSpring }, startT + 1560);
    tl.add(progressBar, { scaleX: 1, duration: 420 }, startT + 1200);
    return startT + 1980;
  }

  function playFrom(startStep = 0) {
    stopTimeline();
    populatePayloadContainers();
    updateStepperLabels();
    resetFxVisibility();

    if (isReducedMotion()) {
      applyStaticState(getStepMeta().length - 1);
      return;
    }

    const pts = computePoints();
    const urlHighlight = sourceBody.querySelector("[data-flow-url-highlight]");
    const shareBtn = sourceBody.querySelector("[data-flow-share-btn]");
    const mPos = placeMobileMenuPos();
    const hCopyMenu = offsetForCenter(hand, getMobileCopyPoint(mPos));
    const hUrlStart = offsetForCenter(hand, pts.urlStart);
    const hUrlEnd = offsetForCenter(hand, pts.urlEnd);
    const hShareBtn = offsetForCenter(hand, pts.shareBtn);
    const hShareCqs = offsetForCenter(hand, pts.shareCqs);
    const hBtn = offsetForCenter(hand, pts.mobileBtn);
    const rCopy = offsetForCenter(ripple, getMobileCopyPoint(mPos));
    const rShareBtn = offsetForCenter(ripple, pts.shareBtn);
    const rShareCqs = offsetForCenter(ripple, pts.shareCqs);
    const rBtn = offsetForCenter(ripple, pts.mobileBtn);

    const pStart = offsetForCenter(
      packet,
      kind === "image" ? pts.shareCqs : pts.mobileBtnCenter
    );
    const pMid = offsetForCenter(packet, pts.bridge);
    const pEnd = offsetForCenter(packet, pts.desktopClip);

    renderEmptySlot(desktopClipBody, "Đang chờ dữ liệu…");
    renderPlaceholder(pasteBody, "Nhấp phải hoặc nhấn Ctrl+V để dán…");

    if (startStep === 0) {
      renderEmptySlot(mobileClipBody, "Chưa có nội dung mới");
      set(progressBar, { scaleX: 0 });
    } else if (kind === "text") {
      if (urlHighlight) set(urlHighlight, { scaleX: 1 });
      sourceCard.classList.add("is-active");
      set(copyChip, { opacity: 1, scale: 1 });
      mobileClip.classList.add("is-filled");
      fillSlot(mobileClipBody, true);
      set(progressBar, { scaleX: 0.2 });
    } else {
      sourceCard.classList.add("is-active");
      if (shareBtn) shareBtn.classList.add("is-active");
      set(shareSheet, { opacity: 1, translateY: 0 });
      set(progressBar, { scaleX: 0.2 });
    }

    isPlaying = true;
    updatePlayButton("playing");

    const tl = createTimeline({
      defaults: { ease: easeOut },
      onComplete: () => {
        activeTimeline = null;
        isPlaying = false;
        updatePlayButton("done");
      },
    });
    activeTimeline = tl;

    let t = 0;

    if (kind === "text") {
      // Step 0: Select URL -> floating menu -> tap "Sao chép" -> "Đã sao chép"
      if (startStep <= 0) {
        tl.call(() => setStepUI(0), t);
        tl.set(hand, { translateX: hUrlStart.x, translateY: hUrlStart.y + 22, opacity: 0, scale: 0.9 }, t);
        tl.add(hand, { translateX: hUrlStart.x, translateY: hUrlStart.y, opacity: 1, scale: 1, duration: 280 }, t);
        // Drag hand across URL while highlighting text
        tl.add(hand, { translateX: hUrlEnd.x, translateY: hUrlEnd.y, duration: 540 }, t + 300);
        if (urlHighlight) {
          tl.add(urlHighlight, { scaleX: [0, 1], duration: 540 }, t + 300);
        }
        // Android text context menu pops up
        tl.set(mobileMenu, { translateX: mPos.x, translateY: mPos.y + 8, opacity: 0, scale: 0.88 }, t + 860);
        tl.add(mobileMenu, { translateY: mPos.y, opacity: 1, scale: 1, duration: 240, ease: tapSpring }, t + 860);
        // Move hand to "Sao chép" & tap
        tl.add(hand, { translateX: hCopyMenu.x, translateY: hCopyMenu.y, duration: 300 }, t + 1060);
        tl.call(() => mobileCopyItem.classList.add("is-active"), t + 1340);
        tl.add(hand, { scale: 0.84, duration: 95 }, t + 1370);
        tl.set(ripple, { translateX: rCopy.x, translateY: rCopy.y, scale: 0.3, opacity: 0.8 }, t + 1390);
        tl.add(ripple, { scale: 1.65, opacity: 0, duration: 360 }, t + 1390);
        tl.add(hand, { scale: 1, duration: 200, ease: tapSpring }, t + 1465);
        tl.add(mobileMenu, { opacity: 0, scale: 0.9, duration: 180 }, t + 1560);
        tl.call(() => {
          mobileCopyItem.classList.remove("is-active");
          sourceCard.classList.add("is-active");
          mobileClip.classList.add("is-filled");
          fillSlot(mobileClipBody, true);
        }, t + 1580);
        tl.add(copyChip, { opacity: [0, 1], scale: [0.75, 1], duration: 340, ease: tapSpring }, t + 1590);
        tl.add(mobileClipBody, { opacity: [0.2, 1], translateY: [6, 0], duration: 280 }, t + 1600);
        tl.add(progressBar, { scaleX: 0.2, duration: 600 }, t + 200);
        t += 1960;
      }

      // Step 1: Move hand down & tap prominent mobile Submit button
      tl.call(() => setStepUI(1), t);
      if (startStep > 0) {
        tl.set(hand, { translateX: hCopyMenu.x, translateY: hCopyMenu.y, opacity: 1, scale: 1 }, t);
      }
      tl.add(hand, { translateX: hBtn.x, translateY: hBtn.y, duration: 420 }, t);
      tl.add(hand, { scale: 0.82, duration: 110 }, t + 450);
      tl.call(() => mobileSubmit.classList.add("is-pressed"), t + 460);
      tl.add(mobileSubmit, { translateY: 3, scale: 0.94, duration: 110 }, t + 460);
      tl.set(ripple, { translateX: rBtn.x, translateY: rBtn.y, scale: 0.35, opacity: 0.9 }, t + 470);
      tl.add(ripple, { scale: 2.25, opacity: 0, duration: 480 }, t + 470);
      tl.call(() => mobileSubmit.classList.remove("is-pressed"), t + 600);
      tl.add(mobileSubmit, { translateY: 0, scale: 1, duration: 360, ease: tapSpring }, t + 600);
      tl.add(hand, { scale: 1, duration: 220 }, t + 600);
      tl.add(progressBar, { scaleX: 0.4, duration: 460 }, t + 140);
      t += 980;
    } else {
      // Image flow Step 0: Hand taps "Chia sẻ" -> Share Sheet slides up
      if (startStep <= 0) {
        tl.call(() => setStepUI(0), t);
        tl.set(hand, { translateX: hShareBtn.x + 28, translateY: hShareBtn.y + 24, opacity: 0, scale: 0.9 }, t);
        tl.add(hand, { translateX: hShareBtn.x, translateY: hShareBtn.y, opacity: 1, scale: 1, duration: 360 }, t);
        tl.add(hand, { scale: 0.84, duration: 100 }, t + 400);
        tl.call(() => {
          if (shareBtn) shareBtn.classList.add("is-active");
          sourceCard.classList.add("is-active");
        }, t + 420);
        tl.set(ripple, { translateX: rShareBtn.x, translateY: rShareBtn.y, scale: 0.3, opacity: 0.85 }, t + 430);
        tl.add(ripple, { scale: 1.75, opacity: 0, duration: 420 }, t + 430);
        tl.add(hand, { scale: 1, duration: 220, ease: tapSpring }, t + 500);
        tl.add(shareSheet, { opacity: [0, 1], translateY: [28, 0], duration: 380, ease: tapSpring }, t + 520);
        tl.add(progressBar, { scaleX: 0.2, duration: 480 }, t + 120);
        t += 1080;
      }

      // Image flow Step 1: Hand selects "Clipboard Quick Send" inside Share Sheet
      tl.call(() => setStepUI(1), t);
      if (startStep > 0) {
        tl.set(hand, { translateX: hShareBtn.x, translateY: hShareBtn.y, opacity: 1, scale: 1 }, t);
      }
      tl.add(hand, { translateX: hShareCqs.x, translateY: hShareCqs.y, duration: 400 }, t);
      tl.call(() => shareCqs.classList.add("is-active"), t + 400);
      tl.add(hand, { scale: 0.84, duration: 100 }, t + 450);
      tl.set(ripple, { translateX: rShareCqs.x, translateY: rShareCqs.y, scale: 0.3, opacity: 0.88 }, t + 470);
      tl.add(ripple, { scale: 1.9, opacity: 0, duration: 440 }, t + 470);
      tl.add(hand, { scale: 1, duration: 220, ease: tapSpring }, t + 550);
      tl.call(() => {
        set(copyChip, { opacity: 1, scale: 1 });
        mobileClip.classList.add("is-filled");
        fillSlot(mobileClipBody, true);
      }, t + 640);
      tl.add(shareSheet, { opacity: 0, translateY: 22, duration: 240 }, t + 760);
      tl.add(progressBar, { scaleX: 0.4, duration: 460 }, t + 140);
      t += 1020;
    }

    // Step 2: Transfer packet across Wi-Fi bridge (opacity-only wave on chevrons so CSS rotate stays intact!)
    tl.call(() => setStepUI(2), t);
    tl.add(hand, { opacity: 0, scale: 0.88, duration: 220 }, t);
    tl.set(packet, { translateX: pStart.x, translateY: pStart.y, opacity: 0, scale: 0.78 }, t);
    tl.add(packet, { opacity: 1, scale: 1, duration: 200 }, t + 40);
    tl.add(
      packet,
      {
        translateX: [pStart.x, pMid.x, pEnd.x],
        translateY: [pStart.y, pMid.y, pEnd.y],
        duration: 980,
        ease: easeTransfer,
      },
      t + 80
    );
    if (chevrons.length) {
      tl.add(chevrons, { opacity: [0.35, 1, 0.65], duration: 500, delay: stagger(85) }, t + 160);
    }
    tl.add(progressBar, { scaleX: 0.6, duration: 840 }, t + 100);
    t += 1120;

    // Step 3: Desktop receives into Clipboard slot (same visual for both flows)
    tl.call(() => {
      setStepUI(3);
      desktopClip.classList.add("is-filled");
      fillSlot(desktopClipBody, true);
    }, t);
    tl.add(packet, { opacity: 0, scale: 0.75, duration: 200 }, t);
    tl.add(desktopClip, { scale: [0.97, 1], duration: 380, ease: tapSpring }, t);
    tl.add(desktopClipBody, { opacity: [0.15, 1], translateY: [6, 0], duration: 300 }, t + 40);
    tl.add(recvChip, { opacity: [0, 1], scale: [0.75, 1], duration: 380, ease: tapSpring }, t + 120);
    tl.add(progressBar, { scaleX: 0.8, duration: 480 }, t + 80);
    t += 980;

    // Step 4: Pointer clicks -> desktop right-click context menu -> clicks "Dán" -> "Đã dán xong"
    scheduleDesktopPastePhase(tl, t, pts);
  }

  function focusSingleStep(stepIdx) {
    stopTimeline();
    applyStaticState(stepIdx);
    if (isReducedMotion()) return;

    const pts = computePoints();
    if (stepIdx === 0 && kind === "text") {
      const mPos = placeMobileMenuPos();
      const urlHighlight = sourceBody.querySelector("[data-flow-url-highlight]");
      const hUrlStart = offsetForCenter(hand, pts.urlStart);
      const hCopy = offsetForCenter(hand, getMobileCopyPoint(mPos));
      runMiniTimeline(
        createTimeline({ defaults: { ease: easeOut }, onComplete: () => { activeTimeline = null; } })
          .set(mobileMenu, { translateX: mPos.x, translateY: mPos.y + 8, opacity: 0, scale: 0.9 }, 0)
          .add(urlHighlight || sourceBody, { scaleX: [0, 1], duration: 420 }, 0)
          .add(mobileMenu, { translateY: mPos.y, opacity: 1, scale: 1, duration: 260, ease: tapSpring }, 260)
          .add(hand, { translateX: [hUrlStart.x, hCopy.x], translateY: [hUrlStart.y, hCopy.y], duration: 460 }, 0)
      );
    } else if (stepIdx === 0 && kind === "image") {
      const rBtn = offsetForCenter(ripple, pts.shareBtn);
      runMiniTimeline(
        createTimeline({ defaults: { ease: tapSpring }, onComplete: () => { activeTimeline = null; } })
          .set(ripple, { translateX: rBtn.x, translateY: rBtn.y, scale: 0.3, opacity: 0.8 })
          .add(ripple, { scale: 1.75, opacity: 0, duration: 420 })
          .add(shareSheet, { opacity: [0, 1], translateY: [24, 0], duration: 360 }, 0)
      );
    } else if (stepIdx === 1 && kind === "text") {
      const rBtn = offsetForCenter(ripple, pts.mobileBtn);
      runMiniTimeline(
        createTimeline({ defaults: { ease: tapSpring }, onComplete: () => { activeTimeline = null; } })
          .set(ripple, { translateX: rBtn.x, translateY: rBtn.y, scale: 0.35, opacity: 0.85 })
          .add(ripple, { scale: 2.1, opacity: 0, duration: 460 })
          .add(mobileSubmit, { translateY: [3, 0], scale: [0.94, 1], duration: 380 }, 0)
      );
    } else if (stepIdx === 1 && kind === "image") {
      const rCqs = offsetForCenter(ripple, pts.shareCqs);
      runMiniTimeline(
        createTimeline({ defaults: { ease: tapSpring }, onComplete: () => { activeTimeline = null; } })
          .set(ripple, { translateX: rCqs.x, translateY: rCqs.y, scale: 0.3, opacity: 0.85 })
          .add(ripple, { scale: 1.85, opacity: 0, duration: 440 })
          .add(shareCqs, { scale: [0.9, 1], duration: 320 }, 0)
      );
    } else if (stepIdx === 2) {
      const pStart = offsetForCenter(packet, kind === "image" ? pts.shareCqs : pts.mobileBtnCenter);
      const pMid = offsetForCenter(packet, pts.bridge);
      runMiniTimeline(
        createTimeline({ onComplete: () => { activeTimeline = null; } })
          .add(
            packet,
            {
              translateX: [pStart.x, pMid.x],
              translateY: [pStart.y, pMid.y],
              opacity: [0.45, 1],
              duration: 580,
              ease: easeOut,
            },
            0
          )
          .add(chevrons, { opacity: [0.35, 1, 0.8], duration: 460, delay: stagger(75) }, 40)
      );
    } else if (stepIdx === 3) {
      runMiniTimeline(
        createTimeline({ defaults: { ease: tapSpring }, onComplete: () => { activeTimeline = null; } })
          .add(desktopClip, { scale: [0.96, 1], duration: 380 })
          .add(recvChip, { scale: [0.78, 1], duration: 360 }, 40)
      );
    } else if (stepIdx === 4) {
      // Replay the crisp context menu -> click "Dán" -> paste completion
      renderPlaceholder(pasteBody, "Nhấp phải hoặc nhấn Ctrl+V để dán…");
      pasteTarget.classList.remove("is-active");
      set(pasteChip, { opacity: 0, scale: 0.85 });
      set(pointer, { opacity: 0 });
      const tl = createTimeline({
        defaults: { ease: easeOut },
        onComplete: () => {
          activeTimeline = null;
          updatePlayButton("done");
        },
      });
      runMiniTimeline(tl);
      scheduleDesktopPastePhase(tl, 0, pts);
    }
  }

  // Controls
  kindBtns.forEach((btn) => {
    btn.addEventListener("click", () => {
      const next = btn.getAttribute("data-flow-kind") || "text";
      if (next === kind) return;
      kind = next;
      kindBtns.forEach((b) => {
        b.setAttribute("aria-pressed", String(b === btn));
      });
      updateStepperLabels();
      playFrom(0);
    });
  });

  if (playBtn) {
    playBtn.addEventListener("click", () => {
      playFrom(0);
    });
  }

  mobileSubmit.addEventListener("click", () => {
    playFrom(1);
  });

  stepBtns.forEach((btn) => {
    btn.addEventListener("click", () => {
      const idx = Number.parseInt(btn.getAttribute("data-flow-step") || "0", 10);
      if (Number.isInteger(idx) && idx >= 0 && idx < getStepMeta().length) {
        focusSingleStep(idx);
      }
    });
  });

  populatePayloadContainers();
  updateStepperLabels();
  applyStaticState(isReducedMotion() ? getStepMeta().length - 1 : 0);

  if ("IntersectionObserver" in window && !isReducedMotion()) {
    const observer = new IntersectionObserver(
      (entries) => {
        if (hasAutoPlayed) return;
        if (entries.some((entry) => entry.isIntersecting)) {
          hasAutoPlayed = true;
          observer.disconnect();
          playFrom(0);
        }
      },
      { threshold: 0.25 }
    );
    observer.observe(root);
  }

  window.addEventListener(
    "resize",
    () => {
      window.clearTimeout(resizeTimer);
      resizeTimer = window.setTimeout(() => {
        if (!isPlaying && currentStep >= 0) {
          applyStaticState(currentStep);
        }
      }, 140);
    },
    { passive: true }
  );
}
