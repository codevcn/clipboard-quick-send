/*
 * Zero-dependency site assembler (pure Node.js built-ins).
 * - Validates update-manifest.json via shared ./scripts/manifest-validator.js (fail closed!).
 * - Copies ONLY an explicit per-file allowlist (never recursive directory copy).
 * - Syncs <meta name="theme-color"> directly from --color-ink-surface in styles/tokens.css.
 * - Replaces HTML placeholders in a single pass with a callback (safe for $, $&, $$).
 * - Validates every source path component (parent dirs + leaf) via lstat and realpath inside repoRoot.
 * - Replaces _site/ via staged replacement with backup rollback on rename failure.
 */

import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import {
  buildVerifyCommands,
  formatApproxMb,
  formatBytes,
  validateManifestDetailed,
} from "./scripts/manifest-validator.js";

const DEFAULT_WEBSITE_DIR = path.dirname(fileURLToPath(import.meta.url));
const DEFAULT_REPO_ROOT = path.resolve(DEFAULT_WEBSITE_DIR, "..");

export const ALLOWLIST_ENTRIES = [
  { src: "website/404.html", dst: "404.html" },
  { src: "website/styles/tokens.css", dst: "styles/tokens.css" },
  { src: "website/styles/fonts.css", dst: "styles/fonts.css" },
  { src: "website/styles/base.css", dst: "styles/base.css" },
  { src: "website/styles/components.css", dst: "styles/components.css" },
  { src: "website/styles/sections.css", dst: "styles/sections.css" },
  { src: "website/scripts/main.js", dst: "scripts/main.js" },
  { src: "website/scripts/flow-demo.js", dst: "scripts/flow-demo.js" },
  { src: "website/scripts/not-found.js", dst: "scripts/not-found.js" },
  { src: "website/scripts/vendor/anime.esm.min.js", dst: "scripts/vendor/anime.esm.min.js" },
  { src: "website/scripts/vendor/ANIMEJS-LICENSE.md", dst: "scripts/vendor/ANIMEJS-LICENSE.md" },
  { src: "website/scripts/manifest.js", dst: "scripts/manifest.js" },
  { src: "website/scripts/manifest-validator.js", dst: "scripts/manifest-validator.js" },
  { src: "website/scripts/motion.js", dst: "scripts/motion.js" },
  { src: "website/assets/fonts/be-vietnam-pro-400-latin.woff2", dst: "assets/fonts/be-vietnam-pro-400-latin.woff2" },
  { src: "website/assets/fonts/be-vietnam-pro-400-vietnamese.woff2", dst: "assets/fonts/be-vietnam-pro-400-vietnamese.woff2" },
  { src: "website/assets/fonts/be-vietnam-pro-500-latin.woff2", dst: "assets/fonts/be-vietnam-pro-500-latin.woff2" },
  { src: "website/assets/fonts/be-vietnam-pro-500-vietnamese.woff2", dst: "assets/fonts/be-vietnam-pro-500-vietnamese.woff2" },
  { src: "website/assets/fonts/be-vietnam-pro-600-latin.woff2", dst: "assets/fonts/be-vietnam-pro-600-latin.woff2" },
  { src: "website/assets/fonts/be-vietnam-pro-600-vietnamese.woff2", dst: "assets/fonts/be-vietnam-pro-600-vietnamese.woff2" },
  { src: "website/assets/fonts/be-vietnam-pro-700-latin.woff2", dst: "assets/fonts/be-vietnam-pro-700-latin.woff2" },
  { src: "website/assets/fonts/be-vietnam-pro-700-vietnamese.woff2", dst: "assets/fonts/be-vietnam-pro-700-vietnamese.woff2" },
  { src: "website/assets/fonts/bricolage-grotesque-latin.woff2", dst: "assets/fonts/bricolage-grotesque-latin.woff2" },
  { src: "website/assets/fonts/BRICOLAGE-GROTESQUE-OFL.txt", dst: "assets/fonts/BRICOLAGE-GROTESQUE-OFL.txt" },
  { src: "website/assets/fonts/OFL.txt", dst: "assets/fonts/OFL.txt" },
  { src: "branding/logo.svg", dst: "assets/branding/logo.svg" },
  { src: "branding/dist/logo-app-tile.svg", dst: "assets/branding/logo-app-tile.svg" },
  { src: "evidence/screenshots/windows_main_connected.png", dst: "assets/screenshots/windows_main_connected.png" },
  { src: "evidence/screenshots/windows_main.png", dst: "assets/screenshots/windows_main.png" },
  { src: "evidence/screenshots/windows_settings.png", dst: "assets/screenshots/windows_settings.png" },
  { src: "evidence/screenshots/android_main_connected.png", dst: "assets/screenshots/android_main_connected.png" },
  { src: "evidence/screenshots/android_settings.png", dst: "assets/screenshots/android_settings.png" },
  { src: "update-manifest.json", dst: "update-manifest.json" },
];

function escapeHtml(value) {
  return String(value)
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;");
}

function sha256File(filePath) {
  return crypto.createHash("sha256").update(fs.readFileSync(filePath)).digest("hex");
}

function extractThemeColor(tokensCss) {
  const m = tokensCss.match(/--color-ink-surface:\s*(#[0-9a-fA-F]{6})\s*;/);
  if (!m) {
    throw new Error("Could not extract --color-ink-surface hex color from website/styles/tokens.css");
  }
  return m[1].toUpperCase();
}

function listFilesRecursive(dir, baseDir = dir) {
  const out = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    const stat = fs.lstatSync(full);
    if (stat.isSymbolicLink()) {
      throw new Error(`Refusing symlink in site output: ${full}`);
    }
    if (stat.isDirectory()) {
      out.push(...listFilesRecursive(full, baseDir));
    } else if (stat.isFile()) {
      out.push(path.relative(baseDir, full).replaceAll("\\", "/"));
    }
  }
  return out.sort();
}

function isInsideDir(realRoot, realTarget) {
  const rel = path.relative(realRoot, realTarget);
  return rel !== "" && !rel.startsWith("..") && !path.isAbsolute(rel);
}

export function resolveSafeRepoFile(repoRoot, relPath) {
  if (
    typeof relPath !== "string" ||
    relPath.length === 0 ||
    relPath.includes("\\") ||
    relPath.includes("\0") ||
    relPath.startsWith("/")
  ) {
    throw new Error(`Invalid repository relative path: ${relPath}`);
  }
  const parts = relPath.split("/");
  if (parts.some((seg) => seg === "" || seg === "." || seg === "..")) {
    throw new Error(`Unsafe repository relative path: ${relPath}`);
  }

  const realRoot = fs.realpathSync(repoRoot);
  let cur = repoRoot;
  for (let i = 0; i < parts.length; i++) {
    cur = path.join(cur, parts[i]);
    let st;
    try {
      st = fs.lstatSync(cur);
    } catch {
      throw new Error(`Missing source path: ${relPath}`);
    }
    if (st.isSymbolicLink()) {
      throw new Error(`Refusing symbolic link in source path: ${relPath} (at "${parts.slice(0, i + 1).join("/")}")`);
    }
    const isLeaf = i === parts.length - 1;
    if (isLeaf && !st.isFile()) {
      throw new Error(`Source path must be a regular file: ${relPath}`);
    }
    if (!isLeaf && !st.isDirectory()) {
      throw new Error(`Source parent path must be a directory: ${parts.slice(0, i + 1).join("/")}`);
    }
  }

  const realFile = fs.realpathSync(cur);
  if (!isInsideDir(realRoot, realFile)) {
    throw new Error(`Source path resolves outside repository root: ${relPath}`);
  }
  return realFile;
}

function copyAllowlistedFile(repoRoot, tmpDir, entry) {
  const srcPath = resolveSafeRepoFile(repoRoot, entry.src);
  const dstPath = path.join(tmpDir, ...entry.dst.split("/"));
  fs.mkdirSync(path.dirname(dstPath), { recursive: true });
  fs.copyFileSync(srcPath, dstPath);
}

export function buildSite({ repoRoot = DEFAULT_REPO_ROOT, outDir = path.join(repoRoot, "_site") } = {}) {
  const manifestPath = resolveSafeRepoFile(repoRoot, "update-manifest.json");
  const manifestRaw = fs.readFileSync(manifestPath, "utf8");
  let manifestJson;
  try {
    manifestJson = JSON.parse(manifestRaw);
  } catch (err) {
    throw new Error(`Invalid JSON in update-manifest.json: ${err.message}`);
  }

  const check = validateManifestDetailed(manifestJson);
  if (!check.ok) {
    throw new Error(`Manifest validation failed:\n- ${check.errors.join("\n- ")}`);
  }
  const manifest = check.value;
  const win = manifest.windows;
  const and = manifest.android;

  const tokensPath = resolveSafeRepoFile(repoRoot, "website/styles/tokens.css");
  const themeColor = extractThemeColor(fs.readFileSync(tokensPath, "utf8"));

  const verifyCommands = buildVerifyCommands(win, and);
  const embeddedManifest = {
    schemaVersion: manifest.schemaVersion,
    minProtocolVersion: manifest.minProtocolVersion,
    windows: {
      version: win.version,
      downloadUrl: win.downloadUrl,
      sha256: win.sha256,
      sizeBytes: win.sizeBytes,
      notes: win.notes,
    },
    android: {
      versionName: and.version,
      versionCode: and.versionCode,
      downloadUrl: and.downloadUrl,
      sha256: and.sha256,
      sizeBytes: and.sizeBytes,
      notes: and.notes,
    },
  };

  const replacements = Object.assign(Object.create(null), {
    __THEME_COLOR__: escapeHtml(themeColor),
    __WINDOWS_URL__: escapeHtml(win.downloadUrl),
    __WINDOWS_VER__: escapeHtml(`v${win.version}`),
    __WINDOWS_VER_PLAIN__: escapeHtml(`Phiên bản ${win.version}`),
    __WINDOWS_SIZE_PLAIN__: escapeHtml(formatApproxMb(win.sizeBytes)),
    __WINDOWS_META__: escapeHtml(`Windows 10/11 (x64) · Inno Setup · ${formatBytes(win.sizeBytes)}`),
    __WINDOWS_NOTES__: escapeHtml(win.notes),
    __WINDOWS_SHA__: escapeHtml(win.sha256),
    __ANDROID_URL__: escapeHtml(and.downloadUrl),
    __ANDROID_VER__: escapeHtml(`v${and.version}`),
    __ANDROID_VER_PLAIN__: escapeHtml(`Phiên bản ${and.version}`),
    __ANDROID_SIZE_PLAIN__: escapeHtml(formatApproxMb(and.sizeBytes)),
    __ANDROID_META__: escapeHtml(
      `Android 8–16 (API 26–36) · build ${and.versionCode} · ${formatBytes(and.sizeBytes)}`
    ),
    __ANDROID_NOTES__: escapeHtml(and.notes),
    __ANDROID_SHA__: escapeHtml(and.sha256),
    __VERIFY_COMMANDS__: escapeHtml(verifyCommands),
    __MANIFEST_JSON__: JSON.stringify(embeddedManifest).replaceAll("</", "<\\/"),
  });

  const templatePath = resolveSafeRepoFile(repoRoot, "website/index.html");
  const template = fs.readFileSync(templatePath, "utf8");
  const seenTokens = new Set();
  // Single-pass callback replacement: immune to $, $&, $$, and token-like substrings in notes!
  const html = template.replace(/__[A-Z0-9_]+__/g, (token) => {
    if (!Object.prototype.hasOwnProperty.call(replacements, token)) {
      throw new Error(`Unknown HTML placeholder: ${token}`);
    }
    seenTokens.add(token);
    return replacements[token];
  });
  for (const requiredToken of Object.keys(replacements)) {
    if (!seenTokens.has(requiredToken)) {
      throw new Error(`Expected HTML placeholder missing from template: ${requiredToken}`);
    }
  }

  // Stage into a fresh temp directory; only replace outDir after full inventory verification.
  const tmpDir = path.join(path.dirname(outDir), `.${path.basename(outDir)}.tmp-${process.pid}`);
  fs.rmSync(tmpDir, { recursive: true, force: true });
  fs.mkdirSync(tmpDir, { recursive: true });
  try {
    const expectedFiles = new Set(["index.html"]);
    for (const entry of ALLOWLIST_ENTRIES) {
      copyAllowlistedFile(repoRoot, tmpDir, entry);
      expectedFiles.add(entry.dst);
    }

    fs.writeFileSync(path.join(tmpDir, "index.html"), html, "utf8");

    const actualFiles = listFilesRecursive(tmpDir);
    const expectedSorted = [...expectedFiles].sort();
    if (
      actualFiles.length !== expectedSorted.length ||
      actualFiles.some((f, i) => f !== expectedSorted[i])
    ) {
      throw new Error(
        `Artifact inventory mismatch!\nExpected: ${expectedSorted.join(", ")}\nActual: ${actualFiles.join(", ")}`
      );
    }

    // Staged replacement with backup rollback (preserves previous outDir if rename fails).
    const backupDir = path.join(path.dirname(outDir), `.${path.basename(outDir)}.bak-${process.pid}`);
    fs.rmSync(backupDir, { recursive: true, force: true });
    const hadOut = fs.existsSync(outDir);
    if (hadOut) {
      fs.renameSync(outDir, backupDir);
    }
    try {
      fs.renameSync(tmpDir, outDir);
    } catch (renameErr) {
      if (hadOut && fs.existsSync(backupDir) && !fs.existsSync(outDir)) {
        fs.renameSync(backupDir, outDir);
      }
      throw renameErr;
    }
    if (hadOut) {
      fs.rmSync(backupDir, { recursive: true, force: true });
    }

    const inventory = actualFiles.map((rel) => {
      const full = path.join(outDir, ...rel.split("/"));
      return { path: rel, sizeBytes: fs.statSync(full).size, sha256: sha256File(full) };
    });

    return { windows: win, android: and, themeColor, inventory };
  } catch (err) {
    fs.rmSync(tmpDir, { recursive: true, force: true });
    throw err;
  }
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  const result = buildSite();
  console.log(
    `Built _site/ cleanly (Windows v${result.windows.version} | Android v${result.android.version} | theme ${result.themeColor} | ${result.inventory.length} allowlisted files)`
  );
  if (process.argv.includes("--print-inventory")) {
    for (const item of result.inventory) {
      console.log(`${item.sha256}  ${String(item.sizeBytes).padStart(7, " ")}  ${item.path}`);
    }
  }
}
