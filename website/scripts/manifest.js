/*
 * Fetch, validate, and render live release metadata from ./update-manifest.json.
 * Shares strict validation with build-site.mjs via ./manifest-validator.js.
 * Plain-language summary sits in the Download ledger; technical details live inside <details>.
 */

import {
  buildVerifyCommands,
  formatApproxMb,
  formatBytes,
  validateManifest,
} from "./manifest-validator.js";

const FETCH_TIMEOUT_MS = 8000;

export { validateManifest };

function applyManifest(data) {
  const { windows, android } = data;

  document.querySelectorAll('[data-manifest-href="windows"]').forEach((el) => {
    el.setAttribute("href", windows.downloadUrl);
  });
  document.querySelectorAll('[data-manifest-href="android"]').forEach((el) => {
    el.setAttribute("href", android.downloadUrl);
  });

  // Plain-language ledger fields (friendly SI MB computed dynamically from sizeBytes)
  document.querySelectorAll('[data-manifest-text="windows.versionPlain"]').forEach((el) => {
    el.textContent = `Phiên bản ${windows.version}`;
  });
  document.querySelectorAll('[data-manifest-text="android.versionPlain"]').forEach((el) => {
    el.textContent = `Phiên bản ${android.version}`;
  });
  document.querySelectorAll('[data-manifest-text="windows.sizePlain"]').forEach((el) => {
    el.textContent = formatApproxMb(windows.sizeBytes);
  });
  document.querySelectorAll('[data-manifest-text="android.sizePlain"]').forEach((el) => {
    el.textContent = formatApproxMb(android.sizeBytes);
  });

  // Technical fields inside <details>
  document.querySelectorAll('[data-manifest-text="windows.version"]').forEach((el) => {
    el.textContent = `v${windows.version}`;
  });
  document.querySelectorAll('[data-manifest-text="android.version"]').forEach((el) => {
    el.textContent = `v${android.version}`;
  });
  document.querySelectorAll('[data-manifest-text="windows.meta"]').forEach((el) => {
    el.textContent = `Windows 10/11 (x64) · Inno Setup · ${formatBytes(windows.sizeBytes)}`;
  });
  document.querySelectorAll('[data-manifest-text="android.meta"]').forEach((el) => {
    const codePart = android.versionCode ? `build ${android.versionCode} · ` : "";
    el.textContent = `Android 8–16 (API 26–36) · ${codePart}${formatBytes(android.sizeBytes)}`;
  });

  // Always update notes (including empty string) so stale fallback notes never remain.
  const winNotes = document.querySelector('[data-manifest-text="windows.notes"]');
  if (winNotes) winNotes.textContent = windows.notes || "";
  const andNotes = document.querySelector('[data-manifest-text="android.notes"]');
  if (andNotes) andNotes.textContent = android.notes || "";

  const winSha = document.querySelector('[data-manifest-text="windows.sha256"]');
  if (winSha) winSha.textContent = windows.sha256;
  const andSha = document.querySelector('[data-manifest-text="android.sha256"]');
  if (andSha) andSha.textContent = android.sha256;

  document.querySelectorAll('[data-copy-target="windows.sha256"]').forEach((btn) => {
    btn.setAttribute("data-copy-value", windows.sha256);
  });
  document.querySelectorAll('[data-copy-target="android.sha256"]').forEach((btn) => {
    btn.setAttribute("data-copy-value", android.sha256);
  });

  const verifyCmd = document.querySelector('[data-manifest-text="verify.commands"]');
  if (verifyCmd) {
    verifyCmd.textContent = buildVerifyCommands(windows, android);
  }
}

function readEmbeddedFallback() {
  const el = document.getElementById("manifest-fallback");
  if (!el) return null;
  try {
    return validateManifest(JSON.parse(el.textContent || ""));
  } catch {
    return null;
  }
}

async function copyTextSafe(value) {
  if (navigator.clipboard && typeof navigator.clipboard.writeText === "function") {
    await navigator.clipboard.writeText(value);
    return true;
  }
  const tmp = document.createElement("textarea");
  tmp.value = value;
  tmp.setAttribute("readonly", "");
  tmp.style.position = "fixed";
  tmp.style.opacity = "0";
  document.body.appendChild(tmp);
  tmp.select();
  let ok = false;
  try {
    ok = document.execCommand("copy") === true;
  } finally {
    document.body.removeChild(tmp);
  }
  return ok;
}

function setupCopyButtons() {
  const liveEl = document.getElementById("copy-live");
  document.querySelectorAll("[data-copy-target]").forEach((btn) => {
    btn.addEventListener("click", async () => {
      const value = btn.getAttribute("data-copy-value") || "";
      if (!value) return;
      const defaultLabel = btn.getAttribute("data-default-label") || "Sao chép";
      const targetName = btn.getAttribute("data-copy-name") || "mã kiểm tra";
      try {
        const ok = await copyTextSafe(value);
        if (!ok) throw new Error("Copy command returned false");
        btn.textContent = "Đã chép";
        btn.classList.add("is-copied");
        if (liveEl) liveEl.textContent = `Đã sao chép ${targetName}.`;
      } catch {
        btn.textContent = "Lỗi chép";
        btn.classList.remove("is-copied");
        if (liveEl) liveEl.textContent = `Không thể sao chép ${targetName}.`;
      }
      window.setTimeout(() => {
        btn.textContent = defaultLabel;
        btn.classList.remove("is-copied");
      }, 1800);
    });
  });
}

export async function initManifest() {
  setupCopyButtons();
  const statusEl = document.getElementById("manifest-status");
  const fallback = readEmbeddedFallback();
  if (fallback) {
    applyManifest(fallback);
  }

  const ctrl = typeof AbortController === "function" ? new AbortController() : null;
  const timer = ctrl ? window.setTimeout(() => ctrl.abort(), FETCH_TIMEOUT_MS) : null;
  try {
    const res = await fetch("./update-manifest.json", {
      cache: "no-store",
      signal: ctrl ? ctrl.signal : undefined,
    });
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    const parsed = validateManifest(await res.json());
    if (!parsed) throw new Error("Invalid manifest schema");
    applyManifest(parsed);
    if (statusEl) {
      statusEl.textContent = `Đã cập nhật thông tin mới nhất từ máy chủ phát hành (Windows ${parsed.windows.version} · Android ${parsed.android.version}).`;
    }
  } catch {
    if (statusEl) {
      statusEl.textContent = fallback
        ? "Đang hiển thị thông tin bản phát hành dự phòng được đóng gói cùng trang (chưa đồng bộ trực tiếp)."
        : "Không tải được thông tin phiên bản mới nhất. Vui lòng mở GitHub Releases để tải trực tiếp.";
    }
  } finally {
    if (timer !== null) window.clearTimeout(timer);
  }
}
