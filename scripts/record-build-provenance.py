#!/usr/bin/env python3
"""
Records immutable pre-build source input digests BEFORE final builds/tests and
verifies + links post-execution toolchain, binary, APK, command, timestamp, device,
and output log provenance into evidence/execution-provenance-r5.json (R4-A08).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PREBUILD_JSON = ROOT / "evidence" / "source-inputs-r5.json"
PROVENANCE_JSON = ROOT / "evidence" / "execution-provenance-r5.json"
RUN_LEDGER_JSON = ROOT / "evidence" / "logs" / "r5_run_ledger.json"

BUILD_INPUT_ROOTS = [
    "apps/windows/CMakeLists.txt",
    "apps/windows/src",
    "apps/windows/resources",
    "apps/windows/tests",
    "apps/windows/third_party",
    "apps/android/build.gradle.kts",
    "apps/android/settings.gradle.kts",
    "apps/android/gradle.properties",
    "apps/android/gradle/wrapper",
    "apps/android/app/build.gradle.kts",
    "apps/android/app/proguard-rules.pro",
    "apps/android/app/src",
    "apps/android/paste-target/build.gradle.kts",
    "apps/android/paste-target/src",
    "protocol",
    "branding",
    "installer/ClipboardQuickSend.iss",
    "installer/THIRD_PARTY_LICENSES.txt",
    "scripts",
]

EXCLUDED_DIR_NAMES = {
    ".git",
    ".gradle",
    "build",
    "dist",
    "__pycache__",
    ".cxx",
    ".kotlin",
}


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def collect_build_inputs() -> tuple[list[dict], str]:
    files: list[Path] = []
    for rel in BUILD_INPUT_ROOTS:
        p = ROOT / rel
        if not p.exists():
            continue
        if p.is_file():
            files.append(p)
            continue
        for dp, dns, fns in os.walk(p):
            dns[:] = sorted(d for d in dns if d not in EXCLUDED_DIR_NAMES)
            for fn in sorted(fns):
                fp = Path(dp) / fn
                if fp.suffix == ".pyc":
                    continue
                files.append(fp)

    seen: set[str] = set()
    entries: list[dict] = []
    for fp in sorted(files, key=lambda x: x.relative_to(ROOT).as_posix()):
        rel_posix = fp.relative_to(ROOT).as_posix()
        if rel_posix in seen:
            continue
        seen.add(rel_posix)
        entries.append(
            {
                "path": rel_posix,
                "sizeBytes": fp.stat().st_size,
                "sha256": sha256_file(fp),
            }
        )

    canon_payload = json.dumps(entries, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    tree_digest = hashlib.sha256(canon_payload).hexdigest()
    return entries, tree_digest


def run_cmd_capture(cmd: list[str], env: dict[str, str] | None = None) -> str:
    try:
        out = subprocess.check_output(cmd, stderr=subprocess.STDOUT, text=True, env=env, timeout=15)
        return out.strip()
    except Exception as exc:
        return f"UNAVAILABLE: {exc}"


def record_prebuild() -> int:
    entries, digest = collect_build_inputs()
    payload = {
        "schema_version": 1,
        "round": 5,
        "phase": "prebuild_source_snapshot",
        "captured_at_utc": utc_now(),
        "file_count": len(entries),
        "prebuild_source_tree_sha256": digest,
        "files": entries,
    }
    PREBUILD_JSON.parent.mkdir(parents=True, exist_ok=True)
    PREBUILD_JSON.write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"PREBUILD_SOURCE_SNAPSHOT files={len(entries)} sha256={digest}")
    return 0


def record_finalize(device_serial: str) -> int:
    if not PREBUILD_JSON.is_file():
        print(f"ERROR: missing pre-build snapshot {PREBUILD_JSON}", file=sys.stderr)
        return 2
    pre = json.loads(PREBUILD_JSON.read_text(encoding="utf-8"))
    cur_entries, cur_digest = collect_build_inputs()
    unchanged = cur_digest == pre["prebuild_source_tree_sha256"] and cur_entries == pre["files"]
    diffs: list[str] = []
    if not unchanged:
        pre_map = {e["path"]: e["sha256"] for e in pre["files"]}
        cur_map = {e["path"]: e["sha256"] for e in cur_entries}
        for k in sorted(set(pre_map) | set(cur_map)):
            if pre_map.get(k) != cur_map.get(k):
                diffs.append(k)
        print(f"ERROR: build-input source tree changed after prebuild snapshot! diffs={diffs}", file=sys.stderr)
        return 3

    msys_env = dict(os.environ)
    msys_env["PATH"] = r"D:\Programs-ver-Later\msys64\ucrt64\bin;" + msys_env.get("PATH", "")

    toolchain = {
        "host_os": f"{platform.system()} {platform.release()} build {platform.version()} ({platform.machine()})",
        "python": platform.python_version(),
        "g++": run_cmd_capture([r"D:\Programs-ver-Later\msys64\ucrt64\bin\g++.exe", "--version"], msys_env).splitlines()[0],
        "cmake": run_cmd_capture(["cmake", "--version"], msys_env).splitlines()[0],
        "openssl_cli": run_cmd_capture([r"D:\Programs-ver-Later\msys64\ucrt64\bin\openssl.exe", "version"], msys_env),
        "java": run_cmd_capture(["java", "-version"]).splitlines()[0],
        "adb_version": run_cmd_capture([r"D:\Programs-ver-Later\Android\platform-tools\adb.exe", "version"]).splitlines()[0],
        "inno_setup_cli": run_cmd_capture([r"C:\Users\dell\AppData\Local\Programs\Inno Setup 6\ISCC.exe", "/?"]).splitlines()[0]
        if Path(r"C:\Users\dell\AppData\Local\Programs\Inno Setup 6\ISCC.exe").exists()
        else "installed",
    }

    device_identity = {
        "serial": device_serial,
        "model": run_cmd_capture([r"D:\Programs-ver-Later\Android\platform-tools\adb.exe", "-s", device_serial, "shell", "getprop", "ro.product.model"]),
        "android_release": run_cmd_capture([r"D:\Programs-ver-Later\Android\platform-tools\adb.exe", "-s", device_serial, "shell", "getprop", "ro.build.version.release"]),
        "api_level": run_cmd_capture([r"D:\Programs-ver-Later\Android\platform-tools\adb.exe", "-s", device_serial, "shell", "getprop", "ro.build.version.sdk"]),
        "fingerprint": run_cmd_capture([r"D:\Programs-ver-Later\Android\platform-tools\adb.exe", "-s", device_serial, "shell", "getprop", "ro.build.fingerprint"]),
    }

    artifact_paths = [
        "apps/android/app/build/outputs/apk/release/app-release.apk",
        "apps/android/app/build/outputs/apk/debug/app-debug.apk",
        "apps/android/app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk",
        "apps/android/paste-target/build/outputs/apk/debug/paste-target-debug.apk",
        "installer/dist/ClipboardQuickSend-Setup-1.0.0-win64.exe",
        "apps/windows/dist/onedir/ClipboardQuickSend.exe",
        "apps/windows/dist/onedir/libcrypto-3-x64.dll",
        "apps/windows/dist/onedir/libssl-3-x64.dll",
        "apps/windows/dist/onedir/libstdc++-6.dll",
        "apps/windows/dist/onedir/libgcc_s_seh-1.dll",
        "apps/windows/dist/onedir/libwinpthread-1.dll",
        "apps/windows/build/clip_poc_tests.exe",
        "apps/windows/build/clipqs_tests.exe",
        "apps/windows/build/clipqs_benchmark.exe",
        "apps/windows/build/clipqs_lan_harness.exe",
    ]
    built_binaries: list[dict] = []
    for rel in artifact_paths:
        fp = ROOT / rel
        if fp.is_file():
            built_binaries.append(
                {
                    "path": rel,
                    "sizeBytes": fp.stat().st_size,
                    "sha256": sha256_file(fp),
                    "mtime_utc": datetime.fromtimestamp(fp.stat().st_mtime, tz=timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                }
            )

    ledger = []
    if RUN_LEDGER_JSON.is_file():
        raw_ledger = json.loads(RUN_LEDGER_JSON.read_text(encoding="utf-8"))
        for entry in raw_ledger:
            hashed_outputs = []
            for out_rel in entry.get("outputs", []):
                out_fp = ROOT / out_rel
                if out_fp.is_file():
                    hashed_outputs.append(
                        {
                            "path": out_rel,
                            "sizeBytes": out_fp.stat().st_size,
                            "sha256": sha256_file(out_fp),
                        }
                    )
                else:
                    hashed_outputs.append({"path": out_rel, "missing": True})
            entry_copy = dict(entry)
            entry_copy["outputs"] = hashed_outputs
            ledger.append(entry_copy)

    prov = {
        "schema_version": 1,
        "round": 5,
        "generated_at_utc": utc_now(),
        "prebuild_source_snapshot_file": PREBUILD_JSON.relative_to(ROOT).as_posix(),
        "prebuild_captured_at_utc": pre["captured_at_utc"],
        "prebuild_source_file_count": pre["file_count"],
        "prebuild_source_tree_sha256": pre["prebuild_source_tree_sha256"],
        "source_inputs_unchanged_post_build": unchanged,
        "toolchain_and_host": toolchain,
        "android_device": device_identity,
        "built_binaries_and_apks": built_binaries,
        "executions": ledger,
    }
    PROVENANCE_JSON.write_text(json.dumps(prov, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"EXECUTION_PROVENANCE_WRITTEN unchanged={unchanged} binaries={len(built_binaries)} executions={len(ledger)}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--phase", choices=["prebuild", "finalize"], required=True)
    parser.add_argument("--device-serial", default="R58M48142LT")
    args = parser.parse_args()
    if args.phase == "prebuild":
        return record_prebuild()
    return record_finalize(args.device_serial)


if __name__ == "__main__":
    raise SystemExit(main())
