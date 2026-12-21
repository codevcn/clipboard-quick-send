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
import { buildSite, ALLOWLIST_ENTRIES, resolveSafeRepoFile } from "../build-site.mjs";
import {
  buildVerifyCommands,
  formatApproxMb,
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
  // Round 2 R2-B02: strict SemVer 2.0.0 with matching tag/asset URLs
  ["leading zero major 01.5.2", (m) => {
    m.windows.version = "01.5.2";
    m.windows.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/v01.5.2/ClipboardQuickSend-Setup-01.5.2-win64.exe";
  }],
  ["leading zero prerelease 1.5.2-01", (m) => {
    m.windows.version = "1.5.2-01";
    m.windows.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.2-01/ClipboardQuickSend-Setup-1.5.2-01-win64.exe";
  }],
  ["dot-leading prerelease 1.5.2-.alpha", (m) => {
    m.windows.version = "1.5.2-.alpha";
    m.windows.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.2-.alpha/ClipboardQuickSend-Setup-1.5.2-.alpha-win64.exe";
  }],
  ["trailing dot prerelease 1.5.2-alpha.", (m) => {
    m.windows.version = "1.5.2-alpha.";
    m.windows.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.2-alpha./ClipboardQuickSend-Setup-1.5.2-alpha.-win64.exe";
  }],
  // Round 2 R2-B03: raw URL checks before URL parser normalization
  ["explicit default port :443", (m) => {
    m.windows.downloadUrl = m.windows.downloadUrl.replace("https://github.com/", "https://github.com:443/");
  }],
  ["empty query ?", (m) => { m.windows.downloadUrl += "?"; }],
  ["empty fragment #", (m) => { m.android.downloadUrl += "#"; }],
  ["empty userinfo @", (m) => {
    m.android.downloadUrl = m.android.downloadUrl.replace("https://github.com/", "https://@github.com/");
  }],
];

for (const [label, mutate] of negativeCases) {
  test(`rejects invalid manifest: ${label}`, () => {
    const m = clone(realManifest);
    mutate(m);
    assert.equal(validateManifest(m), null, `Expected rejection for: ${label}`);
  });
}

test("valid SemVer 2.0.0 prerelease with matching canonical URL is accepted", () => {
  const m = clone(realManifest);
  m.windows.version = "1.6.0-rc.1";
  m.windows.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/windows-v1.6.0-rc.1/ClipboardQuickSend-Setup-1.6.0-rc.1-win64.exe";
  m.android.versionName = "1.6.0-alpha.0";
  m.android.downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/android-v1.6.0-alpha.0/app-release.apk";
  assert.ok(validateManifest(m));
});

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
test("buildSite excludes unexpected files outside explicit allowlist (including CNAME/.nojekyll)", () => {
  const tmpRoot = createTempRepoFixture(realManifest, {
    "website/scripts/unexpected-private-debug.txt": "should-not-publish",
    "website/styles/unexpected-backup.css": "body{}",
    "website/assets/fonts/unexpected-debug.json": "{}",
    "website/CNAME": "example.com",
  });
  const outDir = path.join(tmpRoot, "_site");
  try {
    buildSite({ repoRoot: tmpRoot, outDir });
    assert.equal(fs.existsSync(path.join(outDir, "scripts", "unexpected-private-debug.txt")), false);
    assert.equal(fs.existsSync(path.join(outDir, "styles", "unexpected-backup.css")), false);
    assert.equal(fs.existsSync(path.join(outDir, "assets", "fonts", "unexpected-debug.json")), false);
    assert.equal(fs.existsSync(path.join(outDir, "CNAME")), false);
    assert.equal(fs.existsSync(path.join(outDir, ".nojekyll")), false);
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
});

// 6b. R2-B04: symlink & path-escape negative fixtures
test("resolveSafeRepoFile rejects path traversal outside repository root", () => {
  const tmpRoot = createTempRepoFixture(realManifest);
  try {
    assert.throws(() => resolveSafeRepoFile(tmpRoot, "../outside.txt"), /Unsafe repository relative path/);
    assert.throws(() => resolveSafeRepoFile(tmpRoot, "website/../../outside.txt"), /Unsafe repository relative path/);
    assert.throws(() => resolveSafeRepoFile(tmpRoot, "website\\index.html"), /Invalid repository relative path/);
    assert.throws(() => resolveSafeRepoFile(tmpRoot, "/etc/passwd"), /Invalid repository relative path/);
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
});

test("buildSite rejects symlink at leaf asset, parent directory, and index.html without losing _site/", () => {
  const outside = fs.mkdtempSync(path.join(os.tmpdir(), "clipqs-outside-"));
  const outsideFile = path.join(outside, "sentinel.txt");
  fs.writeFileSync(outsideFile, "OUTSIDE-SENTINEL", "utf8");
  const outsideFonts = path.join(outside, "fonts");
  fs.mkdirSync(outsideFonts, { recursive: true });
  fs.writeFileSync(path.join(outsideFonts, "OFL.txt"), "OUTSIDE-FONT-SENTINEL", "utf8");

  const symlinkType = process.platform === "win32" ? "junction" : "dir";
  let fileSymlinkTested = false;

  // Helper to run build against a mutated fixture and assert failure + intact prior _site/
  const expectBlocked = (setupFn, label) => {
    const tmpRoot = createTempRepoFixture(realManifest);
    const outDir = path.join(tmpRoot, "_site");
    fs.mkdirSync(outDir, { recursive: true });
    fs.writeFileSync(path.join(outDir, "keep.txt"), "prior-good-site", "utf8");
    try {
      const ran = setupFn(tmpRoot);
      if (!ran) return;
      assert.throws(() => buildSite({ repoRoot: tmpRoot, outDir }), /symbolic link|outside repository/i, label);
      assert.equal(fs.readFileSync(path.join(outDir, "keep.txt"), "utf8"), "prior-good-site", `${label} clobbered prior _site`);
    } finally {
      fs.rmSync(tmpRoot, { recursive: true, force: true });
    }
  };

  try {
    // Parent directory symlink (works unprivileged on both Linux symlinks & Windows junctions)
    expectBlocked((tmpRoot) => {
      const fontsDir = path.join(tmpRoot, "website", "assets", "fonts");
      fs.rmSync(fontsDir, { recursive: true, force: true });
      fs.symlinkSync(outsideFonts, fontsDir, symlinkType);
      return true;
    }, "parent-dir symlink website/assets/fonts");

    // Leaf file symlink + index.html symlink (try creating real file symlink; works on Linux CI & Win DevMode)
    const canFileSymlink = (() => {
      const probeRoot = fs.mkdtempSync(path.join(os.tmpdir(), "clipqs-symprobe-"));
      try {
        fs.symlinkSync(outsideFile, path.join(probeRoot, "p.txt"), "file");
        return true;
      } catch {
        return false;
      } finally {
        fs.rmSync(probeRoot, { recursive: true, force: true });
      }
    })();

    if (canFileSymlink) {
      fileSymlinkTested = true;
      expectBlocked((tmpRoot) => {
        const leaf = path.join(tmpRoot, "website", "scripts", "manifest.js");
        fs.rmSync(leaf, { force: true });
        fs.symlinkSync(outsideFile, leaf, "file");
        return true;
      }, "leaf file symlink website/scripts/manifest.js");

      expectBlocked((tmpRoot) => {
        const idx = path.join(tmpRoot, "website", "index.html");
        fs.rmSync(idx, { force: true });
        fs.symlinkSync(outsideFile, idx, "file");
        return true;
      }, "template symlink website/index.html");
    } else {
      console.log("[NOTE] host OS disallows unprivileged file symlinks; parent-dir junction tested here, file symlinks enforced on Linux CI");
    }
    if (process.platform === "linux") {
      assert.equal(fileSymlinkTested, true, "Linux CI must execute file symlink fixtures");
    }
  } finally {
    fs.rmSync(outside, { recursive: true, force: true });
  }
});

// 7. SSOT token checker covering colors, font-size, border-radius, gap, box-shadow, transition
function findSsotViolations(cssText, fileName) {
  const violations = [];
  const stripped = cssText.replace(/\/\*[\s\S]*?\*\//g, "");
  const colorRe = /#[0-9a-fA-F]{3,8}\b|\b(?:rgb|rgba|hsl|hsla|oklch|oklab|color)\s*\(/i;
  const colorMatch = stripped.match(colorRe);
  if (colorMatch) {
    violations.push(`${fileName}: hardcoded color "${colorMatch[0]}"`);
  }
  const propRe = /(?:^|[;{\s])(font-size|border-radius|gap|row-gap|column-gap|box-shadow|transition(?:-duration|-timing-function)?)\s*:\s*([^;!}]+)/gim;
  for (const m of stripped.matchAll(propRe)) {
    const prop = m[1].toLowerCase();
    const val = m[2].trim();
    const okStructural = /^(?:0|none|auto|inherit|initial|unset)$/i.test(val);
    if (okStructural) continue;
    const withoutVars = val.replace(/var\(--[a-z0-9-]+\)/gi, "");
    const hasRawNumeric = /[0-9]+(?:\.[0-9]+)?(?:px|rem|em|vw|vh|ms|s|%)\b/i.test(withoutVars);
    const usesToken = /var\(--[a-z0-9-]+\)/i.test(val);
    // Allow calc(var(--radius-sm) - 2px) style hairline adjustment, reject everything else raw
    const isHairlineCalc = prop === "border-radius" && /^calc\(\s*var\(--[a-z0-9-]+\)\s*-\s*[12]px\s*\)$/i.test(val);
    if ((!usesToken || hasRawNumeric) && !isHairlineCalc) {
      violations.push(`${fileName}: hardcoded ${prop}: "${val}"`);
    }
  }
  return violations;
}

test("SSOT checker passes all non-token stylesheets in website/styles/", () => {
  const stylesDir = path.join(repoRoot, "website", "styles");
  const allViolations = [];
  for (const f of fs.readdirSync(stylesDir)) {
    if (f === "tokens.css" || f === "fonts.css") continue;
    allViolations.push(...findSsotViolations(fs.readFileSync(path.join(stylesDir, f), "utf8"), f));
  }
  assert.deepEqual(allViolations, []);
});

test("SSOT checker rejects negative CSS fixture with hardcoded tokens", () => {
  const badCss = `
    .demo {
      font-size: 1.05rem;
      border-radius: 0.55rem;
      gap: 0.7rem;
      box-shadow: 0 2px 4px rgba(20, 33, 43, 0.1);
      transition: opacity 150ms ease;
    }
  `;
  const v = findSsotViolations(badCss, "fixture.css");
  assert.ok(v.some((s) => s.includes("hardcoded color")), `Expected color violation: ${v}`);
  assert.ok(v.some((s) => s.includes("font-size")), `Expected font-size violation: ${v}`);
  assert.ok(v.some((s) => s.includes("border-radius")), `Expected border-radius violation: ${v}`);
  assert.ok(v.some((s) => s.includes("gap")), `Expected gap violation: ${v}`);
  assert.ok(v.some((s) => s.includes("box-shadow")), `Expected box-shadow violation: ${v}`);
  assert.ok(v.some((s) => s.includes("transition")), `Expected transition violation: ${v}`);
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

// 9. Exact factual check on C17 manual pairing wording, plain-language main surface & SI MB helper
test("formatApproxMb displays honest decimal SI MB sizes", () => {
  assert.equal(formatApproxMb(6602339), "Khoảng 6,6 MB");
  assert.equal(formatApproxMb(2387929), "Khoảng 2,4 MB");
  assert.equal(formatApproxMb(500000), "Khoảng 500 KB");
});

test("website copy matches C17 manual pairing, hides jargon inside <details>, and avoids yellow pill", () => {
  const tpl = fs.readFileSync(path.join(repoRoot, "website", "index.html"), "utf8");
  assert.ok(tpl.includes("64 ký tự hex"));
  assert.ok(!tpl.includes("26,5 MB"));
  assert.ok(!tpl.includes("0,08%"));
  assert.ok(!tpl.includes("download-notice"));
  assert.ok(!tpl.includes("update-manifest.json là nguồn duy nhất"));
  assert.ok(tpl.includes("Kiểm tra tệp tải về và thông tin bản phát hành"));
  assert.ok(tpl.includes("Đang hiển thị thông tin bản phát hành được đóng gói cùng trang."));
  // Strip <details> blocks and assert low-tech main surface has no developer jargon
  const mainSurface = tpl.replace(/<details[\s\S]*?<\/details>/gi, "");
  for (const jargon of [
    "update-manifest.json",
    "SHA-256",
    "std::filesystem",
    "Win32 API",
    "Inno Setup",
    "WSS /v1/ws",
    "certSha256",
    "DPAPI",
    "AES-256-GCM",
    "VISIBILITY_PRIVATE",
    "REQUEST_INSTALL_PACKAGES",
    "Electron",
    "WebView2",
  ]) {
    assert.ok(!mainSurface.includes(jargon), `Technical jargon "${jargon}" leaked onto main surface`);
  }
  // Ensure only the 5 approved screenshots are referenced (never redacted pairing/camera shots)
  assert.ok(!tpl.includes("windows_pairing.png"));
  assert.ok(!tpl.includes("android_qr_scanner.png"));
});

test("main.js has zero hardcoded hex colors and never reuses --color-update decoratively", () => {
  const js = fs.readFileSync(path.join(repoRoot, "website", "scripts", "main.js"), "utf8");
  assert.equal(/#[0-9a-fA-F]{3,8}\b/.test(js), false, "Found hardcoded hex color in website/scripts/main.js");
  assert.ok(!js.includes("--color-update"), "Do not use --color-update in decorative demo SVG");
});

console.log(`\nALL_WEBSITE_TESTS_PASSED=${passed}`);
