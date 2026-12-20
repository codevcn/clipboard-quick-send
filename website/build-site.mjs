/*
 * Zero-dependency site assembler (pure Node.js built-ins).
 * Assembles ONLY allowlisted public assets into _site/ for GitHub Pages and local preview.
 * Injects update-manifest.json values into index.html fallback slots so the page stays
 * accurate even when JavaScript is disabled or runtime fetch fails.
 */

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const websiteDir = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(websiteDir, "..");
const outDir = path.join(repoRoot, "_site");

const SCREENSHOTS = [
  "windows_main_connected.png",
  "windows_main.png",
  "windows_settings.png",
  "android_main_connected.png",
  "android_settings.png",
];

function escapeHtml(value) {
  return String(value)
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;");
}

function formatBytes(bytes) {
  const mib = bytes / (1024 * 1024);
  if (mib >= 1) {
    return `${mib.toFixed(2).replace(".", ",")} MiB (${bytes.toLocaleString("en-US")} bytes)`;
  }
  return `${(bytes / 1024).toFixed(1).replace(".", ",")} KiB (${bytes.toLocaleString("en-US")} bytes)`;
}

function copyDir(src, dst) {
  fs.mkdirSync(dst, { recursive: true });
  for (const entry of fs.readdirSync(src, { withFileTypes: true })) {
    const srcPath = path.join(src, entry.name);
    const dstPath = path.join(dst, entry.name);
    if (entry.isDirectory()) {
      copyDir(srcPath, dstPath);
    } else if (entry.isFile()) {
      fs.copyFileSync(srcPath, dstPath);
    }
  }
}

const manifestPath = path.join(repoRoot, "update-manifest.json");
const manifestRaw = fs.readFileSync(manifestPath, "utf8");
const manifest = JSON.parse(manifestRaw);

if (manifest.schemaVersion !== 1 || !manifest.windows || !manifest.android) {
  throw new Error("Invalid update-manifest.json structure");
}

const win = manifest.windows;
const and = manifest.android;

const verifyCommands = [
  "# Windows (PowerShell)",
  `Get-FileHash -Algorithm SHA256 .\\ClipboardQuickSend-Setup-${win.version}-win64.exe`,
  `# Khớp: ${win.sha256}`,
  "",
  "# Android (Linux/macOS hoặc PowerShell)",
  "sha256sum app-release.apk",
  `# Khớp: ${and.sha256}`,
].join("\n");

fs.rmSync(outDir, { recursive: true, force: true });
fs.mkdirSync(outDir, { recursive: true });

// 1. Copy CSS, JS, and self-hosted fonts
copyDir(path.join(websiteDir, "styles"), path.join(outDir, "styles"));
copyDir(path.join(websiteDir, "scripts"), path.join(outDir, "scripts"));
copyDir(path.join(websiteDir, "assets", "fonts"), path.join(outDir, "assets", "fonts"));

// 2. Copy single-source-of-truth branding & screenshots (zero duplication in git)
const brandOut = path.join(outDir, "assets", "branding");
fs.mkdirSync(brandOut, { recursive: true });
fs.copyFileSync(path.join(repoRoot, "branding", "logo.svg"), path.join(brandOut, "logo.svg"));
fs.copyFileSync(
  path.join(repoRoot, "branding", "dist", "logo-app-tile.svg"),
  path.join(brandOut, "logo-app-tile.svg")
);

const shotsOut = path.join(outDir, "assets", "screenshots");
fs.mkdirSync(shotsOut, { recursive: true });
for (const name of SCREENSHOTS) {
  const src = path.join(repoRoot, "evidence", "screenshots", name);
  if (!fs.existsSync(src)) {
    throw new Error(`Missing screenshot: ${src}`);
  }
  fs.copyFileSync(src, path.join(shotsOut, name));
}

// 3. Copy runtime manifest & optional CNAME
fs.copyFileSync(manifestPath, path.join(outDir, "update-manifest.json"));
const cnameSrc = path.join(websiteDir, "CNAME");
if (fs.existsSync(cnameSrc)) {
  fs.copyFileSync(cnameSrc, path.join(outDir, "CNAME"));
}

// 4. Inject build-time fallback metadata into index.html
const replacements = {
  __WINDOWS_URL__: escapeHtml(win.downloadUrl),
  __WINDOWS_VER__: escapeHtml(`v${win.version}`),
  __WINDOWS_META__: escapeHtml(`Windows 10/11 (x64) · Inno Setup · ${formatBytes(win.sizeBytes)}`),
  __WINDOWS_NOTES__: escapeHtml(win.notes || ""),
  __WINDOWS_SHA__: escapeHtml(win.sha256.toLowerCase()),
  __ANDROID_URL__: escapeHtml(and.downloadUrl),
  __ANDROID_VER__: escapeHtml(`v${and.versionName}`),
  __ANDROID_META__: escapeHtml(
    `Android 8–16 (API 26–36) · build ${and.versionCode} · ${formatBytes(and.sizeBytes)}`
  ),
  __ANDROID_NOTES__: escapeHtml(and.notes || ""),
  __ANDROID_SHA__: escapeHtml(and.sha256.toLowerCase()),
  __VERIFY_COMMANDS__: escapeHtml(verifyCommands),
  __MANIFEST_JSON__: JSON.stringify(manifest).replaceAll("</", "<\\/"),
};

let html = fs.readFileSync(path.join(websiteDir, "index.html"), "utf8");
for (const [token, value] of Object.entries(replacements)) {
  html = html.replaceAll(token, value);
}
if (/__[A-Z_]+__/.test(html)) {
  const left = html.match(/__[A-Z_]+__/g);
  throw new Error(`Unreplaced HTML placeholder(s): ${left?.join(", ")}`);
}
if (!win.version || !and.versionName) {
  throw new Error("Missing windows.version or android.versionName in update-manifest.json");
}
fs.writeFileSync(path.join(outDir, "index.html"), html, "utf8");
fs.writeFileSync(path.join(outDir, ".nojekyll"), "", "utf8");

console.log(`Built _site/ cleanly (Windows v${win.version} | Android v${and.versionName})`);
