/*
 * Local static preview server for Clipboard Quick Send website (pure Node.js built-ins).
 * - Automatically validates update-manifest.json and builds _site/ via build-site.mjs before serving.
 * - Binds strictly to 127.0.0.1 (auto-falls back to a free port if the requested port is busy).
 * - Logs detailed startup info and every HTTP request with timestamp, status, size, and latency.
 * - Opens the default browser once the server is listening (disable with --no-open).
 * - Listens for 'w' / 'W' to reopen the browser, and 'q' / 'Q' or Ctrl+C (SIGINT/SIGTERM) for graceful shutdown.
 *
 * Usage:
 *   node website/serve-site.mjs [--port 8080] [--no-build] [--no-open]
 */

import { spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildSite } from "./build-site.mjs";

const WEBSITE_DIR = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(WEBSITE_DIR, "..");
const SITE_DIR = path.join(REPO_ROOT, "_site");

const MIME_TYPES = Object.freeze({
  ".html": "text/html; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".mjs": "text/javascript; charset=utf-8",
  ".json": "application/json; charset=utf-8",
  ".svg": "image/svg+xml",
  ".png": "image/png",
  ".jpg": "image/jpeg",
  ".jpeg": "image/jpeg",
  ".webp": "image/webp",
  ".ico": "image/x-icon",
  ".woff2": "font/woff2",
  ".txt": "text/plain; charset=utf-8",
});

function timestamp() {
  const now = new Date();
  const pad = (n) => String(n).padStart(2, "0");
  return `${pad(now.getHours())}:${pad(now.getMinutes())}:${pad(now.getSeconds())}`;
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

function formatSize(bytes) {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(2)} MB`;
}

function parseArgs(argv) {
  let port = 8080;
  let shouldBuild = true;
  let shouldOpen = true;

  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === "--no-build") {
      shouldBuild = false;
    } else if (arg === "--no-open") {
      shouldOpen = false;
    } else if (arg === "--port") {
      const next = argv[++i];
      const parsed = Number(next);
      if (!Number.isInteger(parsed) || parsed < 0 || parsed > 65535) {
        throw new Error(`Giá trị --port không hợp lệ: ${next ?? "(thiếu)"}`);
      }
      port = parsed;
    } else if (arg.startsWith("--port=")) {
      const val = arg.slice("--port=".length);
      const parsed = Number(val);
      if (!Number.isInteger(parsed) || parsed < 0 || parsed > 65535) {
        throw new Error(`Giá trị --port không hợp lệ: ${val}`);
      }
      port = parsed;
    } else if (arg === "--help" || arg === "-h") {
      console.log("Cach dung: node website/serve-site.mjs [--port 8080] [--no-build] [--no-open]");
      process.exit(0);
    } else {
      throw new Error(`Tham số không được hỗ trợ: ${arg}`);
    }
  }

  return { port, shouldBuild, shouldOpen };
}

function resolveSafeSitePath(siteRoot, urlPathname) {
  let decoded;
  try {
    decoded = decodeURIComponent(urlPathname);
  } catch {
    return { status: "bad_request" };
  }
  if (decoded.includes("\0") || decoded.includes("\\")) {
    return { status: "forbidden" };
  }

  let rel = decoded.replace(/^\/+/, "");
  if (rel === "" || rel.endsWith("/")) {
    rel += "index.html";
  }

  const segments = rel.split("/");
  if (segments.some((s) => s === "" || s === "." || s === "..")) {
    return { status: "forbidden" };
  }

  let realRoot;
  try {
    realRoot = fs.realpathSync(siteRoot);
  } catch {
    return { status: "missing" };
  }

  let cur = siteRoot;
  for (let i = 0; i < segments.length; i++) {
    cur = path.join(cur, segments[i]);
    let st;
    try {
      st = fs.lstatSync(cur);
    } catch {
      return { status: "missing" };
    }
    if (st.isSymbolicLink()) {
      return { status: "forbidden" };
    }
    if (i < segments.length - 1 && !st.isDirectory()) {
      return { status: "missing" };
    }
    if (i === segments.length - 1 && st.isDirectory()) {
      // Redirect-free index lookup for subdirectories
      const idx = path.join(cur, "index.html");
      try {
        const idxStat = fs.lstatSync(idx);
        if (idxStat.isSymbolicLink() || !idxStat.isFile()) return { status: "missing" };
        cur = idx;
      } catch {
        return { status: "missing" };
      }
    } else if (i === segments.length - 1 && !st.isFile()) {
      return { status: "missing" };
    }
  }

  const realTarget = fs.realpathSync(cur);
  const relFromRoot = path.relative(realRoot, realTarget);
  if (relFromRoot === "" || relFromRoot.startsWith("..") || path.isAbsolute(relFromRoot)) {
    return { status: "forbidden" };
  }

  return { status: "ok", filePath: realTarget };
}

function openBrowser(url) {
  try {
    let cmd;
    let args;
    if (process.platform === "win32") {
      cmd = "rundll32.exe";
      args = ["url.dll,FileProtocolHandler", url];
    } else if (process.platform === "darwin") {
      cmd = "open";
      args = [url];
    } else {
      cmd = "xdg-open";
      args = [url];
    }
    const child = spawn(cmd, args, {
      detached: true,
      stdio: "ignore",
      windowsHide: true,
    });
    child.on("error", (err) => {
      logWarn(`Không tự mở được trình duyệt (${err.message}). Hãy tự mở: ${url}`);
    });
    child.unref();
    logInfo(`Đã gửi yêu cầu mở trình duyệt mặc định: ${url}`);
  } catch (err) {
    logWarn(`Không tự mở được trình duyệt (${err.message}). Hãy tự mở: ${url}`);
  }
}

function createStaticServer(siteRoot) {
  const notFoundPath = path.join(siteRoot, "404.html");

  return http.createServer((req, res) => {
    const startNs = process.hrtime.bigint();
    const method = (req.method || "GET").toUpperCase();
    const rawUrl = req.url || "/";

    const finishLog = (statusCode, bytesSent = 0) => {
      const elapsedMs = Number(process.hrtime.bigint() - startNs) / 1e6;
      const line = `${method} ${rawUrl} -> ${statusCode} (${formatSize(bytesSent)}, ${elapsedMs.toFixed(1)} ms)`;
      if (statusCode >= 400) {
        logWarn(line);
      } else {
        logInfo(line);
      }
    };

    if (method !== "GET" && method !== "HEAD") {
      const body = Buffer.from("Method Not Allowed\n", "utf8");
      res.writeHead(405, {
        "Content-Type": "text/plain; charset=utf-8",
        "Content-Length": body.length,
        "Cache-Control": "no-store",
        Allow: "GET, HEAD",
      });
      res.end(method === "HEAD" ? undefined : body);
      finishLog(405, body.length);
      return;
    }

    let pathname = "/";
    try {
      const qIdx = rawUrl.indexOf("?");
      const hIdx = rawUrl.indexOf("#");
      const cut =
        qIdx === -1 ? hIdx : hIdx === -1 ? qIdx : Math.min(qIdx, hIdx);
      const rawPath = cut === -1 ? rawUrl : rawUrl.slice(0, cut);
      if (!rawPath.startsWith("/")) {
        throw new Error("Invalid request target");
      }
      pathname = rawPath;
    } catch {
      const body = Buffer.from("Bad Request\n", "utf8");
      res.writeHead(400, {
        "Content-Type": "text/plain; charset=utf-8",
        "Content-Length": body.length,
        "Cache-Control": "no-store",
      });
      res.end(method === "HEAD" ? undefined : body);
      finishLog(400, body.length);
      return;
    }

    const resolved = resolveSafeSitePath(siteRoot, pathname);
    if (resolved.status === "bad_request" || resolved.status === "forbidden") {
      const code = resolved.status === "bad_request" ? 400 : 403;
      const body = Buffer.from(code === 400 ? "Bad Request\n" : "Forbidden\n", "utf8");
      res.writeHead(code, {
        "Content-Type": "text/plain; charset=utf-8",
        "Content-Length": body.length,
        "Cache-Control": "no-store",
      });
      res.end(method === "HEAD" ? undefined : body);
      finishLog(code, body.length);
      return;
    }

    if (resolved.status === "missing") {
      // Mirror Cloudflare Pages static 404.html handling
      if (fs.existsSync(notFoundPath)) {
        const body = fs.readFileSync(notFoundPath);
        res.writeHead(404, {
          "Content-Type": "text/html; charset=utf-8",
          "Content-Length": body.length,
          "Cache-Control": "no-store",
        });
        res.end(method === "HEAD" ? undefined : body);
        finishLog(404, body.length);
        return;
      }
      const body = Buffer.from("Not Found\n", "utf8");
      res.writeHead(404, {
        "Content-Type": "text/plain; charset=utf-8",
        "Content-Length": body.length,
        "Cache-Control": "no-store",
      });
      res.end(method === "HEAD" ? undefined : body);
      finishLog(404, body.length);
      return;
    }

    try {
      const data = fs.readFileSync(resolved.filePath);
      const ext = path.extname(resolved.filePath).toLowerCase();
      const contentType = MIME_TYPES[ext] || "application/octet-stream";
      res.writeHead(200, {
        "Content-Type": contentType,
        "Content-Length": data.length,
        "Cache-Control": "no-store",
        "X-Content-Type-Options": "nosniff",
      });
      res.end(method === "HEAD" ? undefined : data);
      finishLog(200, data.length);
    } catch (err) {
      logError(`Không đọc được tệp ${resolved.filePath}: ${err.message}`);
      const body = Buffer.from("Internal Server Error\n", "utf8");
      res.writeHead(500, {
        "Content-Type": "text/plain; charset=utf-8",
        "Content-Length": body.length,
        "Cache-Control": "no-store",
      });
      res.end(method === "HEAD" ? undefined : body);
      finishLog(500, body.length);
    }
  });
}

function listenWithFallback(server, preferredPort) {
  return new Promise((resolve, reject) => {
    const onError = (err) => {
      if (err && err.code === "EADDRINUSE" && preferredPort !== 0) {
        logWarn(`Cổng ${preferredPort} đang được dùng — đang tự chọn một cổng trống khác...`);
        server.removeListener("error", onError);
        server.listen(0, "127.0.0.1", () => resolve(server.address()));
        return;
      }
      reject(err);
    };
    server.once("error", onError);
    server.listen(preferredPort, "127.0.0.1", () => {
      server.removeListener("error", onError);
      resolve(server.address());
    });
  });
}

async function main() {
  const { port, shouldBuild, shouldOpen } = parseArgs(process.argv.slice(2));

  console.log("==============================================================");
  console.log("  Clipboard Quick Send — Local Website Preview Server");
  console.log("==============================================================");

  if (shouldBuild) {
    logInfo("Đang kiểm tra update-manifest.json và đóng gói lại _site/...");
    const built = buildSite({ repoRoot: REPO_ROOT, outDir: SITE_DIR });
    logInfo(
      `Build thành công: Windows v${built.windows.version} | Android v${built.android.version} | theme ${built.themeColor} | ${built.inventory.length} tệp allowlist`
    );
  } else {
    if (!fs.existsSync(SITE_DIR)) {
      throw new Error("Không tìm thấy thư mục _site/. Hãy bỏ cờ --no-build hoặc chạy website/build-site.mjs trước.");
    }
    logWarn("Bỏ qua bước build (--no-build) — đang phục vụ bản _site/ hiện có.");
  }

  const server = createStaticServer(SITE_DIR);
  const sockets = new Set();
  server.on("connection", (socket) => {
    sockets.add(socket);
    socket.on("close", () => sockets.delete(socket));
  });

  const addr = await listenWithFallback(server, port);
  if (!addr || typeof addr === "string") {
    throw new Error("Không lấy được địa chỉ lắng nghe của server.");
  }
  const url = `http://127.0.0.1:${addr.port}/`;

  logInfo(`Server đã sẵn sàng tại: ${url}`);
  logInfo(`Thư mục đang phục vụ:   ${SITE_DIR}`);
  logInfo("Phản hồi kèm Cache-Control: no-store để kiểm tra UI mới nhất.");
  logInfo("Hỗ trợ xem thử trang lỗi 404.html (vd: mở một đường dẫn không tồn tại).");
  console.log("--------------------------------------------------------------");
  logInfo("Phím tắt: 'w' mở lại trình duyệt | 'q' hoặc 'Ctrl+C' dừng server an toàn.");
  console.log("--------------------------------------------------------------");

  if (shouldOpen) {
    openBrowser(url);
  } else {
    logInfo("Chế độ --no-open: không tự mở trình duyệt.");
  }

  let shuttingDown = false;
  let forceTimer = null;

  const restoreStdin = () => {
    try {
      if (process.stdin.isTTY && typeof process.stdin.setRawMode === "function") {
        process.stdin.setRawMode(false);
      }
      process.stdin.removeListener("data", onStdinData);
      process.stdin.pause();
    } catch {
      // Ignore cleanup errors on already-closed stdin
    }
  };

  const shutdown = (reason) => {
    if (shuttingDown) return;
    shuttingDown = true;
    logInfo(`Đang dừng server an toàn (${reason})...`);
    restoreStdin();

    if (typeof server.closeIdleConnections === "function") {
      server.closeIdleConnections();
    }

    forceTimer = setTimeout(() => {
      if (sockets.size > 0) {
        logWarn(`Đang đóng ${sockets.size} kết nối keep-alive còn mở...`);
        for (const s of sockets) {
          s.destroy();
        }
      }
    }, 1000);
    forceTimer.unref();

    server.close((err) => {
      if (forceTimer) clearTimeout(forceTimer);
      if (err) {
        logError(`Lỗi khi đóng server: ${err.message}`);
        process.exit(1);
      }
      logInfo("Đã đóng server an toàn. Tạm biệt!");
      process.exit(0);
    });
  };

  const onStdinData = (chunk) => {
    const text = chunk.toString("utf8");
    if (text.includes("\u0003")) {
      shutdown("nhấn Ctrl+C");
      return;
    }
    const lower = text.toLowerCase();
    if (lower.includes("q")) {
      shutdown("nhấn phím 'q'");
      return;
    }
    if (lower.includes("w")) {
      logInfo("Đã nhấn phím 'w' — đang mở lại website trên trình duyệt...");
      openBrowser(url);
    }
  };

  process.on("SIGINT", () => shutdown("tín hiệu SIGINT / Ctrl+C"));
  process.on("SIGTERM", () => shutdown("tín hiệu SIGTERM"));
  process.on("SIGHUP", () => shutdown("tín hiệu SIGHUP"));

  try {
    if (process.stdin.isTTY && typeof process.stdin.setRawMode === "function") {
      process.stdin.setRawMode(true);
    }
    process.stdin.resume();
    process.stdin.on("data", onStdinData);
  } catch (err) {
    logWarn(`Không bật được chế độ đọc phím trực tiếp (${err.message}); dùng Ctrl+C để dừng.`);
  }
}

main().catch((err) => {
  logError(err && err.stack ? err.message : String(err));
  process.exit(1);
});
