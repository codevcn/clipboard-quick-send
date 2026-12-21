/*
 * Automated Cloudflare Pages deployment script for Clipboard Quick Send website (pure Node.js built-ins).
 * - Runs website/tests/verify-site.mjs (unless --skip-tests).
 * - Rebuilds _site/ via build-site.mjs explicit allowlist and records expected file sizes.
 * - Reads CLOUDFLARE_ACCOUNT_ID and CLOUDFLARE_API_TOKEN from process env or --credentials-file
 *   (or CLOUDFLARE_CREDENTIALS_FILE env var), NEVER printing or persisting secrets.
 * - Uploads _site/ using `npx --yes wrangler@4 pages deploy` because `cf` CLI 1.2.0 does not
 *   support Legacy Pages (`"Legacy Pages is not supported in cf"`).
 * - Removes `.wrangler/` only if this run created it (unless --keep-wrangler-cache).
 * - Verifies deployment status via `cf pages deployments list` (if available) and live HTTP checks.
 *
 * Usage:
 *   node website/deploy-cloudflare-pages.mjs [options]
 *
 * Options:
 *   --project-name <name>       Cloudflare Pages project name (default: clipboard-quick-send)
 *   --branch <branch>           Target branch (default: main)
 *   --credentials-file <path>   File containing CLOUDFLARE_ACCOUNT_ID / CLOUDFLARE_API_TOKEN
 *   --production-url <url>      Production base URL for HTTP checks
 *                               (default: https://clipboard-quick-send.pages.dev)
 *   --commit-dirty <true|false> Override git dirty detection
 *   --skip-tests                Skip running website/tests/verify-site.mjs
 *   --skip-verify               Skip post-deploy cf list and live HTTP checks
 *   --keep-wrangler-cache       Keep newly created .wrangler/ cache directory
 *   --dry-run                   Run tests + build + config/credential check without deploying
 *   -h, --help                  Show this help message
 */

import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildSite } from "./build-site.mjs";

const WEBSITE_DIR = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(WEBSITE_DIR, "..");
const SITE_DIR = path.join(REPO_ROOT, "_site");

export const DEFAULT_PROJECT_NAME = "clipboard-quick-send";
export const DEFAULT_BRANCH = "main";
export const DEFAULT_PRODUCTION_URL = "https://clipboard-quick-send.pages.dev";
const WRANGLER_PACKAGE_SPEC = "wrangler@4";
const CREDENTIAL_KEYS = ["CLOUDFLARE_ACCOUNT_ID", "CLOUDFLARE_API_TOKEN"];

function timestamp() {
  return new Date().toISOString();
}

function logInfo(msg) {
  console.log(`[${timestamp()}] [INFO] ${msg}`);
}

function logWarn(msg) {
  console.warn(`[${timestamp()}] [WARN] ${msg}`);
}

function logError(msg) {
  console.error(`[${timestamp()}] [ERROR] ${msg}`);
}

function printHelp() {
  console.log(`Usage: node website/deploy-cloudflare-pages.mjs [options]

Options:
  --project-name <name>       Cloudflare Pages project name (default: ${DEFAULT_PROJECT_NAME})
  --branch <branch>           Target branch (default: ${DEFAULT_BRANCH})
  --credentials-file <path>   File with CLOUDFLARE_ACCOUNT_ID / CLOUDFLARE_API_TOKEN
                              (fallback env: CLOUDFLARE_CREDENTIALS_FILE)
  --production-url <url>      Production base URL for live HTTP checks
                              (default: ${DEFAULT_PRODUCTION_URL})
  --commit-dirty <true|false> Override automatic git dirty check
  --skip-tests                Skip website/tests/verify-site.mjs
  --skip-verify               Skip post-deploy cf status and live HTTP checks
  --keep-wrangler-cache       Keep .wrangler/ if created during this run
  --dry-run                   Run tests, build _site/, and validate config without uploading
  -h, --help                  Show help`);
}

function validateProjectName(name) {
  if (!/^[a-z0-9][a-z0-9-]*$/.test(name)) {
    throw new Error(
      `Invalid --project-name "${name}". Must start with [a-z0-9] and contain only [a-z0-9-].`
    );
  }
  return name;
}

function validateBranch(branch) {
  if (!/^[A-Za-z0-9._/-]+$/.test(branch) || branch.startsWith("-") || branch.includes("..")) {
    throw new Error(`Invalid --branch "${branch}".`);
  }
  return branch;
}

function validateProductionUrl(rawUrl) {
  let parsed;
  try {
    parsed = new URL(rawUrl);
  } catch {
    throw new Error(`Invalid --production-url "${rawUrl}".`);
  }
  if (parsed.protocol !== "https:") {
    throw new Error(`--production-url must use https:// (got "${rawUrl}").`);
  }
  if (parsed.username || parsed.password || parsed.search || parsed.hash) {
    throw new Error(`--production-url must not include credentials, query, or hash.`);
  }
  return rawUrl.replace(/\/+$/, "");
}

export function parseCliArgs(argv) {
  const opts = {
    projectName: DEFAULT_PROJECT_NAME,
    branch: DEFAULT_BRANCH,
    credentialsFile: "",
    productionUrl: DEFAULT_PRODUCTION_URL,
    explicitProductionUrl: false,
    commitDirty: null,
    skipTests: false,
    skipVerify: false,
    keepWranglerCache: false,
    dryRun: false,
    help: false,
  };

  const valueFlags = new Set([
    "--project-name",
    "--branch",
    "--credentials-file",
    "--production-url",
    "--commit-dirty",
  ]);

  for (let i = 0; i < argv.length; i++) {
    const raw = argv[i];
    if (raw === "-h" || raw === "--help") {
      opts.help = true;
      continue;
    }
    if (raw === "--skip-tests") {
      opts.skipTests = true;
      continue;
    }
    if (raw === "--skip-verify") {
      opts.skipVerify = true;
      continue;
    }
    if (raw === "--keep-wrangler-cache") {
      opts.keepWranglerCache = true;
      continue;
    }
    if (raw === "--dry-run") {
      opts.dryRun = true;
      continue;
    }

    const eqIdx = raw.indexOf("=");
    const flag = eqIdx >= 0 ? raw.slice(0, eqIdx) : raw;
    if (!valueFlags.has(flag)) {
      throw new Error(`Unknown argument: ${raw}`);
    }
    let val;
    if (eqIdx >= 0) {
      val = raw.slice(eqIdx + 1);
    } else {
      if (i + 1 >= argv.length || argv[i + 1].startsWith("--")) {
        throw new Error(`Missing value for ${flag}`);
      }
      val = argv[++i];
    }
    if (!val) {
      throw new Error(`Empty value for ${flag}`);
    }

    if (flag === "--project-name") opts.projectName = val;
    else if (flag === "--branch") opts.branch = val;
    else if (flag === "--credentials-file") opts.credentialsFile = val;
    else if (flag === "--production-url") {
      opts.productionUrl = val;
      opts.explicitProductionUrl = true;
    }
    else if (flag === "--commit-dirty") {
      if (val !== "true" && val !== "false") {
        throw new Error(`--commit-dirty must be "true" or "false" (got "${val}").`);
      }
      opts.commitDirty = val === "true";
    }
  }

  opts.projectName = validateProjectName(opts.projectName);
  opts.branch = validateBranch(opts.branch);
  opts.productionUrl = validateProductionUrl(opts.productionUrl);
  return opts;
}

export function parseCredentialsText(text) {
  const result = {};
  const cleaned = text.replace(/^\uFEFF/, "");
  for (const rawLine of cleaned.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line || line.startsWith("#")) continue;
    const m = line.match(/^([A-Za-z_][A-Za-z0-9_]*)\s*[:=]\s*(.*)$/);
    if (!m) continue;
    const key = m[1];
    if (!CREDENTIAL_KEYS.includes(key)) continue;
    let value = m[2].trim();
    if (
      value.length >= 2 &&
      ((value.startsWith('"') && value.endsWith('"')) ||
        (value.startsWith("'") && value.endsWith("'")))
    ) {
      value = value.slice(1, -1).trim();
    }
    if (!value) {
      throw new Error(`Credential key ${key} is present but empty in credentials file.`);
    }
    result[key] = value;
  }
  return result;
}

export function redactSecrets(text, secretValues) {
  let out = String(text ?? "");
  for (const secret of secretValues) {
    if (!secret) continue;
    out = out.replaceAll(secret, "<REDACTED>");
    const encoded = encodeURIComponent(secret);
    if (encoded !== secret) {
      out = out.replaceAll(encoded, "<REDACTED>");
    }
  }
  return out;
}

export function loadCredentials({ credentialsFile, env = process.env }) {
  const values = {
    CLOUDFLARE_ACCOUNT_ID: (env.CLOUDFLARE_ACCOUNT_ID ?? "").trim(),
    CLOUDFLARE_API_TOKEN: (env.CLOUDFLARE_API_TOKEN ?? "").trim(),
  };
  const sources = {
    CLOUDFLARE_ACCOUNT_ID: values.CLOUDFLARE_ACCOUNT_ID ? "env" : null,
    CLOUDFLARE_API_TOKEN: values.CLOUDFLARE_API_TOKEN ? "env" : null,
  };

  const filePath = (credentialsFile || env.CLOUDFLARE_CREDENTIALS_FILE || "").trim();
  const needsFile = !values.CLOUDFLARE_ACCOUNT_ID || !values.CLOUDFLARE_API_TOKEN;

  if (needsFile && filePath) {
    const resolved = path.resolve(filePath);
    if (!fs.existsSync(resolved) || !fs.statSync(resolved).isFile()) {
      throw new Error(`Credentials file not found or not a regular file: ${resolved}`);
    }
    const parsed = parseCredentialsText(fs.readFileSync(resolved, "utf8"));
    for (const key of CREDENTIAL_KEYS) {
      if (!values[key] && parsed[key]) {
        values[key] = parsed[key];
        sources[key] = "file";
      }
    }
  }

  const missing = CREDENTIAL_KEYS.filter((k) => !values[k]);
  return { values, sources, missing, usedFile: Boolean(needsFile && filePath) };
}

function resolveNodeBinSibling(relSegments) {
  const candidate = path.join(path.dirname(process.execPath), ...relSegments);
  return fs.existsSync(candidate) ? candidate : null;
}

function resolveNpxInvocation() {
  const npxCli = resolveNodeBinSibling(["node_modules", "npm", "bin", "npx-cli.js"]);
  if (npxCli) {
    return { command: process.execPath, prefixArgs: [npxCli], shell: false };
  }
  return {
    command: process.platform === "win32" ? "npx.cmd" : "npx",
    prefixArgs: [],
    shell: process.platform === "win32",
  };
}

function resolveCfInvocation() {
  const directCf = resolveNodeBinSibling(["node_modules", "cf", "bin", "cf"]);
  if (directCf) {
    return { command: process.execPath, prefixArgs: [directCf], shell: false };
  }
  const probe = spawnSync(process.platform === "win32" ? "cf.exe" : "cf", ["--version"], {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
    shell: false,
  });
  if (probe.status === 0) {
    return {
      command: process.platform === "win32" ? "cf.exe" : "cf",
      prefixArgs: [],
      shell: false,
    };
  }
  return null;
}

function detectGitMetadata(repoRoot, commitDirtyOverride) {
  let commitHash = null;
  const rev = spawnSync("git", ["rev-parse", "HEAD"], {
    cwd: repoRoot,
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
    shell: false,
  });
  if (rev.status === 0) {
    const sha = (rev.stdout ?? "").trim();
    if (/^[0-9a-f]{40}$/i.test(sha)) {
      commitHash = sha;
    }
  }

  let commitDirty = commitDirtyOverride;
  if (commitDirty === null) {
    const st = spawnSync("git", ["status", "--porcelain"], {
      cwd: repoRoot,
      encoding: "utf8",
      stdio: ["ignore", "pipe", "pipe"],
      shell: false,
    });
    commitDirty = st.status === 0 ? (st.stdout ?? "").trim().length > 0 : true;
  }
  return { commitHash, commitDirty };
}

function collectExpectedSizes(siteDir, relPaths) {
  const map = new Map();
  for (const rel of relPaths) {
    const full = path.join(siteDir, ...rel.split("/"));
    if (fs.existsSync(full) && fs.statSync(full).isFile()) {
      map.set(rel, fs.statSync(full).size);
    }
  }
  return map;
}

function extractDeploymentUrl(output, projectName) {
  const escaped = projectName.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  const re = new RegExp(`https://[a-z0-9-]+\\.${escaped}\\.pages\\.dev`, "i");
  const m = output.match(re);
  return m ? m[0] : null;
}

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

async function fetchWithRetry(url, expect, attempts = 3) {
  let lastError = "";
  for (let i = 1; i <= attempts; i++) {
    try {
      const resp = await fetch(url, {
        method: "GET",
        redirect: "follow",
        cache: "no-store",
        headers: {
          "Cache-Control": "no-cache",
          "Accept-Encoding": "identity",
        },
        signal: AbortSignal.timeout(15000),
      });
      const buf = Buffer.from(await resp.arrayBuffer());
      const contentType = resp.headers.get("content-type") ?? "";
      const statusOk = resp.status === expect.status;
      const typeOk = !expect.contentTypePart || contentType.toLowerCase().includes(expect.contentTypePart);
      const sizeOk = expect.size === undefined || buf.length === expect.size;

      if (statusOk && typeOk && sizeOk) {
        if (expect.validateBody) {
          const bodyErr = expect.validateBody(buf);
          if (!bodyErr) {
            return { ok: true, status: resp.status, size: buf.length, contentType, attempt: i };
          }
          lastError = bodyErr;
        } else {
          return { ok: true, status: resp.status, size: buf.length, contentType, attempt: i };
        }
      } else {
        lastError = `status=${resp.status} (exp ${expect.status}), len=${buf.length} (exp ${expect.size ?? "any"}), ct="${contentType}"`;
      }
    } catch (err) {
      lastError = err instanceof Error ? err.message : String(err);
    }

    if (i < attempts) {
      await sleep(2000);
    }
  }
  return { ok: false, error: lastError };
}

function checkCfDeploymentsList({ cfInv, projectName, deploymentUrl, branch, childEnv, secrets }) {
  if (!cfInv) {
    logWarn("`cf` CLI not found; skipping `cf pages deployments list` confirmation.");
    return { skipped: true, ok: true };
  }
  const args = [
    ...cfInv.prefixArgs,
    "pages",
    "deployments",
    "list",
    "--project-name",
    projectName,
    "--per-page",
    "3",
  ];
  const res = spawnSync(cfInv.command, args, {
    cwd: REPO_ROOT,
    env: childEnv,
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
    shell: cfInv.shell,
  });
  if (res.status !== 0) {
    const errText = redactSecrets((res.stderr || res.stdout || "").trim(), secrets);
    return { skipped: false, ok: false, error: `cf exited ${res.status}: ${errText}` };
  }
  let list;
  try {
    list = JSON.parse(res.stdout);
  } catch (err) {
    return {
      skipped: false,
      ok: false,
      error: `Could not parse cf JSON output: ${redactSecrets(String(err), secrets)}`,
    };
  }
  const items = Array.isArray(list) ? list : Array.isArray(list?.result) ? list.result : [];
  if (items.length === 0) {
    return { skipped: false, ok: false, error: "cf returned zero deployments." };
  }
  const target =
    (deploymentUrl && items.find((d) => d.url === deploymentUrl)) || items[0];
  const stageName = target?.latest_stage?.name ?? "unknown";
  const stageStatus = target?.latest_stage?.status ?? "unknown";
  const ok =
    stageName === "deploy" &&
    stageStatus === "success" &&
    (branch !== DEFAULT_BRANCH || target?.environment === "production");
  return {
    skipped: false,
    ok,
    id: target?.id ?? null,
    shortId: target?.short_id ?? null,
    url: target?.url ?? null,
    environment: target?.environment ?? null,
    stage: `${stageName}:${stageStatus}`,
    createdOn: target?.created_on ?? null,
    error: ok ? null : `Unexpected latest deployment state (${stageName}:${stageStatus}, env=${target?.environment})`,
  };
}

async function verifyLiveHttp({ baseUrl, deploymentUrl, expectedSizes, siteDir }) {
  const checks = [];
  if (expectedSizes.has("index.html")) {
    const localTitle =
      fs.readFileSync(path.join(siteDir, "index.html"), "utf8").match(/<title>([^<]+)<\/title>/)?.[1] ?? "";
    const validateIndex = (buf) => {
      if (!localTitle) return null;
      return buf.toString("utf8").includes(localTitle)
        ? null
        : `missing expected <title> "${localTitle}"`;
    };
    if (baseUrl) {
      checks.push({
        label: "production /",
        url: `${baseUrl}/`,
        expect: {
          status: 200,
          contentTypePart: "text/html",
          size: expectedSizes.get("index.html"),
          validateBody: validateIndex,
        },
      });
    }
    if (deploymentUrl && deploymentUrl !== baseUrl) {
      checks.push({
        label: "deployment /",
        url: `${deploymentUrl}/`,
        expect: {
          status: 200,
          contentTypePart: "text/html",
          size: expectedSizes.get("index.html"),
          validateBody: validateIndex,
        },
      });
    }
  }
  const assetBase = baseUrl || deploymentUrl;
  if (assetBase && expectedSizes.has("assets/fonts/bricolage-grotesque-latin.woff2")) {
    checks.push({
      label: "brand font",
      url: `${assetBase}/assets/fonts/bricolage-grotesque-latin.woff2`,
      expect: {
        status: 200,
        contentTypePart: "font/woff2",
        size: expectedSizes.get("assets/fonts/bricolage-grotesque-latin.woff2"),
      },
    });
  }
  if (assetBase && expectedSizes.has("update-manifest.json")) {
    const localManifest = JSON.parse(
      fs.readFileSync(path.join(siteDir, "update-manifest.json"), "utf8")
    );
    checks.push({
      label: "update-manifest.json",
      url: `${assetBase}/update-manifest.json`,
      expect: {
        status: 200,
        contentTypePart: "application/json",
        size: expectedSizes.get("update-manifest.json"),
        validateBody: (buf) => {
          try {
            const remote = JSON.parse(buf.toString("utf8"));
            if (remote?.windows?.version !== localManifest?.windows?.version) {
              return `windows.version mismatch (${remote?.windows?.version} != ${localManifest?.windows?.version})`;
            }
            if (remote?.android?.versionName !== localManifest?.android?.versionName) {
              return `android.versionName mismatch (${remote?.android?.versionName} != ${localManifest?.android?.versionName})`;
            }
            return null;
          } catch (err) {
            return `invalid JSON: ${err instanceof Error ? err.message : String(err)}`;
          }
        },
      },
    });
  }
  if (assetBase && expectedSizes.has("404.html")) {
    checks.push({
      label: "static 404.html",
      url: `${assetBase}/__clipqs-deploy-check-404__`,
      expect: {
        status: 404,
        contentTypePart: "text/html",
        size: expectedSizes.get("404.html"),
      },
    });
  }

  let allOk = true;
  for (const check of checks) {
    const res = await fetchWithRetry(check.url, check.expect);
    if (res.ok) {
      logInfo(`HTTP PASS [${check.label}] GET ${check.url} -> ${res.status} (${res.size} B, ${res.contentType}, try ${res.attempt})`);
    } else {
      allOk = false;
      logError(`HTTP FAIL [${check.label}] GET ${check.url} -> ${res.error}`);
    }
  }
  return allOk;
}

async function main() {
  let opts;
  try {
    opts = parseCliArgs(process.argv.slice(2));
  } catch (err) {
    logError(err instanceof Error ? err.message : String(err));
    printHelp();
    process.exit(1);
  }

  if (opts.help) {
    printHelp();
    return;
  }

  logInfo(`Starting Cloudflare Pages deploy (project=${opts.projectName}, branch=${opts.branch}, dryRun=${opts.dryRun})`);

  // 1. Regression & SSOT checks
  if (!opts.skipTests) {
    logInfo("Running website/tests/verify-site.mjs...");
    const testRes = spawnSync(process.execPath, [path.join(WEBSITE_DIR, "tests", "verify-site.mjs")], {
      cwd: REPO_ROOT,
      stdio: "inherit",
      shell: false,
    });
    if (testRes.status !== 0) {
      throw new Error(`verify-site.mjs failed with exit code ${testRes.status ?? "unknown"}`);
    }
  } else {
    logWarn("Skipping website/tests/verify-site.mjs (--skip-tests).");
  }

  // 2. Build allowlisted _site/
  const buildResult = buildSite({ repoRoot: REPO_ROOT, outDir: SITE_DIR });
  logInfo(
    `Built _site/ cleanly (Windows v${buildResult.windows.version} | Android v${buildResult.android.version} | theme ${buildResult.themeColor} | ${buildResult.inventory.length} files)`
  );
  const expectedSizes = collectExpectedSizes(SITE_DIR, [
    "index.html",
    "404.html",
    "update-manifest.json",
    "assets/fonts/bricolage-grotesque-latin.woff2",
  ]);

  // 3. Credentials (redacted everywhere)
  const creds = loadCredentials({ credentialsFile: opts.credentialsFile });
  const secretValues = [creds.values.CLOUDFLARE_ACCOUNT_ID, creds.values.CLOUDFLARE_API_TOKEN];
  if (creds.missing.length > 0) {
    const msg = `Missing Cloudflare credentials: ${creds.missing.join(", ")}. Pass --credentials-file <path> or set environment variables.`;
    if (opts.dryRun) {
      logWarn(`${msg} (allowed in --dry-run)`);
    } else {
      throw new Error(msg);
    }
  } else {
    logInfo(
      `Credentials ready (CLOUDFLARE_ACCOUNT_ID: ${creds.sources.CLOUDFLARE_ACCOUNT_ID}, CLOUDFLARE_API_TOKEN: ${creds.sources.CLOUDFLARE_API_TOKEN}, values redacted).`
    );
  }

  // 4. Git metadata
  const gitMeta = detectGitMetadata(REPO_ROOT, opts.commitDirty);
  const npxInv = resolveNpxInvocation();
  const wranglerArgs = [
    ...npxInv.prefixArgs,
    "--yes",
    WRANGLER_PACKAGE_SPEC,
    "pages",
    "deploy",
    SITE_DIR,
    `--project-name=${opts.projectName}`,
    `--branch=${opts.branch}`,
    `--commit-dirty=${gitMeta.commitDirty ? "true" : "false"}`,
  ];
  if (gitMeta.commitHash) {
    wranglerArgs.push(`--commit-hash=${gitMeta.commitHash}`);
  }

  logInfo(
    `Using ${WRANGLER_PACKAGE_SPEC} pages deploy (cf CLI 1.2.0 does not support Legacy Pages). commitDirty=${gitMeta.commitDirty}${gitMeta.commitHash ? `, commitHash=${gitMeta.commitHash.slice(0, 8)}` : ""}`
  );

  if (opts.dryRun) {
    const printableArgs = wranglerArgs
      .filter((a) => !a.includes("npx-cli.js"))
      .map((a) => (a === SITE_DIR ? "_site" : a));
    logInfo(`[DRY-RUN] Would run: npx ${printableArgs.join(" ")}`);
    logInfo(`[DRY-RUN] Would verify: ${opts.productionUrl}/ (plus manifest, font, static 404.html)`);
    logInfo("[DRY-RUN] Completed cleanly without uploading.");
    return;
  }

  // 5. Upload _site/ via wrangler@4 (transient env; clean .wrangler/ only if created by us)
  const wranglerDir = path.join(REPO_ROOT, ".wrangler");
  const wranglerExistedBefore = fs.existsSync(wranglerDir);
  const childEnv = {
    ...process.env,
    CLOUDFLARE_ACCOUNT_ID: creds.values.CLOUDFLARE_ACCOUNT_ID,
    CLOUDFLARE_API_TOKEN: creds.values.CLOUDFLARE_API_TOKEN,
    WRANGLER_HIDE_BANNER: "true",
  };

  let deploymentUrl = null;
  try {
    const deployRes = spawnSync(npxInv.command, wranglerArgs, {
      cwd: REPO_ROOT,
      env: childEnv,
      encoding: "utf8",
      stdio: ["ignore", "pipe", "pipe"],
      shell: npxInv.shell,
    });
    const combined = redactSecrets(`${deployRes.stdout ?? ""}\n${deployRes.stderr ?? ""}`, secretValues);
    for (const line of combined.split(/\r?\n/)) {
      if (line.trim()) console.log(line);
    }
    if (deployRes.status !== 0) {
      throw new Error(`wrangler pages deploy failed with exit code ${deployRes.status ?? "unknown"}`);
    }
    deploymentUrl = extractDeploymentUrl(combined, opts.projectName);
    logInfo(`Upload succeeded${deploymentUrl ? `: ${deploymentUrl}` : "."}`);

    // 6. Post-deploy verification
    if (!opts.skipVerify) {
      const cfInv = resolveCfInvocation();
      const cfStatus = checkCfDeploymentsList({
        cfInv,
        projectName: opts.projectName,
        deploymentUrl,
        branch: opts.branch,
        childEnv,
        secrets: secretValues,
      });
      if (!cfStatus.skipped) {
        if (cfStatus.ok) {
          logInfo(
            `cf status PASS: id=${cfStatus.shortId} env=${cfStatus.environment} stage=${cfStatus.stage} url=${cfStatus.url}`
          );
        } else {
          throw new Error(`cf status FAIL: ${cfStatus.error}`);
        }
      }

      const verifyProdUrl =
        opts.branch === DEFAULT_BRANCH || opts.explicitProductionUrl ? opts.productionUrl : null;
      const httpOk = await verifyLiveHttp({
        baseUrl: verifyProdUrl,
        deploymentUrl,
        expectedSizes,
        siteDir: SITE_DIR,
      });
      if (!httpOk) {
        throw new Error("One or more live HTTP verification checks failed.");
      }
    } else {
      logWarn("Skipping post-deploy verification (--skip-verify).");
    }
  } finally {
    delete childEnv.CLOUDFLARE_ACCOUNT_ID;
    delete childEnv.CLOUDFLARE_API_TOKEN;
    if (!opts.keepWranglerCache && !wranglerExistedBefore && fs.existsSync(wranglerDir)) {
      fs.rmSync(wranglerDir, { recursive: true, force: true });
      logInfo("Cleaned up temporary .wrangler/ cache created by this run.");
    }
  }

  const targetLabel =
    opts.branch === DEFAULT_BRANCH || opts.explicitProductionUrl
      ? `production=${opts.productionUrl}`
      : `branch=${opts.branch}`;
  logInfo(`DEPLOY_COMPLETE ${targetLabel}${deploymentUrl ? ` deployment=${deploymentUrl}` : ""}`);
}

const isDirectRun =
  Boolean(process.argv[1]) &&
  path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);

if (isDirectRun) {
  main().catch((err) => {
    logError(err instanceof Error ? err.message : String(err));
    process.exit(1);
  });
}
