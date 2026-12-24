#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
"""Native macOS (Apple Silicon) build of JChemDraft: compile, run the regression suite, assemble a
self-contained JChemDraft.app and a compressed UDIF .dmg -- all ON the Mac.

    python3 packaging/build_macos_native.py            # build + test + bundle + dmg
    python3 packaging/build_macos_native.py --no-dmg   # stop after the .app

Dependencies come from a conda-forge environment (Qt6, OpenBabel, MoltenVK, Vulkan loader) -- the same
binary family as the cross-built bundle, compiled for old macOS deployment targets (minos 11.0), so the
.app runs on user machines that are older than the build Mac. Homebrew only supplies cmake + ninja.

    brew install cmake ninja micromamba
    micromamba create -n jchemdraft-mac -c conda-forge qt6-main openbabel moltenvk \
        libvulkan-loader libvulkan-headers zlib libcxx-devel

Env location: $JCHEMDRAFT_MAC_ENV (default ~/micromamba/envs/jchemdraft-mac).
Output: dist/JChemDraft-<ver>-macOS-arm64.dmg (ad-hoc signed; see README for Gatekeeper notes).
"""
import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

PROJECT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
ENV = os.path.expanduser(os.environ.get("JCHEMDRAFT_MAC_ENV", "~/micromamba/envs/jchemdraft-mac"))
BUILD = os.path.join(PROJECT, "build-macos-native")
APP = os.path.join(BUILD, "bundle", "JChemDraft.app")
DIST = os.path.join(PROJECT, "dist")
MIN_MACOS = "14.0"
TOOL_PATHS = ["/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin"]

QT_PLUGINS = {
    "platforms": ["libqcocoa.dylib", "libqoffscreen.dylib"],
    "styles": ["libqmacstyle.dylib"],
    "imageformats": ["libqsvg.dylib", "libqjpeg.dylib", "libqico.dylib", "libqgif.dylib", "libqwebp.dylib", "libqtiff.dylib"],
    "iconengines": ["libqsvgicon.dylib"],
}
REQUIRED_QT_PLUGINS = {
    "platforms": {"libqcocoa.dylib", "libqoffscreen.dylib"},
    "imageformats": {"libqsvg.dylib", "libqjpeg.dylib", "libqico.dylib", "libqgif.dylib"},
    "iconengines": {"libqsvgicon.dylib"},
}
ESSENTIAL_SO = [
    "smilesformat.so", "mdlformat.so", "inchiformat.so", "pdbformat.so", "mol2format.so",
    "xyzformat.so", "rxnformat.so", "chemdrawcdx.so", "cdxmlformat.so", "cmlformat.so",
    "copyformat.so", "asciiformat.so", "svgformat.so", "wlnformat.so",
    "plugin_ops.so", "plugin_forcefields.so", "plugin_charges.so",
    "plugin_descriptors.so", "plugin_fingerprints.so",
]

INFO_PLIST = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>en</string>
    <key>CFBundleDisplayName</key><string>JChemDraft</string>
    <key>CFBundleExecutable</key><string>JChemDraft</string>
    <key>CFBundleIconFile</key><string>JChemDraft.icns</string>
    <key>CFBundleIdentifier</key><string>com.jimmy.jchemdraft</string>
    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
    <key>CFBundleName</key><string>JChemDraft</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>@VERSION@</string>
    <key>CFBundleVersion</key><string>@VERSION@</string>
    <key>NSHumanReadableCopyright</key><string>Copyright © 2026 Jimmy Chen (GPL-3.0-or-later)</string>
    <key>LSMinimumSystemVersion</key><string>@MINOS@</string>
    <key>LSApplicationCategoryType</key><string>public.app-category.education</string>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSSupportsAutomaticGraphicsSwitching</key><true/>
    <key>NSPrincipalClass</key><string>NSApplication</string>
    <key>CFBundleDocumentTypes</key>
    <array>
        <dict>
            <key>CFBundleTypeExtensions</key><array><string>cdxml</string><string>mol</string><string>sdf</string></array>
            <key>CFBundleTypeIconFile</key><string>JChemDraft.icns</string>
            <key>CFBundleTypeName</key><string>Chemical Structure Document</string>
            <key>CFBundleTypeRole</key><string>Editor</string>
        </dict>
        <dict>
            <key>CFBundleTypeExtensions</key>
            <array>
                <string>xyz</string><string>gjf</string><string>com</string><string>inp</string>
                <string>out</string><string>log</string><string>pdb</string><string>fchk</string>
                <string>fch</string><string>chk</string><string>gbw</string><string>molden</string>
                <string>wfn</string><string>wfx</string><string>cube</string><string>cub</string>
                <string>hess</string>
            </array>
            <key>CFBundleTypeIconFile</key><string>JChemDraft.icns</string>
            <key>CFBundleTypeName</key><string>3D Molecular &amp; Quantum Wavefunction File</string>
            <key>CFBundleTypeRole</key><string>Editor</string>
        </dict>
    </array>
</dict>
</plist>
"""


def log(msg):
    print(msg, flush=True)


def run(cmd, env=None, **kw):
    log("+ " + " ".join(cmd))
    subprocess.run(cmd, check=True, env=env, **kw)


def out(cmd):
    return subprocess.check_output(cmd, text=True, errors="replace")


def tool(name):
    for d in TOOL_PATHS:
        p = os.path.join(d, name)
        if os.access(p, os.X_OK):
            return p
    sys.exit(f"Required tool not found: {name}")


def project_version():
    m = re.search(r"project\(\s*jchemdraft\s+VERSION\s+([0-9.]+)", open(os.path.join(PROJECT, "CMakeLists.txt")).read())
    return m.group(1) if m else "0.0.0"


def otool_deps(path):
    lines = out(["/usr/bin/otool", "-L", path]).splitlines()[1:]
    return [m.group(1) for line in lines if (m := re.match(r"\s+(\S+)\s+\(", line))]


def rpaths(path):
    lines = out(["/usr/bin/otool", "-l", path]).splitlines()
    res = []
    for i, line in enumerate(lines):
        if "cmd LC_RPATH" in line:
            for j in range(i + 1, min(i + 4, len(lines))):
                m = re.match(r"\s+path\s+(\S+)", lines[j])
                if m:
                    res.append(m.group(1))
                    break
    return res


def check_env():
    need = ["lib/libQt6Core.6.dylib", "bin/obabel", "lib/libopenbabel.dylib", "lib/libvulkan.1.dylib",
            "lib/libMoltenVK.dylib", "lib/qt6/bin/qsb", "include/vulkan/vulkan.h"]
    missing = [n for n in need if not os.path.exists(os.path.join(ENV, n))]
    if missing:
        sys.exit(f"conda env {ENV} is incomplete, missing: {missing}")


def libcxx_flags():
    """Qt/OpenBabel from conda-forge link @rpath/libc++.1.dylib (conda's libc++). Our executable must use the
    SAME libc++ (headers + dylib), otherwise two C++ runtimes live in one process (std::string/exceptions
    crossing into OpenBabel, duplicated locale/iostream state)."""
    uses_conda_libcxx = any(d.endswith("/libc++.1.dylib") and d.startswith("@rpath")
                            for d in otool_deps(os.path.join(ENV, "lib", "libQt6Core.6.dylib")))
    if not uses_conda_libcxx:
        return "", ""
    hdr = os.path.join(ENV, "include", "c++", "v1")
    lib = os.path.join(ENV, "lib", "libc++.1.dylib")
    if not (os.path.isdir(hdr) and os.path.exists(lib)):
        sys.exit("conda Qt uses conda's libc++ but libcxx-devel is not installed in the env "
                 "(micromamba install -n jchemdraft-mac -c conda-forge libcxx-devel)")
    return f"-nostdinc++ -isystem {hdr}", f"-nostdlib++ {lib}"


def configure_and_build(jobs):
    cxx_flags, link_flags = libcxx_flags()
    pkg_env = dict(os.environ)
    pkg_env["PATH"] = ":".join(TOOL_PATHS)
    # Release builds must ONLY see the conda-forge env: Homebrew's global Qt/OpenBabel/MoltenVK (fine for
    # development) are built for the build Mac's own macOS version and would break older user machines.
    pkg_env["PKG_CONFIG_LIBDIR"] = os.path.join(ENV, "lib", "pkgconfig")
    pkg_env.pop("PKG_CONFIG_PATH", None)
    pkg_env.pop("CONDA_PREFIX", None)
    run([tool("cmake"), "-S", PROJECT, "-B", BUILD, "-G", "Ninja",
         f"-DCMAKE_MAKE_PROGRAM={tool('ninja')}",
         "-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_OSX_ARCHITECTURES=arm64",
         f"-DCMAKE_OSX_DEPLOYMENT_TARGET={MIN_MACOS}",
         f"-DCMAKE_PREFIX_PATH={ENV}",
         "-DCMAKE_FIND_FRAMEWORK=LAST",
         "-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local",
         f"-DCMAKE_CXX_FLAGS={cxx_flags}",
         f"-DCMAKE_EXE_LINKER_FLAGS={link_flags}",
         "-DJCHEMDRAFT_BUILD_TESTS=ON",
         f"-DVulkan_INCLUDE_DIR={ENV}/include",
         f"-DVulkan_LIBRARY={ENV}/lib/libvulkan.dylib",
         f"-DZLIB_ROOT={ENV}",
         f"-DQT_QSB_EXECUTABLE={ENV}/lib/qt6/bin/qsb"], env=pkg_env)
    run([tool("cmake"), "--build", BUILD, "-j", str(jobs)], env=pkg_env)


def ensure_opsin_helper():
    opsin_src = os.path.join(PROJECT, "build-opsin-cache", "macos-arm64", "jchemdraft-opsin")
    if not os.path.isfile(opsin_src):
        run([sys.executable, os.path.join(PROJECT, "tools", "build_opsin_native.py"), "--out", opsin_src])
    return opsin_src


def run_tests(opsin_bin=None):
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen",
               QT_PLUGIN_PATH=os.path.join(ENV, "lib", "qt6", "plugins"),
               JCHEMDRAFT_OBABEL_BIN=os.path.join(ENV, "bin", "obabel"),
               BABEL_LIBDIR=ob_plugin_dir(), BABEL_DATADIR=ob_data_dir())
    if opsin_bin and os.path.isfile(opsin_bin):
        env["JCHEMDRAFT_OPSIN_BIN"] = opsin_bin
    for test_name in ("test_core_and_gpu", "test_mol3d_and_qm"):
        exe = os.path.join(BUILD, test_name)
        if os.path.isfile(exe):
            run([exe], env=env, cwd=BUILD)


def ob_plugin_dir():
    dirs = sorted(d for d in glob.glob(os.path.join(ENV, "lib", "openbabel", "*")) if os.path.isdir(d))
    if not dirs:
        sys.exit("OpenBabel plugin directory not found in env")
    return dirs[-1]


def ob_data_dir():
    dirs = sorted(d for d in glob.glob(os.path.join(ENV, "share", "openbabel", "*")) if os.path.isdir(d))
    if not dirs:
        sys.exit("OpenBabel data directory not found in env")
    return dirs[-1]


def copy_lib(src, dst_dir, name):
    dst = os.path.join(dst_dir, name)  # symlink-free: stored under the exact install name dyld asks for
    if not os.path.exists(dst):
        shutil.copy2(os.path.realpath(src), dst)
        os.chmod(dst, 0o755)
    return dst


def assemble_app(version, opsin_src=None):
    shutil.rmtree(APP, ignore_errors=True)
    contents = os.path.join(APP, "Contents")
    macos, fw, res = (os.path.join(contents, d) for d in ("MacOS", "Frameworks", "Resources"))
    for d in (macos, fw, res):
        os.makedirs(d)

    exe = os.path.join(macos, "JChemDraft")
    shutil.copy2(os.path.join(BUILD, "JChemDraft.app", "Contents", "MacOS", "JChemDraft"), exe)
    os.chmod(exe, 0o755)
    if any("openbabel" in d.lower() for d in otool_deps(exe)):
        sys.exit("JChemDraft main executable must not link libopenbabel directly")
    # Replace build-tree rpaths (absolute env paths) with the bundle-relative one
    for rp in rpaths(exe):
        run(["/usr/bin/install_name_tool", "-delete_rpath", rp, exe])
    run(["/usr/bin/install_name_tool", "-add_rpath", "@executable_path/../Frameworks", exe])

    # Aggregate standalone external Open Babel CLI (`obabel`, GPL-2.0-only) next to executable
    ob_exe = os.path.join(macos, "obabel")
    shutil.copy2(os.path.realpath(os.path.join(ENV, "bin", "obabel")), ob_exe)
    os.chmod(ob_exe, 0o755)
    for rp in rpaths(ob_exe):
        run(["/usr/bin/install_name_tool", "-delete_rpath", rp, ob_exe])
    run(["/usr/bin/install_name_tool", "-add_rpath", "@executable_path/../Frameworks", ob_exe])

    # Bundle standalone zero-JVM OPSIN 2.9.0 helper (`jchemdraft-opsin`, MIT with GraalVM CE GPL-2.0-with-Classpath-exception)
    if opsin_src and os.path.isfile(opsin_src):
        opsin_exe = os.path.join(macos, "jchemdraft-opsin")
        shutil.copy2(opsin_src, opsin_exe)
        os.chmod(opsin_exe, 0o755)
        for rp in rpaths(opsin_exe):
            run(["/usr/bin/install_name_tool", "-delete_rpath", rp, opsin_exe])

    for lic in ("LICENSE", "THIRD_PARTY_LICENSES.md"):
        src_lic = os.path.join(PROJECT, lic)
        if os.path.isfile(src_lic):
            shutil.copy2(src_lic, res)

    open(os.path.join(contents, "Info.plist"), "w").write(
        INFO_PLIST.replace("@VERSION@", version).replace("@MINOS@", MIN_MACOS))
    open(os.path.join(contents, "PkgInfo"), "w").write("APPL????")
    shutil.copy2(os.path.join(PROJECT, "resources", "icons", "JChemDraft.icns"), res)
    # qt.conf only in Contents/Resources: any non-Mach-O file in Contents/MacOS breaks the bundle seal
    # ("code object is not signed at all / In subcomponent: .../MacOS/qt6.conf"). main.cpp also sets
    # QT_PLUGIN_PATH itself, so Qt builds that look elsewhere for qt.conf still find the plugins.
    conf_text = "[Paths]\nPrefix = ..\nPlugins = Frameworks/qt6/plugins\n"
    for conf_name in ("qt6.conf", "qt.conf"):
        open(os.path.join(res, conf_name), "w").write(conf_text)

    roots = [exe, ob_exe]
    for sub, names in QT_PLUGINS.items():
        d = os.path.join(fw, "qt6", "plugins", sub)
        os.makedirs(d)
        req_set = REQUIRED_QT_PLUGINS.get(sub, set())
        for n in names:
            src = os.path.join(ENV, "lib", "qt6", "plugins", sub, n)
            if os.path.isfile(src):
                roots.append(copy_lib(src, d, n))
            elif n in req_set:
                sys.exit(f"Required Qt plugin missing: {src}")

    # Vulkan loader + MoltenVK ICD (manifest path is relative to the json file)
    for n in ("libMoltenVK.dylib", "libvulkan.1.dylib"):
        roots.append(copy_lib(os.path.join(ENV, "lib", n), fw, n))
    icd = os.path.join(res, "vulkan", "icd.d")
    os.makedirs(icd)
    json.dump({"file_format_version": "1.0.0",
               "ICD": {"library_path": "../../../Frameworks/libMoltenVK.dylib",
                       "api_version": "1.4.0", "is_portability_driver": True}},
              open(os.path.join(icd, "MoltenVK_icd.json"), "w"), indent=4)

    # OpenBabel plugins (LC_RPATH @loader_path/../../ == Frameworks) + data
    ob_src = ob_plugin_dir()
    # Dot-free folder name: codesign treats "Frameworks/openbabel/3.2.1" as a nested bundle and refuses to
    # seal the app. main.cpp discovers whichever sub-folder holds the *.so plugins.
    obd = os.path.join(fw, "openbabel", "v" + os.path.basename(ob_src).replace(".", "_"))
    os.makedirs(obd)
    for n in ESSENTIAL_SO:
        src = os.path.join(ob_src, n)
        if os.path.isfile(src):
            dst = os.path.join(obd, n)
            shutil.copy2(src, dst)
            roots.append(dst)
    shutil.copytree(ob_data_dir(), os.path.join(res, "openbabel"))
    lic_dst = os.path.join(res, "licenses")
    os.makedirs(lic_dst, exist_ok=True)
    for lic in ("LICENSE", "THIRD_PARTY_LICENSES.md", "SOURCE-AVAILABILITY.md"):
        src_lic = os.path.join(PROJECT, lic)
        if os.path.isfile(src_lic):
            shutil.copy2(src_lic, lic_dst)
    if os.path.isdir(os.path.join(PROJECT, "LICENSES")):
        shutil.copytree(os.path.join(PROJECT, "LICENSES"), os.path.join(lic_dst, "LICENSES"), dirs_exist_ok=True)

    # Transitive dylib closure from the env
    queue, visited, missing = list(roots), set(), set()
    while queue:
        cur = queue.pop()
        if cur in visited:
            continue
        visited.add(cur)
        for dep in otool_deps(cur):
            if dep.startswith(("/usr/lib/", "/System/Library/")):
                continue
            name = os.path.basename(dep)
            if not dep.startswith(("@rpath/", "@loader_path/", "@executable_path/")):
                missing.add(f"{dep} (absolute, from {os.path.basename(cur)})")
            elif name != os.path.basename(cur):
                src = os.path.join(ENV, "lib", name)
                if os.path.lexists(src):
                    queue.append(copy_lib(src, fw, name))
                elif not os.path.exists(os.path.join(fw, name)):
                    missing.add(f"{dep} (from {os.path.basename(cur)})")
    if missing:
        sys.exit("Unresolved dylib dependencies:\n  " + "\n  ".join(sorted(missing)))
    log(f"Assembled {APP}")


def sign_and_verify():
    # Ad-hoc sign every Mach-O inside-out, then seal the bundle. An unsealed bundle is reported as
    # "damaged" by Gatekeeper once the dmg carries the quarantine flag.
    machos = []
    for root, _, files in os.walk(APP):
        for fn in files:
            p = os.path.join(root, fn)
            if fn.endswith((".dylib", ".so")) or (os.path.basename(root) == "MacOS" and fn in ("obabel", "jchemdraft-opsin")):
                machos.append(p)
    for p in sorted(machos, key=lambda x: -x.count("/")):
        run(["/usr/bin/codesign", "--force", "--sign", "-", "--timestamp=none", p], stdout=subprocess.DEVNULL)
    # Signing the bundle signs its main executable and seals Resources/ + nested code
    run(["/usr/bin/codesign", "--force", "--sign", "-", "--timestamp=none", APP])
    machos.append(os.path.join(APP, "Contents", "MacOS", "JChemDraft"))
    run(["/usr/bin/codesign", "--verify", "--deep", "--strict", "--verbose=2", APP])

    bad = []
    for p in machos:
        info = out(["/usr/bin/file", p])
        if "arm64" not in info:
            bad.append(f"not arm64: {p}")
        loads = "\n".join(out(["/usr/bin/otool", "-l", p]).splitlines()[1:])  # line 1 = the file's own path
        if ENV in loads or "/Users/" in loads or "/opt/homebrew" in loads:
            bad.append(f"build-machine path leaked into load commands: {p}")
        for line in out(["/usr/bin/otool", "-l", p]).splitlines():
            m = re.match(r"\s+minos\s+([0-9.]+)", line)
            if m and tuple(int(x) for x in m.group(1).split(".")) > tuple(int(x) for x in MIN_MACOS.split(".")):
                bad.append(f"minos {m.group(1)} > {MIN_MACOS}: {p}")
    if bad:
        sys.exit("Bundle verification failed:\n  " + "\n  ".join(bad))
    log(f"Verified {len(machos)} signed arm64 Mach-O files, no leaked paths, minos <= {MIN_MACOS}")


def smoke_test_bundle():
    """Run the BUNDLED executable headless: proves dyld can resolve everything from inside the .app,
    the bundled Vulkan loader + MoltenVK ICD enumerate the GPU, bundled standalone obabel converts
    SMILES end-to-end, and headless SVG export succeeds."""
    exe = os.path.join(APP, "Contents", "MacOS", "JChemDraft")
    clean = {k: v for k, v in os.environ.items()
             if not k.startswith(("DYLD_", "QT_", "VK_", "BABEL_", "CONDA_", "JCHEMDRAFT_"))}
    clean["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin"
    r = subprocess.run([exe, "--probe-gpu"], env=clean, text=True, capture_output=True, timeout=60)
    log(r.stdout.strip())
    if r.returncode != 0 or "Detected 0" in r.stdout:
        log(r.stderr[-4000:])
        sys.exit("Bundled --probe-gpu failed")

    # Verify bundled standalone obabel subprocess inside clean environment
    ob_bundled = os.path.join(APP, "Contents", "MacOS", "obabel")
    smiles_plugins = glob.glob(os.path.join(APP, "Contents", "Frameworks", "openbabel", "*", "smilesformat.so"))
    if len(smiles_plugins) != 1:
        sys.exit("Expected one bundled Open Babel SMILES plugin")
    ob_env = dict(clean, BABEL_LIBDIR=os.path.dirname(smiles_plugins[0]),
                  BABEL_DATADIR=os.path.join(APP, "Contents", "Resources", "openbabel"))
    ob_r = subprocess.run([ob_bundled, "-ismi", "-ocan"], input="CC(=O)Oc1ccccc1C(=O)O\n",
                          env=ob_env, text=True, capture_output=True, timeout=30)
    if ob_r.returncode != 0 or "c1" not in ob_r.stdout:
        log(ob_r.stderr[-2000:])
        sys.exit("Bundled standalone obabel conversion smoke test failed")
    log(f"Bundled standalone obabel OK: {ob_r.stdout.strip()}")

    # Verify bundled zero-JVM jchemdraft-opsin helper inside clean environment (no JAVA_HOME)
    opsin_bundled = os.path.join(APP, "Contents", "MacOS", "jchemdraft-opsin")
    if os.path.isfile(opsin_bundled):
        op_r = subprocess.run([opsin_bundled, "-osmi"], input="(2R)-butan-2-ol\nspiro[4.5]decan-2-one\n",
                              env=clean, text=True, capture_output=True, timeout=30)
        lines = [ln.strip() for ln in op_r.stdout.splitlines() if ln.strip()]
        if op_r.returncode != 0 or len(lines) != 2 or "O" not in lines[0]:
            log(op_r.stderr[-2000:])
            sys.exit("Bundled standalone jchemdraft-opsin smoke test failed")
        log(f"Bundled standalone jchemdraft-opsin OK: {lines}")

    # Verify headless CDXML -> SVG export from bundled .app
    sample_cdxml = os.path.join(PROJECT, "docs", "manual", "structure.cdxml")
    with tempfile.TemporaryDirectory(dir=BUILD) as scratch:
        tmp_svg = os.path.join(scratch, "smoke_export.svg")
        exp_env = dict(clean, QT_QPA_PLATFORM="offscreen")
        exp_r = subprocess.run([exe, sample_cdxml, "--export", tmp_svg],
                               env=exp_env, text=True, capture_output=True, timeout=60)
        if exp_r.returncode != 0 or not os.path.isfile(tmp_svg) or os.path.getsize(tmp_svg) < 200:
            log(exp_r.stderr[-2000:])
            sys.exit("Bundled headless SVG export smoke test failed")
        log("Bundled headless SVG export OK")

        # Verify bundled 3D Vulkan Offscreen & EHT HOMO Orbital Render smoke test
        tmp_xyz = os.path.join(scratch, "water.xyz")
        open(tmp_xyz, "w").write("3\nWater 3D Smoke\nO 0.0000 0.0000 0.1173\nH 0.0000 0.7572 -0.4692\nH 0.0000 -0.7572 -0.4692\n")
        tmp_3d_png = os.path.join(scratch, "smoke_3d.png")
        r3d = subprocess.run([exe, "--render-3d", tmp_xyz, "--with-eht-homo", "--output", tmp_3d_png],
                             env=exp_env, text=True, capture_output=True, timeout=60)
        if r3d.returncode != 0 or not os.path.isfile(tmp_3d_png) or os.path.getsize(tmp_3d_png) < 1000:
            log(r3d.stdout[-2000:])
            log(r3d.stderr[-2000:])
            sys.exit("Bundled headless 3D Vulkan render smoke test failed")
        log(f"Bundled headless 3D Vulkan render OK: {r3d.stdout.strip()}")


def make_dmg(version):
    os.makedirs(DIST, exist_ok=True)
    dmg = os.path.join(DIST, f"JChemDraft-{version}-macOS-arm64.dmg")
    stage = os.path.join(BUILD, "dmg-stage")
    shutil.rmtree(stage, ignore_errors=True)
    os.makedirs(stage)
    run(["/usr/bin/ditto", APP, os.path.join(stage, "JChemDraft.app")])
    os.symlink("/Applications", os.path.join(stage, "Applications"))
    for lic in ("LICENSE", "THIRD_PARTY_LICENSES.md", "SOURCE-AVAILABILITY.md"):
        src_lic = os.path.join(PROJECT, lic)
        if os.path.isfile(src_lic):
            shutil.copy2(src_lic, stage)
    if os.path.isdir(os.path.join(PROJECT, "LICENSES")):
        shutil.copytree(os.path.join(PROJECT, "LICENSES"), os.path.join(stage, "LICENSES"))
    if os.path.exists(dmg):
        os.remove(dmg)
    run(["/usr/bin/hdiutil", "create", "-volname", "JChemDraft", "-srcfolder", stage,
         "-fs", "HFS+", "-format", "UDZO", "-imagekey", "zlib-level=9", "-ov", dmg])
    run(["/usr/bin/hdiutil", "verify", dmg])
    shutil.rmtree(stage, ignore_errors=True)
    log(f"SUCCESS: {dmg} ({os.path.getsize(dmg) / 2**20:.1f} MiB)")
    return dmg


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-dmg", action="store_true")
    ap.add_argument("--skip-tests", action="store_true")
    ap.add_argument("--without-opsin", action="store_true", help="skip building/bundling standalone jchemdraft-opsin")
    ap.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 8)
    a = ap.parse_args()
    if sys.platform != "darwin":
        sys.exit("build_macos_native.py must run on macOS.")
    check_env()
    ver = project_version()
    opsin_src = None if a.without_opsin else ensure_opsin_helper()
    configure_and_build(a.jobs)
    if not a.skip_tests:
        run_tests(opsin_src)
    assemble_app(ver, opsin_src)
    sign_and_verify()
    smoke_test_bundle()
    if not a.no_dmg:
        make_dmg(ver)


if __name__ == "__main__":
    main()
