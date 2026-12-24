#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build JChemDraft for Windows x86_64 and package the NSIS installer.

    python3 packaging/build_windows.py            # configure + build + stage + Setup.exe
    python3 packaging/build_windows.py --test     # ...and run the full test suite under Wine

Toolchain: $XBUILD_ROOT (default /opt/xbuild). Output: dist/JChemDraft-<ver>-Windows-x86_64-Setup.exe
"""
import argparse
import glob
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile

PROJECT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
XB = os.environ.get("XBUILD_ROOT", "/opt/xbuild")
WIN_MINGW = os.path.join(XB, "sysroot-win64", "mingw64")
OB = os.path.join(XB, "openbabel-win64")
BUILD = os.path.join(PROJECT, "build-win64")
STAGE = os.path.join(BUILD, "stage")
DIST = os.path.join(PROJECT, "dist")
LLVM = "/usr/lib64/rocm/llvm/bin"
MAKENSIS = os.path.join(XB, "host-tools", "bin", "makensis")

SYSTEM_DLLS = {
    "advapi32.dll", "authz.dll", "bcrypt.dll", "bcryptprimitives.dll", "cfgmgr32.dll",
    "comctl32.dll", "comdlg32.dll", "credui.dll", "crypt32.dll", "cryptui.dll", "d2d1.dll",
    "d3d11.dll", "d3d12.dll", "d3d9.dll", "dbghelp.dll", "dcomp.dll", "dnsapi.dll", "dwmapi.dll",
    "dwrite.dll", "dxgi.dll", "dxva2.dll", "evr.dll", "gdi32.dll", "gdiplus.dll", "hid.dll",
    "imm32.dll", "iphlpapi.dll", "kernel32.dll", "mf.dll", "mfplat.dll", "mfreadwrite.dll",
    "mpr.dll", "mscms.dll", "msimg32.dll", "msvcrt.dll", "ncrypt.dll", "netapi32.dll",
    "normaliz.dll", "ntdll.dll", "ntdsapi.dll", "ole32.dll", "oleacc.dll", "oleaut32.dll",
    "opengl32.dll", "powrprof.dll", "propsys.dll", "psapi.dll", "rpcrt4.dll", "rstrtmgr.dll",
    "secur32.dll", "setupapi.dll", "shcore.dll", "shell32.dll", "shlwapi.dll",
    "synchronization.dll", "ucrtbase.dll", "uiautomationcore.dll", "user32.dll", "userenv.dll",
    "usp10.dll", "uxtheme.dll", "version.dll", "winhttp.dll", "wintrust.dll", "wldap32.dll",
    "winmm.dll", "winspool.drv", "ws2_32.dll", "wtsapi32.dll",
}

ESSENTIAL_OBF = [
    "smilesformat.obf", "mdlformat.obf", "inchiformat.obf", "pdbformat.obf", "mol2format.obf",
    "xyzformat.obf", "rxnformat.obf", "chemdrawcdx.obf", "cdxmlformat.obf", "cmlformat.obf",
    "copyformat.obf", "asciiformat.obf", "svgformat.obf", "wlnformat.obf",
    "plugin_ops.obf", "plugin_forcefields.obf", "plugin_charges.obf",
    "plugin_descriptors.obf", "plugin_fingerprints.obf",
]


def run(cmd, **kw):
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True, **kw)


def project_version():
    m = re.search(r"project\(\s*jchemdraft\s+VERSION\s+([0-9.]+)", open(os.path.join(PROJECT, "CMakeLists.txt")).read())
    return m.group(1) if m else "0.0.0"


def configure_and_build(with_tests):
    run(["cmake", "-S", PROJECT, "-B", BUILD,
         f"-DCMAKE_TOOLCHAIN_FILE={PROJECT}/packaging/cmake/toolchain-win64.cmake",
         "-DCMAKE_BUILD_TYPE=Release",
         f"-DJCHEMDRAFT_BUILD_TESTS={'ON' if with_tests else 'OFF'}",
         f"-DVulkan_INCLUDE_DIR={WIN_MINGW}/include",
         f"-DVulkan_LIBRARY={WIN_MINGW}/lib/libvulkan-1.dll.a"])
    run(["cmake", "--build", BUILD, "-j", str(os.cpu_count() or 8)])


def pe_imports(path):
    out = subprocess.check_output([f"{LLVM}/llvm-objdump", "--private-headers", path], text=True, errors="replace")
    return re.findall(r"DLL Name:\s+(\S+)", out)


def find_dll(name):
    for d in (os.path.join(OB, "bin"), os.path.join(WIN_MINGW, "bin")):
        for fn in os.listdir(d) if os.path.isdir(d) else []:
            if fn.lower() == name.lower():
                return os.path.join(d, fn)
    return None


def stage():
    shutil.rmtree(STAGE, ignore_errors=True)
    os.makedirs(STAGE)
    exe = os.path.join(STAGE, "jchemdraft.exe")
    shutil.copy2(os.path.join(BUILD, "jchemdraft.exe"), exe)
    if any("openbabel" in dep.lower() for dep in pe_imports(exe)):
        sys.exit("jchemdraft.exe must remain process-isolated from libopenbabel.dll")

    roots = [exe]
    qt_plugins = {
        "platforms": ["qwindows.dll"],
        "styles": ["qmodernwindowsstyle.dll", "qwindowsvistastyle.dll"],
        "imageformats": ["qsvg.dll", "qjpeg.dll", "qico.dll", "qgif.dll", "qwebp.dll", "qtiff.dll"],
        "iconengines": ["qsvgicon.dll"],
    }
    required_plugins = {
        "platforms": {"qwindows.dll"},
        "imageformats": {"qsvg.dll", "qjpeg.dll", "qico.dll", "qgif.dll"},
        "iconengines": {"qsvgicon.dll"},
    }
    for sub, names in qt_plugins.items():
        os.makedirs(os.path.join(STAGE, sub), exist_ok=True)
        req_set = required_plugins.get(sub, set())
        for n in names:
            src = os.path.join(WIN_MINGW, "share", "qt6", "plugins", sub, n)
            if os.path.isfile(src):
                dst = os.path.join(STAGE, sub, n)
                shutil.copy2(src, dst)
                roots.append(dst)
            elif n in req_set:
                sys.exit(f"Required Qt plugin missing: {src}")
    if not os.path.isfile(os.path.join(STAGE, "platforms", "qwindows.dll")):
        sys.exit("Stage is missing platforms/qwindows.dll")

    # This Qt build also probes `qt6.conf` next to the executable (renamed config); ship both names.
    # main.cpp additionally sets QT_PLUGIN_PATH itself, so plugin discovery never depends on these files.
    for conf_name in ("qt6.conf", "qt.conf"):
        with open(os.path.join(STAGE, conf_name), "w") as f:
            f.write("[Paths]\nPlugins = .\n")
    shutil.copy2(os.path.join(PROJECT, "resources", "icons", "jchemdraft.ico"), STAGE)

    for lic in ("LICENSE", "THIRD_PARTY_LICENSES.md"):
        src_lic = os.path.join(PROJECT, lic)
        if os.path.isfile(src_lic):
            shutil.copy2(src_lic, STAGE)

    queue, seen, missing = list(roots), set(), set()
    while queue:
        for dep in pe_imports(queue.pop()):
            low = dep.lower()
            if low in SYSTEM_DLLS or low.startswith(("api-ms-win-", "ext-ms-")) or low in seen:
                continue
            seen.add(low)
            found = find_dll(dep)
            if not found:
                missing.add(dep)
                continue
            dst = os.path.join(STAGE, os.path.basename(found))
            shutil.copy2(found, dst)
            queue.append(dst)
    if missing:
        sys.exit(f"Missing Windows DLLs: {sorted(missing)}")

    # Aggregate standalone external Open Babel CLI (`obabel.exe`, GPL-2.0-only) in tools/openbabel/
    ob_cli_src = os.path.join(OB, "bin", "obabel.exe")
    if os.path.isfile(ob_cli_src):
        ob_stage = os.path.join(STAGE, "tools", "openbabel")
        plug_dst = os.path.join(ob_stage, "plugins")
        data_dst = os.path.join(ob_stage, "data")
        os.makedirs(plug_dst, exist_ok=True)
        os.makedirs(data_dst, exist_ok=True)
        ob_exe = os.path.join(ob_stage, "obabel.exe")
        shutil.copy2(ob_cli_src, ob_exe)
        ob_roots = [ob_exe]
        for fn in ESSENTIAL_OBF:
            src = os.path.join(OB, "plugins", fn)
            if os.path.isfile(src):
                dst = os.path.join(plug_dst, fn)
                shutil.copy2(src, dst)
                ob_roots.append(dst)
        for src in glob.glob(os.path.join(OB, "data", "*")):
            if os.path.isfile(src):
                shutil.copy2(src, data_dst)
        ob_q, ob_seen = list(ob_roots), set()
        while ob_q:
            for dep in pe_imports(ob_q.pop()):
                low = dep.lower()
                if low in SYSTEM_DLLS or low.startswith(("api-ms-win-", "ext-ms-")) or low in ob_seen:
                    continue
                ob_seen.add(low)
                found = find_dll(dep)
                if found:
                    dst = os.path.join(ob_stage, os.path.basename(found))
                    shutil.copy2(found, dst)
                    ob_q.append(dst)

    # Bundle OPSIN 2.9.0 helper in tools/opsin/ (native jchemdraft-opsin.exe if present, else portable CLI JAR)
    opsin_stage = os.path.join(STAGE, "tools", "opsin")
    opsin_win_exe = os.environ.get("JCHEMDRAFT_OPSIN_WIN_EXE", "").strip() or \
        os.path.join(PROJECT, "build-opsin-cache", "windows-x86_64", "jchemdraft-opsin.exe")
    opsin_jar = os.path.join(PROJECT, "build-opsin-cache", "jchemdraft-opsin-2.9.0.jar")
    if os.path.isfile(opsin_win_exe):
        os.makedirs(opsin_stage, exist_ok=True)
        shutil.copy2(opsin_win_exe, os.path.join(opsin_stage, "jchemdraft-opsin.exe"))
        print(f"Bundled native Windows OPSIN helper: {opsin_win_exe}")
    elif os.path.isfile(opsin_jar):
        os.makedirs(opsin_stage, exist_ok=True)
        shutil.copy2(opsin_jar, os.path.join(opsin_stage, "jchemdraft-opsin-2.9.0.jar"))
        print(f"Bundled portable OPSIN 2.9.0 CLI JAR for Windows: {opsin_jar}")

    for lic in ("LICENSE", "THIRD_PARTY_LICENSES.md", "SOURCE-AVAILABILITY.md"):
        src_lic = os.path.join(PROJECT, lic)
        if os.path.isfile(src_lic):
            shutil.copy2(src_lic, STAGE)
    lic_dir = os.path.join(PROJECT, "LICENSES")
    if os.path.isdir(lic_dir):
        shutil.copytree(lic_dir, os.path.join(STAGE, "LICENSES"), dirs_exist_ok=True)

    for pe in glob.glob(os.path.join(STAGE, "**", "*.dll"), recursive=True) + \
              glob.glob(os.path.join(STAGE, "**", "*.obf"), recursive=True) + [exe]:
        subprocess.run([f"{LLVM}/llvm-strip", "--strip-unneeded", pe], check=False)
    if os.path.isfile(os.path.join(PROJECT, "packaging", "certs", "jimmy_codesign_key.pem")):
        from sign_release import sign_pe
        sign_pe(exe)
    print(f"Staged {len(glob.glob(os.path.join(STAGE, '*.dll')))} DLLs into {STAGE}")


def make_installer(version):
    os.makedirs(DIST, exist_ok=True)
    out = os.path.join(DIST, f"JChemDraft-{version}-Windows-x86_64-Setup.exe")
    run([MAKENSIS, "-V2",
         f"-DSTAGE_DIR={STAGE}",
         f"-DICON_FILE={PROJECT}/resources/icons/jchemdraft.ico",
         f"-DOUT_FILE={out}",
         f"-DAPP_VERSION={version}",
         os.path.join(PROJECT, "packaging", "windows", "jchemdraft_installer.nsi")])
    if os.path.isfile(os.path.join(PROJECT, "packaging", "certs", "jimmy_codesign_key.pem")):
        from sign_release import sign_pe
        sign_pe(out)
    print(f"SUCCESS: {out} ({os.path.getsize(out) / 2**20:.1f} MiB)")


def wine_gui_smoke_test():
    """Launch the REAL staged jchemdraft.exe (real qwindows.dll platform plugin, no offscreen) and make sure
    Qt can initialise its platform plugin using ONLY staged DLLs (no dev sysroot on WINEPATH)."""
    prefix = os.path.join(XB, "wine", "prefix")
    env = dict(os.environ, WINEPREFIX=prefix, WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml=",
               WINEPATH=STAGE, QT_DEBUG_PLUGINS="1")
    env.pop("QT_QPA_PLATFORM", None)
    if not (env.get("DISPLAY") or env.get("WAYLAND_DISPLAY")):
        print("GUI smoke test SKIPPED: no display available for Wine")
        return
    try:
        proc = subprocess.run(["timeout", "25", "wine", "explorer", "/desktop=jchem,1280x800",
                               os.path.join(STAGE, "jchemdraft.exe")],
                              cwd=STAGE, env=env, capture_output=True, text=True, errors="replace")
    except FileNotFoundError:
        print("GUI smoke test SKIPPED: timeout/wine not found")
        return
    out = (proc.stdout or "") + (proc.stderr or "")
    bad = ("Could not find the Qt platform plugin", "no Qt platform plugin could be initialized",
           "Could not load the Qt platform plugin")
    if any(b in out for b in bad):
        print(out[-3000:])
        sys.exit("GUI smoke test FAILED: Qt platform plugin could not be initialised")
    print("GUI smoke test OK: real staged jchemdraft.exe initialised its Qt platform plugin under Wine")


def verify_staged_codecs():
    """Verify staged jchemdraft.exe decodes JPEG/PNG using ONLY staged plugins BEFORE packaging."""
    if not shutil.which("wine"):
        print("Windows staged codec check SKIPPED: wine not found in PATH")
        return
    prefix = os.path.join(XB, "wine", "prefix")
    tdir = os.path.join(BUILD, "wincodec")
    os.makedirs(os.path.join(tdir, "platforms"), exist_ok=True)
    shutil.copy2(os.path.join(WIN_MINGW, "share", "qt6", "plugins", "platforms", "qoffscreen.dll"),
                 os.path.join(tdir, "platforms"))
    env = dict(os.environ,
               WINEPREFIX=prefix, WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml=",
               WINEPATH=f"{STAGE};{STAGE}/tools/openbabel",
               QT_QPA_PLATFORM="offscreen",
               QT_PLUGIN_PATH=f"{tdir};{STAGE}",
               JCHEMDRAFT_DISABLE_UPDATE_CHECK="1",
               JCHEMDRAFT_OBABEL_BIN=f"{STAGE}/tools/openbabel/obabel.exe",
               BABEL_LIBDIR=f"{STAGE}/tools/openbabel/plugins",
               BABEL_DATADIR=f"{STAGE}/tools/openbabel/data")
    from PIL import Image
    with tempfile.TemporaryDirectory(prefix="jcd_win_codec_") as td:
        jpg_buf = io.BytesIO()
        Image.new("RGB", (16, 16), (220, 40, 40)).save(jpg_buf, format="JPEG", quality=95)
        jpg_hex = jpg_buf.getvalue().hex().upper()
        cdxml_path = os.path.join(td, "codec_check.cdxml")
        out_png = os.path.join(td, "codec_out.png")
        with open(cdxml_path, "w", encoding="utf-8") as f:
            f.write(
                '<?xml version="1.0" encoding="UTF-8"?>\n'
                '<CDXML CreationProgram="JChemDraft" BoundingBox="0 0 200 200">'
                '<page id="1" BoundingBox="0 0 200 200">'
                f'<embeddedobject id="2" BoundingBox="20 20 120 120" JPEG="{jpg_hex}"/>'
                '</page></CDXML>\n'
            )
        rc2 = subprocess.run(
            ["wine", os.path.join(STAGE, "jchemdraft.exe"), cdxml_path, "--export", out_png],
            cwd=STAGE, env=env).returncode
        if rc2 != 0 or not os.path.isfile(out_png):
            sys.exit(f"Windows staged codec smoke check failed (rc={rc2})")
        im = Image.open(out_png).convert("RGB")
        px = im.getpixel((im.width // 2, im.height // 2))
        if not (px[0] > 160 and px[1] < 100 and px[2] < 100):
            sys.exit(f"Windows staged JPEG decode verification failed: center pixel was {px}")
        # Also verify staged 3D Vulkan Offscreen & EHT HOMO Orbital Render under Wine
        xyz_path = os.path.join(td, "water.xyz")
        out_3d = os.path.join(td, "smoke_3d.png")
        with open(xyz_path, "w", encoding="utf-8") as f:
            f.write("3\nWater 3D Smoke\nO 0.0000 0.0000 0.1173\nH 0.0000 0.7572 -0.4692\nH 0.0000 -0.7572 -0.4692\n")
        rc3 = subprocess.run(
            ["wine", os.path.join(STAGE, "jchemdraft.exe"),
             "--render-3d", xyz_path, "--with-eht-homo", "--output", out_3d],
            cwd=STAGE, env=env).returncode
        if rc3 != 0 or not os.path.isfile(out_3d) or os.path.getsize(out_3d) < 1000:
            sys.exit(f"Windows staged 3D Vulkan EHT HOMO render smoke check failed (rc={rc3})")
    print("Windows staged codec & 3D render check OK: bundled JPEG/PNG plugins and 3D EHT HOMO rendered cleanly under Wine")


def wine_tests():
    prefix = os.path.join(XB, "wine", "prefix")
    tdir = os.path.join(BUILD, "wintest")
    os.makedirs(os.path.join(tdir, "platforms"), exist_ok=True)
    test_exes = []
    for name in ("test_core_and_gpu.exe", "test_mol3d_and_qm.exe"):
        src = os.path.join(BUILD, name)
        if os.path.isfile(src):
            shutil.copy2(src, tdir)
            test_exes.append(name)
    if not test_exes:
        sys.exit("No Windows test executables found in build-win64")
    shutil.copy2(os.path.join(WIN_MINGW, "share", "qt6", "plugins", "platforms", "qoffscreen.dll"),
                 os.path.join(tdir, "platforms"))
    qt_test_dll = os.path.join(WIN_MINGW, "bin", "Qt6Test.dll")
    if os.path.isfile(qt_test_dll):
        shutil.copy2(qt_test_dll, tdir)
    # Use ONLY staged runtime + wintest dir on WINEPATH so missing app DLLs are never masked by dev sysroot!
    env = dict(os.environ,
               WINEPREFIX=prefix, WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml=",
               WINEPATH=f"{tdir};{STAGE};{STAGE}/tools/openbabel",
               QT_QPA_PLATFORM="offscreen",
               JCHEMDRAFT_OBABEL_BIN=f"{STAGE}/tools/openbabel/obabel.exe",
               BABEL_LIBDIR=f"{STAGE}/tools/openbabel/plugins",
               BABEL_DATADIR=f"{STAGE}/tools/openbabel/data")
    fonts = os.path.join(prefix, "drive_c", "windows", "Fonts")
    if not os.path.isdir(fonts):
        subprocess.run(["wineboot", "-i"], env=env, check=False)
    cjk = "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf"  # stands in for Microsoft YaHei
    if os.path.isdir(fonts) and os.path.isfile(cjk):
        shutil.copy2(cjk, fonts)
    for name in test_exes:
        print(f"=== Running Wine test suite: {name} ===", flush=True)
        rc = subprocess.run(["wine", f"./{name}", "-platform", "offscreen"], cwd=tdir, env=env).returncode
        if rc != 0:
            sys.exit(rc)
    sys.exit(0)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--test", action="store_true", help="also run the test suite under Wine")
    args = ap.parse_args()
    ver = project_version()
    configure_and_build(with_tests=args.test)
    stage()
    verify_staged_codecs()
    make_installer(ver)
    if args.test:
        wine_gui_smoke_test()
        wine_tests()
