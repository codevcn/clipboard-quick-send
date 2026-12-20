/*
 * Entry point: mobile navigation, interactive matched input-output demo,
 * platform screenshot switchers, motion reveals, and live release manifest.
 */

import { initManifest } from "./manifest.js";
import { initMotion } from "./motion.js";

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

function initExchangeDemo() {
  const root = document.getElementById("exchange-demo");
  if (!root) return;

  let direction = "a2w";
  let kind = "text";

  const srcTitle = root.querySelector("[data-demo-src-title]");
  const srcRole = root.querySelector("[data-demo-src-role]");
  const dstTitle = root.querySelector("[data-demo-dst-title]");
  const dstRole = root.querySelector("[data-demo-dst-role]");
  const srcBody = root.querySelector("[data-demo-src-body]");
  const dstBody = root.querySelector("[data-demo-dst-body]");
  const channelSpec = root.querySelector("[data-demo-channel]");
  const statePath = root.querySelector("[data-demo-states]");
  const actionNote = root.querySelector("[data-demo-action]");

  function renderTextPayload(container, text) {
    container.textContent = text;
  }

  function renderImagePayload(container, caption) {
    container.replaceChildren();
    const wrap = document.createElement("div");
    wrap.className = "demo-sample-image";
    const img = document.createElement("img");
    img.src = "./assets/screenshots/windows_main_connected.png";
    img.alt = "Ảnh mẫu minh họa truyền qua LAN";
    img.width = 72;
    img.height = 72;
    const text = document.createElement("span");
    text.textContent = caption;
    wrap.append(img, text);
    container.append(wrap);
  }

  function render() {
    const isA2W = direction === "a2w";
    const isText = kind === "text";

    srcTitle.textContent = isA2W ? "Điện thoại Android" : "Máy tính Windows";
    srcRole.textContent = "Thiết bị gửi";
    dstTitle.textContent = isA2W ? "Máy tính Windows" : "Điện thoại Android";
    dstRole.textContent = "Thiết bị nhận";

    if (isText) {
      const sample = "Ghi chú nhanh: Họp nhóm 09:30 thứ Hai — mã phòng P-204 (Tiếng Việt UTF-8)";
      renderTextPayload(srcBody, sample);
      renderTextPayload(dstBody, sample);
      channelSpec.textContent = "WSS /v1/ws (inline ≤ 32 KiB)";
      statePath.textContent = "Đã đề xuất → Đã chấp nhận → Đã nhận → Hoàn tất";
      actionNote.textContent = isA2W
        ? "Chỉ đọc khi bạn bấm “Gửi đến máy tính” (hoặc chia sẻ từ Share Sheet)."
        : "Chỉ đọc khi bạn bấm “Gửi clipboard đến điện thoại” (hoặc Enter trong ô nhập).";
    } else {
      renderImagePayload(srcBody, "anh-mau.png · PNG tĩnh · SHA-256 đã tạo trước khi gửi");
      renderImagePayload(
        dstBody,
        isA2W
          ? "Đã kiểm tra kích thước & SHA-256 → sẵn sàng dán vào ứng dụng Windows"
          : "Đã kiểm tra SHA-256 → hiện preview, chạm mở Lightbox hoặc lưu Thư viện"
      );
      channelSpec.textContent = "HTTPS streaming 128 KiB (TLS 1.2+)";
      statePath.textContent = "Đã đề xuất → Đã chấp nhận → Đang truyền → Đang kiểm tra → Hoàn tất";
      actionNote.textContent = isA2W
        ? "Chọn từ Android Photo Picker hoặc Share Sheet (không xin quyền đọc toàn bộ thư viện)."
        : "Nếu bật chạy nền trên Android, điện thoại rung báo riêng tư và lưu thẳng nếu bật tự lưu.";
    }

    root.querySelectorAll("[data-demo-dir]").forEach((btn) => {
      btn.setAttribute("aria-pressed", String(btn.getAttribute("data-demo-dir") === direction));
    });
    root.querySelectorAll("[data-demo-kind]").forEach((btn) => {
      btn.setAttribute("aria-pressed", String(btn.getAttribute("data-demo-kind") === kind));
    });
  }

  root.querySelectorAll("[data-demo-dir]").forEach((btn) => {
    btn.addEventListener("click", () => {
      direction = btn.getAttribute("data-demo-dir") || "a2w";
      render();
    });
  });

  root.querySelectorAll("[data-demo-kind]").forEach((btn) => {
    btn.addEventListener("click", () => {
      kind = btn.getAttribute("data-demo-kind") || "text";
      render();
    });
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
