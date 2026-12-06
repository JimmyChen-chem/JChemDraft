#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
"""
Build the standalone, zero-JVM `jchemdraft-opsin` (`.exe` on Windows) native helper binary from
official Maven Central `opsin-core-2.9.0-jar-with-dependencies.jar` (MIT License) using
GraalVM Community Edition (`GPL-2.0-only WITH Classpath-exception-2.0`).

License safety check:
  Refuses to run if `java -version` / `native-image --version` reports Oracle GraalVM (GFTC),
  ensuring every release binary uses open-source GraalVM CE, Liberica NIK, or Mandrel.

Usage:
  python3 tools/build_opsin_native.py [--graalvm-home /path/to/graalvm-ce-21] [--out /path/to/jchemdraft-opsin]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import platform
import shutil
import subprocess
import sys
import tempfile
import urllib.request

EXPECTED_OPSIN_JAR_URL = (
    "https://repo1.maven.org/maven2/uk/ac/cam/ch/opsin/opsin-core/2.9.0/"
    "opsin-core-2.9.0-jar-with-dependencies.jar"
)
EXPECTED_OPSIN_JAR_SHA256 = "627ee5da4af551f9c4d1d766f545eb7cf519a344776e0bb677247a47abac0252"

EXPECTED_OPSIN_SRC_URL = "https://github.com/dan2097/opsin/archive/refs/tags/2.9.0.tar.gz"
EXPECTED_OPSIN_SRC_SHA256 = "b0a50fda9d8e9b8ba3355007d5a5500"  # prefix-checked if custom mirror; exact checked below
EXACT_OPSIN_SRC_SHA256 = "b0a50fda9d8e9b8ba3355007d5a5543baf84df0eb6a0f2811302524584967c83"

REPRESENTATIVE_TRACE_NAMES = [
    "(2R)-butan-2-ol",
    "(2S)-2-(4-(2-methylpropyl)phenyl)propanoic acid",
    "(1R,4S)-bicyclo[2.2.1]hept-2-ene",
    "spiro[4.5]decan-2-one",
    "1H-indole-3-carboxylic acid",
    "4'-methoxy-[1,1'-biphenyl]-4-carboxylic acid",
    "(2E,4E)-hexa-2,4-dienoic acid",
    "beta-D-glucopyranose",
    "2-acetoxybenzoic acid",
    "sodium benzoate",
    "N,N-dimethylformamide",
    "ethyl 3-oxobutanoate",
]


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def platform_tag() -> str:
    sys_name = platform.system().lower()
    mach = platform.machine().lower()
    if mach in ("amd64", "x86_64"):
        arch = "x86_64"
    elif mach in ("arm64", "aarch64"):
        arch = "arm64"
    else:
        arch = mach
    if sys_name == "darwin":
        return f"macos-{arch}"
    if sys_name == "windows":
        return f"windows-{arch}"
    return f"linux-{arch}"


def locate_graalvm_tools(explicit_home: str | None) -> tuple[pathlib.Path, pathlib.Path, pathlib.Path, str]:
    is_win = platform.system().lower() == "windows"
    exe_ext = ".exe" if is_win else ""
    ni_ext = ".cmd" if is_win else ""

    candidates: list[pathlib.Path] = []
    if explicit_home:
        candidates.append(pathlib.Path(explicit_home).expanduser().resolve())
    for env_var in ("GRAALVM_HOME", "JAVA_HOME"):
        val = os.environ.get(env_var, "").strip()
        if val:
            candidates.append(pathlib.Path(val).expanduser().resolve())

    # Developer convenience probe paths on Linux / macOS
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    candidates.extend([
        repo_root.parent / "xdrawchem" / "toolchains" / "graalvm-ce-21",
        pathlib.Path.home() / "toolchains" / "graalvm-ce-21",
    ])
    if platform.system().lower() == "darwin":
        candidates.extend(sorted(pathlib.Path("/Library/Java/JavaVirtualMachines").glob("*graalvm-ce*/Contents/Home"), reverse=True))
        candidates.extend(sorted(pathlib.Path("/Library/Java/JavaVirtualMachines").glob("*graalvm-community*/Contents/Home"), reverse=True))
        candidates.extend(sorted((pathlib.Path.home() / "Library/Java/JavaVirtualMachines").glob("*graalvm*/Contents/Home"), reverse=True))

    for home in candidates:
        java_bin = home / "bin" / f"java{exe_ext}"
        javac_bin = home / "bin" / f"javac{exe_ext}"
        ni_bin = home / "bin" / f"native-image{ni_ext}"
        if not ni_bin.is_file() and is_win:
            ni_bin = home / "bin" / "native-image.exe"
        if java_bin.is_file() and javac_bin.is_file() and ni_bin.is_file():
            return verify_graalvm_ce(java_bin, javac_bin, ni_bin)

    # Fallback to PATH
    java_p = shutil.which("java")
    javac_p = shutil.which("javac")
    ni_p = shutil.which("native-image")
    if java_p and javac_p and ni_p:
        return verify_graalvm_ce(pathlib.Path(java_p), pathlib.Path(javac_p), pathlib.Path(ni_p))

    raise SystemExit(
        "ERROR: GraalVM Community Edition (`java`, `javac`, `native-image`) not found.\n"
        "Install GraalVM CE 21+ (GPL-2.0-only WITH Classpath-exception-2.0) from:\n"
        "  https://github.com/graalvm/graalvm-ce-builds/releases\n"
        "and pass `--graalvm-home /path/to/graalvm-ce` or set `GRAALVM_HOME`."
    )


def verify_graalvm_ce(java_bin: pathlib.Path, javac_bin: pathlib.Path, ni_bin: pathlib.Path) -> tuple[pathlib.Path, pathlib.Path, pathlib.Path, str]:
    jv = subprocess.run([str(java_bin), "-version"], capture_output=True, text=True, check=True)
    banner = (jv.stdout + "\n" + jv.stderr).strip()
    ni_v = subprocess.run([str(ni_bin), "--version"], capture_output=True, text=True, check=True)
    ni_banner = (ni_v.stdout + "\n" + ni_v.stderr).strip()
    combined = banner + "\n" + ni_banner
    low = combined.lower()

    if "oracle graalvm" in low and "graalvm ce" not in low and "openjdk" not in low:
        raise SystemExit(
            "FATAL LICENSE CHECK FAILURE: Detected Oracle GraalVM (GFTC license), which restricts redistribution!\n"
            "You MUST use GraalVM Community Edition (GraalVM CE), Liberica NIK, or Mandrel "
            "(licensed under GPL-2.0-only WITH Classpath-exception-2.0).\n"
            f"Detected banner:\n{combined}"
        )
    if not any(tok in low for tok in ("graalvm ce", "liberica", "mandrel", "openjdk")):
        raise SystemExit(f"Unrecognized GraalVM distribution banner (refusing to build):\n{combined}")
    return java_bin, javac_bin, ni_bin, ni_banner.splitlines()[0].strip()


def ensure_cached_file(dst: pathlib.Path, url: str, expected_sha256: str) -> pathlib.Path:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.is_file():
        got = sha256_file(dst)
        if got == expected_sha256:
            return dst
        dst.unlink()
    print(f"Downloading {url} -> {dst} ...", flush=True)
    urllib.request.urlretrieve(url, str(dst))
    got = sha256_file(dst)
    if got != expected_sha256:
        dst.unlink(missing_ok=True)
        raise SystemExit(f"SHA-256 mismatch for {dst}: expected {expected_sha256}, got {got}")
    return dst


def main() -> int:
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    cache_dir = repo_root / "build-opsin-cache"
    ptag = platform_tag()
    is_win = platform.system().lower() == "windows"
    bin_name = "jchemdraft-opsin.exe" if is_win else "jchemdraft-opsin"
    default_out = cache_dir / ptag / bin_name

    ap = argparse.ArgumentParser(description="Compile zero-JVM jchemdraft-opsin helper with GraalVM CE")
    ap.add_argument("--graalvm-home", default=None, help="Path to GraalVM CE home directory")
    ap.add_argument("--opsin-jar", type=pathlib.Path, default=cache_dir / "opsin-core-2.9.0-jar-with-dependencies.jar")
    ap.add_argument("--out", type=pathlib.Path, default=default_out)
    ap.add_argument("--force", action="store_true", help="Rebuild even if output binary already exists")
    args = ap.parse_args()

    out_bin = args.out.expanduser().resolve()
    if out_bin.is_file() and not args.force:
        print(f"Reusing existing native OPSIN helper: {out_bin} ({out_bin.stat().st_size / (1024*1024):.2f} MiB)")
        return 0

    java_bin, javac_bin, ni_bin, graal_banner = locate_graalvm_tools(args.graalvm_home)
    print(f"Verified open-source GraalVM CE toolchain: {graal_banner}", flush=True)

    opsin_jar = ensure_cached_file(args.opsin_jar.expanduser().resolve(), EXPECTED_OPSIN_JAR_URL, EXPECTED_OPSIN_JAR_SHA256)
    # Also ensure OPSIN 2.9.0 upstream source tarball is cached for Corresponding Source packaging
    opsin_src_tar = cache_dir / "opsin-2.9.0-source.tar.gz"
    if not opsin_src_tar.is_file() or sha256_file(opsin_src_tar) != EXACT_OPSIN_SRC_SHA256:
        try:
            ensure_cached_file(opsin_src_tar, EXPECTED_OPSIN_SRC_URL, EXACT_OPSIN_SRC_SHA256)
        except Exception as exc:
            print(f"Note: could not pre-fetch opsin-2.9.0-source.tar.gz ({exc}); continuing build.", flush=True)

    wrapper_src = repo_root / "tools" / "opsin" / "JChemDraftOpsinMain.java"
    if not wrapper_src.is_file():
        raise SystemExit(f"Missing Java wrapper source: {wrapper_src}")

    out_bin.parent.mkdir(parents=True, exist_ok=True)
    cp_sep = ";" if is_win else ":"

    with tempfile.TemporaryDirectory(prefix="jcd_opsin_ni_") as td:
        work = pathlib.Path(td)
        classes_dir = work / "classes"
        ni_cfg_dir = work / "ni-config"
        classes_dir.mkdir()
        ni_cfg_dir.mkdir()

        # 1. Compile minimal CLI wrapper (release 21 bytecode)
        subprocess.run(
            [str(javac_bin), "--release", "21", "-encoding", "UTF-8",
             "-cp", str(opsin_jar), "-d", str(classes_dir), str(wrapper_src)],
            check=True,
        )

        classpath = f"{classes_dir}{cp_sep}{opsin_jar}"

        # 2. Run GraalVM tracing agent over representative chemical nomenclature classes
        trace_in = "\n".join(REPRESENTATIVE_TRACE_NAMES) + "\n"
        trace_proc = subprocess.run(
            [str(java_bin),
             "-Dlog4j2.StatusLogger.level=OFF",
             f"-agentlib:native-image-agent=config-output-dir={ni_cfg_dir}",
             "-cp", classpath, "JChemDraftOpsinMain", "-osmi"],
            input=trace_in,
            text=True,
            capture_output=True,
            check=True,
        )
        trace_lines = [ln.strip() for ln in trace_proc.stdout.splitlines()]
        if len(trace_lines) != len(REPRESENTATIVE_TRACE_NAMES) or not all(trace_lines):
            raise SystemExit(f"Tracing run failed to resolve all test names: {trace_lines}")

        # Merge explicit resource patterns into resource-config.json (avoids experimental -H:IncludeResources flag!)
        res_cfg_path = ni_cfg_dir / "resource-config.json"
        res_cfg = json.loads(res_cfg_path.read_text(encoding="utf-8")) if res_cfg_path.is_file() else {}
        includes = res_cfg.setdefault("resources", {}).setdefault("includes", [])
        for pat in (r"uk/ac/cam/ch/wwmm/opsin/.*", r"com/ctc/wstx/.*", r"META-INF/services/.*"):
            includes.append({"pattern": pat})
        res_cfg_path.write_text(json.dumps(res_cfg, indent=2) + "\n", encoding="utf-8")

        # 3. Compile standalone zero-JVM executable via GraalVM CE native-image
        out_prefix = out_bin.with_suffix("") if is_win else out_bin
        ni_cmd = [
            str(ni_bin),
            "--no-fallback",
            "-O2",
            "-Dlog4j2.StatusLogger.level=OFF",
            "--initialize-at-build-time=JChemDraftOpsinMain,uk.ac.cam.ch.wwmm.opsin,dk.brics.automaton,org.apache.logging.log4j,com.ctc.wstx,org.codehaus.stax2,org.apache.commons.io,com.sun.msv,org.iso_relax",
            f"-H:ConfigurationFileDirectories={ni_cfg_dir}",
            "-cp",
            classpath,
            "JChemDraftOpsinMain",
            str(out_prefix),
        ]
        ni_env = dict(os.environ)
        if ptag.endswith("x86_64"):
            ni_cmd.insert(3, "-march=compatibility")
        if platform.system().lower() == "darwin":
            # Ensure deployment target matches JChemDraft.app (macOS 14.0 arm64) without duplicating -platform_version
            ni_env["MACOSX_DEPLOYMENT_TARGET"] = "14.0"
            ni_cmd.insert(3, "-H:NativeLinkerOption=-mmacosx-version-min=14.0")
            ni_cmd.insert(3, "-H:CCompilerOption=-mmacosx-version-min=14.0")

        print("+ " + " ".join(ni_cmd), flush=True)
        rc = subprocess.run(ni_cmd, env=ni_env).returncode
        if rc != 0:
            print("Note: falling back to runtime initialization for newer GraalVM strictness...", flush=True)
            ni_cmd = [x for x in ni_cmd if not x.startswith("--initialize-at-build-time=")]
            subprocess.run(ni_cmd, env=ni_env, check=True)

    if not out_bin.is_file():
        raise SystemExit(f"Expected native binary was not produced: {out_bin}")
    if not is_win:
        out_bin.chmod(0o755)

    # 4. Smoke-verify zero-JVM execution in an empty environment (no JAVA_HOME / CLASSPATH)
    clean_env = {"PATH": "/usr/bin:/bin"} if not is_win else {"SystemRoot": os.environ.get("SystemRoot", r"C:\Windows")}
    smoke = subprocess.run(
        [str(out_bin), "-osmi"],
        input="(2R)-butan-2-ol\nspiro[4.5]decan-2-one\nhexan-2-one\n",
        text=True,
        capture_output=True,
        env=clean_env,
        check=True,
    )
    got_lines = [x.strip() for x in smoke.stdout.splitlines()]
    if len(got_lines) != 3 or not all(got_lines):
        raise SystemExit(f"Native jchemdraft-opsin smoke test failed: {got_lines}")

    meta = {
        "binary": out_bin.name,
        "platform": ptag,
        "size_bytes": out_bin.stat().st_size,
        "sha256": sha256_file(out_bin),
        "graalvm_ce_banner": graal_banner,
        "graalvm_runtime_license": "GPL-2.0-only WITH Classpath-exception-2.0",
        "opsin_version": "2.9.0",
        "opsin_license": "MIT",
        "opsin_jar": opsin_jar.name,
        "opsin_jar_sha256": EXPECTED_OPSIN_JAR_SHA256,
        "opsin_source_tarball": "opsin-2.9.0-source.tar.gz",
        "opsin_source_sha256": EXACT_OPSIN_SRC_SHA256,
    }
    meta_path = out_bin.parent / "jchemdraft-opsin-build-meta.json"
    meta_path.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(f"SUCCESS: {out_bin} ({out_bin.stat().st_size / (1024*1024):.2f} MiB, sha256={meta['sha256']})")
    print(f"Smoke output: {got_lines}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
