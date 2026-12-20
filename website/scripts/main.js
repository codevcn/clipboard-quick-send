/*
 * Entry point: dispatch mobile menu, interactive Dot Matrix "Gửi thử" demo,
 * zero-shift screenshot switchers, motion reveals, and live release manifest.
 * Zero hardcoded color palettes: SVG artwork reads brand tokens directly from tokens.css.
 */

import { initManifest } from "./manifest.js";
import { initMotion } from "./motion.js";

function readTokenColor(name, fallback) {
  const val = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
  return val || fallback;
}

function initMobileMenu() {
  const toggle = document.querySelector("[data-nav-toggle]");
  const links = document.querySelector("[data-nav-links]");
  if (!toggle || !links) return;

  function setOpen(open) {
    links.classList.toggle("is-open", open);
    toggle.setAttribute("aria-expanded", String(open));
  }

  toggle.addEventListener("click", () => {
    setOpen(!links.classList.contains("is-open"));
  });

  links.querySelectorAll("a").forEach((a) => {
    a.addEventListener("click", () => setOpen(false));
  });

  document.addEventListener("keydown", (ev) => {
    if (ev.key === "Escape" && links.classList.contains("is-open")) {
      setOpen(false);
      toggle.focus();
    }
  });

  document.addEventListener("click", (ev) => {
    if (
      links.classList.contains("is-open") &&
      !links.contains(ev.target) &&
      !toggle.contains(ev.target)
    ) {
      setOpen(false);
    }
  });
}

function createSamplePhotoSvg(size = 72) {
  const ns = "http://www.w3.org/2000/svg";
  const svg = document.createElementNS(ns, "svg");
  svg.setAttribute("viewBox", "0 0 72 72");
  svg.setAttribute("width", String(size));
  svg.setAttribute("height", String(size));
  svg.setAttribute("aria-hidden", "true");

  // Read strictly from tokens.css SSOT — never reuse the amber update dot decoratively
  const skyColor = readTokenColor("--color-brand-soft", "currentColor");
  const discColor = readTokenColor("--color-brand-on-dark", "currentColor");
  const farHillColor = readTokenColor("--color-brand", "currentColor");
  const nearHillColor = readTokenColor("--color-ink-surface", "currentColor");

  const sky = document.createElementNS(ns, "rect");
  sky.setAttribute("width", "72");
  sky.setAttribute("height", "72");
  sky.setAttribute("fill", skyColor);

  const disc = document.createElementNS(ns, "circle");
  disc.setAttribute("cx", "50");
  disc.setAttribute("cy", "22");
  disc.setAttribute("r", "9");
  disc.setAttribute("fill", discColor);

  const hillBack = document.createElementNS(ns, "path");
  hillBack.setAttribute("d", "M0 52 L22 32 L44 48 L58 38 L72 52 L72 72 L0 72 Z");
  hillBack.setAttribute("fill", farHillColor);

  const hillFront = document.createElementNS(ns, "path");
  hillFront.setAttribute("d", "M0 60 L18 46 L40 60 L72 48 L72 72 L0 72 Z");
  hillFront.setAttribute("fill", nearHillColor);

  svg.append(sky, disc, hillBack, hillFront);
  return svg;
}

function renderPhotoCard(container, titleText, metaText) {
  container.replaceChildren();
  const card = document.createElement("div");
  card.className = "demo-photo-card";

  const art = document.createElement("div");
  art.className = "demo-photo-art";
  art.append(createSamplePhotoSvg(72));

  const meta = document.createElement("div");
  meta.className = "demo-photo-meta";
  const strong = document.createElement("strong");
  strong.textContent = titleText;
  const span = document.createElement("span");
  span.textContent = metaText;
  meta.append(strong, span);

  card.append(art, meta);
  container.append(card);
}

function renderSlipPayload(slip, kind) {
  if (!slip) return;
  slip.replaceChildren();
  const iconWrap = document.createElement("span");
  iconWrap.className = "demo-slip-icon";

  if (kind === "image") {
    iconWrap.append(createSamplePhotoSvg(18));
  } else {
    const ns = "http://www.w3.org/2000/svg";
    const svg = document.createElementNS(ns, "svg");
    svg.setAttribute("viewBox", "0 0 18 18");
    svg.setAttribute("width", "16");
    svg.setAttribute("height", "16");
    svg.setAttribute("fill", "none");
    svg.setAttribute("stroke", "currentColor");
    svg.setAttribute("stroke-width", "1.8");
    svg.setAttribute("aria-hidden", "true");
    const lines = document.createElementNS(ns, "path");
    lines.setAttribute("d", "M3 5h12M3 9h9M3 13h6");
    lines.setAttribute("stroke-linecap", "round");
    svg.append(lines);
    iconWrap.append(svg);
  }

  const label = document.createElement("span");
  label.className = "demo-slip-text";
  label.textContent = kind === "image" ? "anh-chuyen-di.jpg" : "Họp 9h30…";

  slip.append(iconWrap, label);
}

function initExchangeDemo() {
  const root = document.getElementById("exchange-demo");
  if (!root) return;

  let direction = "a2w";
  let kind = "text";
  let phase = "idle"; // idle | sending | received
  let runToken = 0;
  let timerId = null;

  const stage = root.querySelector("[data-demo-stage]");
  const slip = root.querySelector("[data-demo-slip]");
  const srcTitle = root.querySelector("[data-demo-src-title]");
  const dstTitle = root.querySelector("[data-demo-dst-title]");
  const srcBody = root.querySelector("[data-demo-src-body]");
  const dstBody = root.querySelector("[data-demo-dst-body]");
  const dstPane = root.querySelector("[data-demo-dst-pane]");
  const trackLabel = root.querySelector("[data-demo-track-label]");
  const resultEl = root.querySelector("[data-demo-result]");
  const sendBtn = root.querySelector("[data-demo-send]");

  const sampleText = "Họp nhóm 9h30 sáng thứ Hai ở phòng P-204 nhé.";
  const TRANSFER_DURATION_MS = 820;

  function cancelPending() {
    runToken++;
    if (timerId !== null) {
      window.clearTimeout(timerId);
      timerId = null;
    }
  }

  function resetSlipToOrigin() {
    if (!slip) return;
    slip.style.transition = "none";
    stage.classList.remove("is-sending", "is-received");
    // Force layout flush so subsequent .is-sending ALWAYS starts at 0% origin even on "Gửi lại"
    void slip.offsetWidth;
    slip.style.transition = "";
  }

  function render() {
    const isA2W = direction === "a2w";
    const isText = kind === "text";

    srcTitle.textContent = isA2W ? "Điện thoại Android" : "Máy tính Windows";
    dstTitle.textContent = isA2W ? "Máy tính Windows" : "Điện thoại Android";

    if (isText) {
      srcBody.textContent = sampleText;
    } else {
      renderPhotoCard(srcBody, "anh-chuyen-di.jpg", "Ảnh minh họa mẫu · khoảng 1,8 MB");
    }
    renderSlipPayload(slip, kind);

    stage.classList.toggle("is-sending", phase === "sending");
    stage.classList.toggle("is-received", phase === "received");
    dstPane.classList.toggle("is-received", phase === "received");
    dstBody.classList.toggle("demo-waiting", phase !== "received");

    if (phase === "idle") {
      dstBody.textContent = "Đang chờ bạn bấm “Gửi thử”…";
      trackLabel.textContent = "Cùng mạng Wi-Fi";
      sendBtn.textContent = "Gửi thử";
      sendBtn.removeAttribute("aria-disabled");
      sendBtn.removeAttribute("aria-busy");
      resultEl.textContent = isA2W
        ? "Sẵn sàng gửi từ điện thoại sang máy tính (mô phỏng trên trang)."
        : "Sẵn sàng gửi từ máy tính sang điện thoại (mô phỏng trên trang).";
    } else if (phase === "sending") {
      dstBody.textContent = "Đang nhận dữ liệu…";
      trackLabel.textContent = "Đang chuyển qua Wi-Fi…";
      sendBtn.textContent = "Đang gửi…";
      // Keep native button enabled so keyboard focus never drops during send!
      sendBtn.setAttribute("aria-disabled", "true");
      sendBtn.setAttribute("aria-busy", "true");
      resultEl.textContent = isText ? "Đang chuyển dòng chữ sang máy bên kia…" : "Đang chuyển bức ảnh sang máy bên kia…";
    } else {
      if (isText) {
        dstBody.textContent = sampleText;
        resultEl.textContent = isA2W
          ? "Đã nhận xong! Trên máy tính, bạn chỉ cần nhấn Ctrl+V để dán."
          : "Đã nhận xong! Trên điện thoại, bạn chỉ cần chạm giữ và chọn Dán.";
      } else {
        renderPhotoCard(
          dstBody,
          "anh-chuyen-di.jpg",
          isA2W
            ? "Đã sẵn sàng dán vào Word, Zalo hoặc trình duyệt"
            : "Hiện ngay trong app — chạm để xem lớn hoặc lưu"
        );
        resultEl.textContent = isA2W
          ? "Đã nhận ảnh! Bạn có thể dán ngay vào khung chat hoặc tài liệu."
          : "Đã nhận ảnh! Chạm để mở lớn hoặc lưu vào Thư viện ảnh.";
      }
      trackLabel.textContent = "Đã gửi xong";
      sendBtn.textContent = "Gửi lại";
      sendBtn.removeAttribute("aria-disabled");
      sendBtn.removeAttribute("aria-busy");
    }

    root.querySelectorAll("[data-demo-dir]").forEach((btn) => {
      btn.setAttribute("aria-pressed", String(btn.getAttribute("data-demo-dir") === direction));
    });
    root.querySelectorAll("[data-demo-kind]").forEach((btn) => {
      btn.setAttribute("aria-pressed", String(btn.getAttribute("data-demo-kind") === kind));
    });
  }

  function startSend() {
    if (phase === "sending") return;
    cancelPending();
    const myToken = runToken;
    const reduced = window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    if (reduced) {
      phase = "received";
      render();
      return;
    }
    resetSlipToOrigin();
    phase = "sending";
    render();
    timerId = window.setTimeout(() => {
      if (myToken !== runToken) return;
      timerId = null;
      phase = "received";
      render();
    }, TRANSFER_DURATION_MS);
  }

  root.querySelectorAll("[data-demo-dir]").forEach((btn) => {
    btn.addEventListener("click", () => {
      cancelPending();
      resetSlipToOrigin();
      direction = btn.getAttribute("data-demo-dir") || "a2w";
      phase = "idle";
      render();
    });
  });

  root.querySelectorAll("[data-demo-kind]").forEach((btn) => {
    btn.addEventListener("click", () => {
      cancelPending();
      resetSlipToOrigin();
      kind = btn.getAttribute("data-demo-kind") || "text";
      phase = "idle";
      render();
    });
  });

  sendBtn.addEventListener("click", () => {
    startSend();
  });

  render();
}

function initScreenshotSwitchers() {
  document.querySelectorAll("[data-shot-switcher]").forEach((group) => {
    const targetId = group.getAttribute("data-shot-switcher");
    const img = document.getElementById(targetId);
    const caption = document.querySelector(`[data-shot-caption="${targetId}"]`);
    if (!img) return;

    group.querySelectorAll("button[data-shot-src]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const src = btn.getAttribute("data-shot-src");
        const alt = btn.getAttribute("data-shot-alt") || "";
        const w = btn.getAttribute("data-shot-w");
        const h = btn.getAttribute("data-shot-h");
        const cap = btn.getAttribute("data-shot-text") || "";

        if (src) img.setAttribute("src", src);
        img.setAttribute("alt", alt);
        if (w) img.setAttribute("width", w);
        if (h) img.setAttribute("height", h);
        if (caption) caption.textContent = cap;

        group.querySelectorAll("button[data-shot-src]").forEach((b) => {
          b.setAttribute("aria-pressed", String(b === btn));
        });
      });
    });
  });
}

document.documentElement.classList.add("js-ready");
initMobileMenu();
initExchangeDemo();
initScreenshotSwitchers();
initMotion();
initManifest();
