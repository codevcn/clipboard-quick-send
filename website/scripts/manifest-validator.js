/*
 * Pure, zero-dependency manifest validator shared between website/build-site.mjs (Node)
 * and website/scripts/manifest.js (Browser).
 * Fail-closed: rejects invalid schema, unsafe URLs, traversal, decimal/negative integers,
 * and platform/version/asset mismatches.
 */

const ALLOWED_ORIGIN = "https://github.com";
const ALLOWED_PATH_PREFIX = "/codevcn/clipboard-quick-send/releases/download/";
const SHA256_RE = /^[0-9a-f]{64}$/i;
// Strict RFC SemVer 2.0.0 (no leading zeros in numeric identifiers, no empty/dot-bounded prerelease tags).
const SEMVER_RE =
  /^(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)(?:-(?:0|[1-9]\d*|\d*[a-zA-Z-][0-9a-zA-Z-]*)(?:\.(?:0|[1-9]\d*|\d*[a-zA-Z-][0-9a-zA-Z-]*))*)?$/;
const MAX_VERSION_LEN = 64;
const MAX_PACKAGE_BYTES = 200 * 1024 * 1024;
const MAX_NOTES_LEN = 320;

function isPositiveSafeInt(val) {
  return typeof val === "number" && Number.isSafeInteger(val) && val > 0;
}

function isValidVersion(val) {
  return (
    typeof val === "string" &&
    val.length > 0 &&
    val.length <= MAX_VERSION_LEN &&
    val.trim() === val &&
    SEMVER_RE.test(val)
  );
}

export function validateDownloadUrl(rawUrl, platform, version) {
  if (typeof rawUrl !== "string" || rawUrl.length === 0) {
    return { ok: false, error: "downloadUrl must be a non-empty string" };
  }
  if (!isValidVersion(version)) {
    return { ok: false, error: "version must be valid SemVer 2.0.0" };
  }
  const expectedAsset =
    platform === "windows"
      ? `ClipboardQuickSend-Setup-${version}-win64.exe`
      : "app-release.apk";
  const prefix = platform === "windows" ? "windows" : "android";
  const canonicalCandidates = new Map([
    [`${ALLOWED_ORIGIN}${ALLOWED_PATH_PREFIX}v${version}/${expectedAsset}`, `v${version}`],
    [
      `${ALLOWED_ORIGIN}${ALLOWED_PATH_PREFIX}${prefix}-v${version}/${expectedAsset}`,
      `${prefix}-v${version}`,
    ],
  ]);

  // Compare exact raw string BEFORE URL parser normalization so :443, empty ?, empty #, empty @,
  // encoded traversal, extra slashes, credentials, and uppercase hosts are all rejected outright.
  const matchedTag = canonicalCandidates.get(rawUrl);
  if (!matchedTag) {
    return {
      ok: false,
      error: "downloadUrl must exactly match a canonical GitHub release asset URL",
    };
  }

  return { ok: true, url: rawUrl, tag: matchedTag, assetName: expectedAsset };
}

function validatePlatformEntry(entry, platform) {
  const errors = [];
  if (!entry || typeof entry !== "object" || Array.isArray(entry)) {
    return { errors: [`${platform}: entry must be an object`] };
  }

  const versionKey = platform === "windows" ? "version" : "versionName";
  const rawVersion = entry[versionKey];
  if (!isValidVersion(rawVersion)) {
    errors.push(`${platform}.${versionKey}: invalid strict SemVer 2.0.0`);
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
  if (isValidVersion(rawVersion)) {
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

export function formatApproxMb(bytes) {
  const mb = bytes / 1_000_000;
  if (mb >= 1) {
    return `Khoảng ${mb.toFixed(1).replace(".", ",")} MB`;
  }
  const kb = Math.max(1, Math.round(bytes / 1000));
  return `Khoảng ${kb} KB`;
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
