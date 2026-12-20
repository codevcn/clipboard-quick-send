/*
 * Zero-dependency regression tests for Clipboard Quick Send website (Node.js built-ins only).
 * Covers R1-A01, R1-A02, R1-A03, R1-A05, R1-A07:
 *  - Shared manifest validation (valid + all negative fixtures)
 *  - build-site.mjs fail-closed behavior & single-pass callback replacement ($, $&, $$)
 *  - Strict explicit file allowlist (rejects unexpected files in scripts/, styles/, assets/fonts/)
 *  - SSOT token audit (no raw hex/rgb/rgba/hsl/hsla/oklch/oklab/color() outside tokens.css)
 *  - theme-color sync from tokens.css
 */

import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildSite, ALLOWLIST_ENTRIES } from "../build-site.mjs";
import {
  buildVerifyCommands,
  validateManifest,
  validateManifestDetailed,
} from "../scripts/manifest-validator.js";

const testsDir = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(testsDir, "..", "..");
const realManifest = JSON.parse(
  fs.readFileSync(path.join(repoRoot, "update-manifest.json"), "utf8")
);

let passed = 0;
function test(name, fn) {
  fn();
  passed++;
  console.log(`[PASS] ${name}`);
}

function clone(obj) {
  return JSON.parse(JSON.stringify(obj));
}

function createTempRepoFixture(manifestObj, extraFiles = {}) {
  const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), "clipqs-webtest-"));
  for (const entry of ALLOWLIST_ENTRIES) {
    if (entry.src === "update-manifest.json") continue;
    const src = path.join(repoRoot, ...entry.src.split("/"));
    const dst = path.join(tmpRoot, ...entry.src.split("/"));
    fs.mkdirSync(path.dirname(dst), { recursive: true });
    fs.copyFileSync(src, dst);
  }
  const idxDst = path.join(tmpRoot, "website", "index.html");
  fs.mkdirSync(path.dirname(idxDst), { recursive: true });
  fs.copyFileSync(path.join(repoRoot, "website", "index.html"), idxDst);
  fs.writeFileSync(
    path.join(tmpRoot, "update-manifest.json"),
    JSON.stringify(manifestObj, null, 2),
    "utf8"
  );
  for (const [rel, content] of Object.entries(extraFiles)) {
    const p = path.join(tmpRoot, ...rel.split("/"));
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.writeFileSync(p, content, "utf8");
  }
  return tmpRoot;
}

// 1. Valid real manifest + split-platform tag acceptance
test("valid real update-manifest.json passes validation", () => {
  const res = validateManifestDetailed(realManifest);
  assert.equal(res.ok, true, JSON.stringify(res.errors));
  assert.equal(res.value.windows.assetName, `ClipboardQuickSend-Setup-${realManifest.windows.version}-win64.exe`);
  assert.equal(res.value.android.assetName, "app-release.apk");
});

test("split-platform ADR-0004 tags windows-vX.Y.Z and android-vX.Y.Z are accepted", () => {
  const m = clone(realManifest);
  m.windows.downloadUrl = `https://github.com/codevcn/clipboard-quick-send/releases/download/windows-v${m.windows.version}/ClipboardQuickSend-Setup-${m.windows.version}-win64.exe`;
  m.android.downloadUrl = `https://github.com/codevcn/clipboard-quick-send/releases/download/android-v${m.android.versionName}/app-release.apk`;
  assert.ok(validateManifest(m));
});

test("valid manifest with empty notes is accepted and preserves empty notes", () => {
  const m = clone(realManifest);
  m.windows.notes = "";
  m.android.notes = "";
  const v = validateManifest(m);
  assert.ok(v);
  assert.equal(v.windows.notes, "");
  assert.equal(v.android.notes, "");
});

// 2. Negative manifest fixtures from Round 1 review
const negativeCases = [
  ["wrong schemaVersion", (m) => { m.schemaVersion = 2; }],
  ["javascript: downloadUrl", (m) => { m.windows.downloadUrl = "javascript:alert(1)"; }],
  ["http: downloadUrl", (m) => { m.windows.downloadUrl = m.windows.downloadUrl.replace("https:", "http:"); }],
  ["wrong hostname", (m) => { m.windows.downloadUrl = m.windows.downloadUrl.replace("github.com", "evil.example"); }],
  ["URL credentials", (m) => { m.windows.downloadUrl = m.windows.downloadUrl.replace("https://", "https://user:pass@"); }],
  ["custom port", (m) => { m.windows.downloadUrl = m.windows.downloadUrl.replace("github.com/", "github.com:8443/"); }],
  ["query string", (m) => { m.windows.downloadUrl += "?x=1"; }],
  ["encoded traversal", (m) => { m.windows.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/%2e%2e/ClipboardQuickSend-Setup-1.5.2-win64.exe"; }],
  ["double-encoded traversal", (m) => { m.windows.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/%252e%252e/ClipboardQuickSend-Setup-1.5.2-win64.exe"; }],
  ["missing release asset", (m) => { m.android.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/"; }],
  ["Windows URL pointing to Android APK", (m) => { m.windows.downloadUrl = m.android.downloadUrl; }],
  ["Android URL pointing to Windows exe", (m) => { m.android.downloadUrl = m.windows.downloadUrl; }],
  ["mismatched version tag", (m) => { m.windows.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/v9.9.9/ClipboardQuickSend-Setup-1.5.2-win64.exe"; }],
  ["wrong cross-platform tag prefix", (m) => { m.windows.downloadUrl = `https://github.com/codevcn/clipboard-quick-send/releases/download/android-v${m.windows.version}/ClipboardQuickSend-Setup-${m.windows.version}-win64.exe`; }],
  ["decimal sizeBytes", (m) => { m.windows.sizeBytes = 5.5; }],
  ["negative sizeBytes", (m) => { m.android.sizeBytes = -100; }],
  ["zero sizeBytes", (m) => { m.android.sizeBytes = 0; }],
  ["string sizeBytes", (m) => { m.windows.sizeBytes = "6602339"; }],
  ["missing Android versionCode", (m) => { delete m.android.versionCode; }],
  ["negative Android versionCode", (m) => { m.android.versionCode = -1; }],
  ["decimal Android versionCode", (m) => { m.android.versionCode = 9.5; }],
  ["bad SHA-256 length", (m) => { m.windows.sha256 = "abc123"; }],
  ["non-hex SHA-256", (m) => { m.android.sha256 = "z".repeat(64); }],
  ["invalid semver", (m) => { m.windows.version = "v1.5.2;rm"; }],
];

for (const [label, mutate] of negativeCases) {
  test(`rejects invalid manifest: ${label}`, () => {
    const m = clone(realManifest);
    mutate(m);
    assert.equal(validateManifest(m), null, `Expected rejection for: ${label}`);
  });
}

// 3. Verify commands cover Windows PowerShell, Linux sha256sum, and macOS shasum
test("buildVerifyCommands includes PowerShell, Linux, and macOS exact commands", () => {
  const v = validateManifest(realManifest);
  const cmd = buildVerifyCommands(v.windows, v.android);
  assert.match(cmd, /Get-FileHash -Algorithm SHA256/);
  assert.match(cmd, /sha256sum \.\/app-release\.apk/);
  assert.match(cmd, /shasum -a 256 \.\/app-release\.apk/);
  assert.ok(cmd.includes(v.windows.assetName));
  assert.ok(cmd.includes(v.windows.sha256));
  assert.ok(cmd.includes(v.android.sha256));
});

// 4. build-site.mjs fails closed on invalid manifest and preserves prior _site/
test("buildSite fails closed on javascript: URL without clobbering existing _site/", () => {
  const bad = clone(realManifest);
  bad.windows.downloadUrl = "javascript:alert(1)";
  const tmpRoot = createTempRepoFixture(bad);
  const outDir = path.join(tmpRoot, "_site");
  fs.mkdirSync(outDir, { recursive: true });
  fs.writeFileSync(path.join(outDir, "sentinel.txt"), "keep-me", "utf8");
  try {
    assert.throws(() => buildSite({ repoRoot: tmpRoot, outDir }), /Manifest validation failed/);
    assert.equal(fs.readFileSync(path.join(outDir, "sentinel.txt"), "utf8"), "keep-me");
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
});

// 5. build-site.mjs single-pass callback preserves $, $&, $$, and token-like strings in notes
test("buildSite preserves $, $&, $$, and __WINDOWS_VER__ literally inside notes", () => {
  const tricky = clone(realManifest);
  tricky.windows.notes = "Chi phí $0, ký tự đặc biệt $& và $$ và __WINDOWS_VER__ giữ nguyên";
  const tmpRoot = createTempRepoFixture(tricky);
  const outDir = path.join(tmpRoot, "_site");
  try {
    buildSite({ repoRoot: tmpRoot, outDir });
    const html = fs.readFileSync(path.join(outDir, "index.html"), "utf8");
    assert.ok(html.includes("Chi phí $0, ký tự đặc biệt $&amp; và $$ và __WINDOWS_VER__ giữ nguyên"));
    assert.ok(!html.includes("javascript:"));
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
});

// 6. Strict explicit allowlist excludes unexpected files in scripts/, styles/, assets/fonts/
test("buildSite excludes unexpected files outside explicit allowlist", () => {
  const tmpRoot = createTempRepoFixture(realManifest, {
    "website/scripts/unexpected-private-debug.txt": "should-not-publish",
    "website/styles/unexpected-backup.css": "body{}",
    "website/assets/fonts/unexpected-debug.json": "{}",
  });
  const outDir = path.join(tmpRoot, "_site");
  try {
    buildSite({ repoRoot: tmpRoot, outDir });
    assert.equal(fs.existsSync(path.join(outDir, "scripts", "unexpected-private-debug.txt")), false);
    assert.equal(fs.existsSync(path.join(outDir, "styles", "unexpected-backup.css")), false);
    assert.equal(fs.existsSync(path.join(outDir, "assets", "fonts", "unexpected-debug.json")), false);
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
});

// 7. SSOT token check across all non-token CSS files (hex, rgb, rgba, hsl, hsla, oklch, oklab, color())
test("no hardcoded color functions or hex colors outside website/styles/tokens.css", () => {
  const stylesDir = path.join(repoRoot, "website", "styles");
  const colorRe = /#[0-9a-fA-F]{3,8}\b|\b(?:rgb|rgba|hsl|hsla|oklch|oklab|color)\s*\(/i;
  for (const f of fs.readdirSync(stylesDir)) {
    if (f === "tokens.css") continue;
    const raw = fs.readFileSync(path.join(stylesDir, f), "utf8");
    const stripped = raw.replace(/\/\*[\s\S]*?\*\//g, "");
    const match = stripped.match(colorRe);
    assert.equal(match, null, `Hardcoded color "${match?.[0]}" found in styles/${f}`);
  }
});

// 8. theme-color metadata synced from tokens.css and matches rendered output
test("index.html template delegates theme-color to __THEME_COLOR__ synced from tokens.css", () => {
  const tpl = fs.readFileSync(path.join(repoRoot, "website", "index.html"), "utf8");
  assert.match(tpl, /<meta name="theme-color" content="__THEME_COLOR__" \/>/);
  const tmpRoot = createTempRepoFixture(realManifest);
  const outDir = path.join(tmpRoot, "_site");
  try {
    const res = buildSite({ repoRoot: tmpRoot, outDir });
    const built = fs.readFileSync(path.join(outDir, "index.html"), "utf8");
    assert.ok(built.includes(`<meta name="theme-color" content="${res.themeColor}" />`));
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
});

// 9. Exact factual check on C17 manual pairing wording & no unverified RAM/CPU claims
test("website copy matches C17 manual pairing and avoids unverified RAM/CPU readings", () => {
  const tpl = fs.readFileSync(path.join(repoRoot, "website", "index.html"), "utf8");
  assert.ok(tpl.includes("64 ký tự hex"));
  assert.ok(!tpl.includes("26,5 MB"));
  assert.ok(!tpl.includes("0,08%"));
  assert.ok(!tpl.includes("Không xin quyền nguy hiểm"));
  assert.ok(tpl.includes("Đang hiển thị thông tin bản phát hành được đóng gói cùng trang."));
});

console.log(`\nALL_WEBSITE_TESTS_PASSED=${passed}`);
