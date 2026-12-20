/*
 * Fetch, validate, and render live release metadata from ./update-manifest.json.
 * Falls back cleanly to build-time embedded HTML/JSON when fetch fails, JSON is invalid,
 * or JavaScript is unavailable.
 */

const ALLOWED_DOWNLOAD_PREFIX =
  "https://github.com/codevcn/clipboard-quick-send/releases/download/";
const SHA256_RE = /^[0-9a-f]{64}$/i;
const SEMVER_RE = /^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$/;

function isSafeString(val, maxLen = 240) {
  return typeof val === "string" && val.trim().length > 0 && val.length <= maxLen;
}

function isSafeUrl(url) {
  return (
    typeof url === "string" &&
    url.startsWith(ALLOWED_DOWNLOAD_PREFIX) &&
    !url.includes("..") &&
    !/\s/.test(url)
  );
}

function validatePlatform(entry, versionKey) {
  if (!entry || typeof entry !== "object") return null;
  const version = entry[versionKey];
  if (!isSafeString(version, 32) || !SEMVER_RE.test(version.trim())) return null;
  if (!isSafeUrl(entry.downloadUrl)) return null;
  if (typeof entry.sha256 !== "string" || !SHA256_RE.test(entry.sha256.trim())) return null;
  if (
    typeof entry.sizeBytes !== "number" ||
    !Number.isFinite(entry.sizeBytes) ||
    entry.sizeBytes <= 0 ||
    entry.sizeBytes > 200 * 1024 * 1024
  ) {
    return null;
  }
  const notes = typeof entry.notes === "string" ? entry.notes.trim().slice(0, 320) : "";
  const versionCode =
    typeof entry.versionCode === "number" && Number.isInteger(entry.versionCode) && entry.versionCode > 0
      ? entry.versionCode
      : null;

  return {
    version: version.trim(),
    versionCode,
    downloadUrl: entry.downloadUrl.trim(),
    sha256: entry.sha256.trim().toLowerCase(),
    sizeBytes: entry.sizeBytes,
    notes,
  };
}

export function validateManifest(raw) {
  if (!raw || typeof raw !== "object") return null;
  if (raw.schemaVersion !== 1) return null;
  const windows = validatePlatform(raw.windows, "version");
  const android = validatePlatform(raw.android, "versionName");
  if (!windows || !android) return null;
  return { windows, android };
}

function formatBytes(bytes) {
  const mib = bytes / (1024 * 1024);
  if (mib >= 1) {
    return `${mib.toFixed(2).replace(".", ",")} MiB (${bytes.toLocaleString("en-US")} bytes)`;
  }
  const kib = bytes / 1024;
  return `${kib.toFixed(1).replace(".", ",")} KiB (${bytes.toLocaleString("en-US")} bytes)`;
}

function applyManifest(data) {
  const { windows, android } = data;

  document.querySelectorAll('[data-manifest-href="windows"]').forEach((el) => {
    el.setAttribute("href", windows.downloadUrl);
  });
  document.querySelectorAll('[data-manifest-href="android"]').forEach((el) => {
    el.setAttribute("href", android.downloadUrl);
  });

  document.querySelectorAll('[data-manifest-text="windows.version"]').forEach((el) => {
    el.textContent = `v${windows.version}`;
  });
  document.querySelectorAll('[data-manifest-text="android.version"]').forEach((el) => {
    el.textContent = `v${android.version}`;
  });
  document.querySelectorAll('[data-manifest-text="android.meta"]').forEach((el) => {
    const codePart = android.versionCode ? `build ${android.versionCode} · ` : "";
    el.textContent = `Android 8–16 (API 26–36) · ${codePart}${formatBytes(android.sizeBytes)}`;
  });
  document.querySelectorAll('[data-manifest-text="windows.meta"]').forEach((el) => {
    el.textContent = `Windows 10/11 (x64) · Inno Setup · ${formatBytes(windows.sizeBytes)}`;
  });

  const winNotes = document.querySelector('[data-manifest-text="windows.notes"]');
  if (winNotes && windows.notes) winNotes.textContent = windows.notes;
  const andNotes = document.querySelector('[data-manifest-text="android.notes"]');
  if (andNotes && android.notes) andNotes.textContent = android.notes;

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
    verifyCmd.textContent = [
      `# Windows (PowerShell)`,
      `Get-FileHash -Algorithm SHA256 .\\ClipboardQuickSend-Setup-${windows.version}-win64.exe`,
      `# Khớp: ${windows.sha256}`,
      ``,
      `# Android (Linux/macOS hoặc PowerShell)`,
      `sha256sum app-release.apk`,
      `# Khớp: ${android.sha256}`,
    ].join("\n");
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

function setupCopyButtons() {
  document.querySelectorAll("[data-copy-target]").forEach((btn) => {
    btn.addEventListener("click", async () => {
      const value = btn.getAttribute("data-copy-value") || "";
      if (!value) return;
      const defaultLabel = btn.getAttribute("data-default-label") || "Sao chép";
      try {
        if (navigator.clipboard && navigator.clipboard.writeText) {
          await navigator.clipboard.writeText(value);
        } else {
          const tmp = document.createElement("textarea");
          tmp.value = value;
          tmp.setAttribute("readonly", "");
          tmp.style.position = "fixed";
          tmp.style.opacity = "0";
          document.body.appendChild(tmp);
          tmp.select();
          document.execCommand("copy");
          document.body.removeChild(tmp);
        }
        btn.textContent = "Đã chép";
        btn.classList.add("is-copied");
        window.setTimeout(() => {
          btn.textContent = defaultLabel;
          btn.classList.remove("is-copied");
        }, 1800);
      } catch {
        btn.textContent = "Lỗi chép";
        window.setTimeout(() => {
          btn.textContent = defaultLabel;
        }, 1800);
      }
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

  try {
    const res = await fetch("./update-manifest.json", { cache: "no-store" });
    if (!res.ok) throw new Error(`HTTP ${res.status}`);
    const parsed = validateManifest(await res.json());
    if (!parsed) throw new Error("Invalid manifest schema");
    applyManifest(parsed);
    if (statusEl) {
      statusEl.textContent = `Đã đồng bộ trực tiếp từ update-manifest.json (Windows v${parsed.windows.version} · Android v${parsed.android.version}).`;
    }
  } catch {
    if (statusEl) {
      statusEl.textContent = fallback
        ? "Đang hiển thị thông tin bản phát hành dự phòng được đóng gói cùng trang."
        : "Không thể tải update-manifest.json. Vui lòng mở trang GitHub Releases để tải trực tiếp.";
    }
  }
}
