/*
 * Pure, zero-dependency manifest validator shared between website/build-site.mjs (Node)
 * and website/scripts/manifest.js (Browser).
 * Fail-closed: rejects invalid schema, unsafe URLs, traversal, decimal/negative integers,
 * and platform/version/asset mismatches.
 */

const ALLOWED_ORIGIN = "https://github.com";
const ALLOWED_PATH_PREFIX = "/codevcn/clipboard-quick-send/releases/download/";
const SHA256_RE = /^[0-9a-f]{64}$/i;
const SEMVER_RE = /^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$/;
const MAX_PACKAGE_BYTES = 200 * 1024 * 1024;
const MAX_NOTES_LEN = 320;

function isPositiveSafeInt(val) {
  return typeof val === "number" && Number.isSafeInteger(val) && val > 0;
}

function hasTraversalOrBadEncoding(rawPath) {
  if (rawPath.includes("..") || rawPath.includes("\\")) return true;
  let decoded = rawPath;
  try {
    decoded = decodeURIComponent(rawPath);
  } catch {
    return true;
  }
  if (decoded.includes("..") || decoded.includes("\\") || /[\u0000-\u001f\u007f]/.test(decoded)) {
    return true;
  }
  // Reject double-encoded traversal attempts such as %252e%252e
  try {
    const twice = decodeURIComponent(decoded);
    if (twice !== decoded && (twice.includes("..") || twice.includes("\\"))) {
      return true;
    }
  } catch {
    return true;
  }
  return false;
}

export function validateDownloadUrl(rawUrl, platform, version) {
  if (typeof rawUrl !== "string" || rawUrl.trim() !== rawUrl || rawUrl.length === 0) {
    return { ok: false, error: "downloadUrl must be a non-empty trimmed string" };
  }
  if (/\s/.test(rawUrl) || hasTraversalOrBadEncoding(rawUrl)) {
    return { ok: false, error: "downloadUrl contains whitespace, bad encoding, or traversal" };
  }

  let parsed;
  try {
    parsed = new URL(rawUrl);
  } catch {
    return { ok: false, error: "downloadUrl is not a valid URL" };
  }

  if (parsed.protocol !== "https:") {
    return { ok: false, error: "downloadUrl must use https:" };
  }
  if (parsed.origin !== ALLOWED_ORIGIN || parsed.hostname !== "github.com") {
    return { ok: false, error: "downloadUrl host must be github.com" };
  }
  if (parsed.username !== "" || parsed.password !== "") {
    return { ok: false, error: "downloadUrl must not contain credentials" };
  }
  if (parsed.port !== "") {
    return { ok: false, error: "downloadUrl must not specify a custom port" };
  }
  if (parsed.search !== "" || parsed.hash !== "") {
    return { ok: false, error: "downloadUrl must not contain query or hash" };
  }
  if (!parsed.pathname.startsWith(ALLOWED_PATH_PREFIX)) {
    return { ok: false, error: "downloadUrl must stay under repo releases/download/" };
  }

  const remainder = parsed.pathname.slice(ALLOWED_PATH_PREFIX.length);
  const parts = remainder.split("/");
  if (parts.length !== 2 || !parts[0] || !parts[1]) {
    return { ok: false, error: "downloadUrl must match /releases/download/<tag>/<asset>" };
  }

  const [tag, assetName] = parts;
  const expectedTags =
    platform === "windows"
      ? new Set([`v${version}`, `windows-v${version}`])
      : new Set([`v${version}`, `android-v${version}`]);
  if (!expectedTags.has(tag)) {
    return {
      ok: false,
      error: `release tag "${tag}" does not match ${platform} version "${version}"`,
    };
  }

  const expectedAsset =
    platform === "windows"
      ? `ClipboardQuickSend-Setup-${version}-win64.exe`
      : "app-release.apk";
  if (assetName !== expectedAsset) {
    return {
      ok: false,
      error: `asset "${assetName}" does not match expected "${expectedAsset}"`,
    };
  }

  return { ok: true, url: parsed.href, tag, assetName };
}

function validatePlatformEntry(entry, platform) {
  const errors = [];
  if (!entry || typeof entry !== "object" || Array.isArray(entry)) {
    return { errors: [`${platform}: entry must be an object`] };
  }

  const versionKey = platform === "windows" ? "version" : "versionName";
  const rawVersion = entry[versionKey];
  if (typeof rawVersion !== "string" || !SEMVER_RE.test(rawVersion.trim()) || rawVersion.trim() !== rawVersion) {
    errors.push(`${platform}.${versionKey}: invalid semver`);
  }

  const versionCode = platform === "android" ? entry.versionCode : null;
  if (platform === "android" && !isPositiveSafeInt(versionCode)) {
    errors.push("android.versionCode: must be a positive safe integer");
  }

  if (!isPositiveSafeInt(entry.sizeBytes) || entry.sizeBytes > MAX_PACKAGE_BYTES) {
    errors.push(`${platform}.sizeBytes: must be a positive safe integer <= ${MAX_PACKAGE_BYTES}`);
  }

  if (typeof entry.sha256 !== "string" || !SHA256_RE.test(entry.sha256)) {
    errors.push(`${platform}.sha256: must be exactly 64 hex characters`);
  }

  let urlCheck = { ok: false };
  if (typeof rawVersion === "string" && SEMVER_RE.test(rawVersion)) {
    urlCheck = validateDownloadUrl(entry.downloadUrl, platform, rawVersion);
    if (!urlCheck.ok) {
      errors.push(`${platform}.downloadUrl: ${urlCheck.error}`);
    }
  }

  let notes = "";
  if (entry.notes !== undefined) {
    if (typeof entry.notes !== "string") {
      errors.push(`${platform}.notes: must be a string when present`);
    } else if (entry.notes.length > MAX_NOTES_LEN) {
      errors.push(`${platform}.notes: exceeds max length ${MAX_NOTES_LEN}`);
    } else {
      notes = entry.notes.trim();
    }
  }

  if (errors.length > 0) return { errors };

  return {
    errors: [],
    value: {
      version: rawVersion,
      versionCode,
      downloadUrl: urlCheck.url,
      tag: urlCheck.tag,
      assetName: urlCheck.assetName,
      sha256: entry.sha256.toLowerCase(),
      sizeBytes: entry.sizeBytes,
      notes,
    },
  };
}

export function validateManifestDetailed(raw) {
  if (!raw || typeof raw !== "object" || Array.isArray(raw)) {
    return { ok: false, errors: ["manifest must be a JSON object"] };
  }
  const errors = [];
  if (raw.schemaVersion !== 1) {
    errors.push("schemaVersion must equal 1");
  }
  if (raw.minProtocolVersion !== undefined && !isPositiveSafeInt(raw.minProtocolVersion)) {
    errors.push("minProtocolVersion must be a positive safe integer");
  }

  const winRes = validatePlatformEntry(raw.windows, "windows");
  const andRes = validatePlatformEntry(raw.android, "android");
  errors.push(...winRes.errors, ...andRes.errors);

  if (errors.length > 0) {
    return { ok: false, errors };
  }
  return {
    ok: true,
    value: {
      schemaVersion: 1,
      minProtocolVersion: raw.minProtocolVersion ?? 1,
      windows: winRes.value,
      android: andRes.value,
    },
  };
}

export function validateManifest(raw) {
  const res = validateManifestDetailed(raw);
  return res.ok ? res.value : null;
}

export function formatBytes(bytes) {
  const mib = bytes / (1024 * 1024);
  if (mib >= 1) {
    return `${mib.toFixed(2).replace(".", ",")} MiB (${bytes.toLocaleString("en-US")} bytes)`;
  }
  return `${(bytes / 1024).toFixed(1).replace(".", ",")} KiB (${bytes.toLocaleString("en-US")} bytes)`;
}

export function buildVerifyCommands(windows, android) {
  return [
    "# Windows (PowerShell)",
    `Get-FileHash -Algorithm SHA256 .\\${windows.assetName}`,
    `# Khớp: ${windows.sha256}`,
    "",
    "# Android — Linux",
    `sha256sum ./${android.assetName}`,
    "# Android — macOS",
    `shasum -a 256 ./${android.assetName}`,
    "# Android — Windows (PowerShell)",
    `Get-FileHash -Algorithm SHA256 .\\${android.assetName}`,
    `# Khớp: ${android.sha256}`,
  ].join("\n");
}
