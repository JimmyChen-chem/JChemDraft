#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build JChemDraft for Linux x86_64 and package a portable, self-contained tarball.

    python3 packaging/build_linux.py

Output: dist/JChemDraft-<ver>-Linux-x86_64.tar.gz
    JChemDraft/jchemdraft     <- double-click / run directly (RPATH $ORIGIN/lib)
    JChemDraft/install.sh     <- app menu entry + chick icon + .cdxml/.mol/.sdf association
Bundles Qt 6, OpenBabel, ICU, OpenSSL and libstdc++; relies on the system for glibc, GPU/Vulkan
drivers, X11/Wayland, fontconfig/freetype and GTK (these must match the user's desktop).
"""
import glob
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile

PROJECT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
BUILD = os.path.join(PROJECT, "build-linux-x86_64")
STAGE_ROOT = os.path.join(BUILD, "stage")
APPDIR = os.path.join(STAGE_ROOT, "JChemDraft")
DIST = os.path.join(PROJECT, "dist")
LINUX_PKG = os.path.join(PROJECT, "packaging", "linux")
QT_PLUGIN_DIR = "/usr/lib64/qt6/plugins"
OB_PLUGIN_DIR = "/usr/lib64/openbabel3"

QT_PLUGINS = {
    "platforms": ["libqxcb.so", "libqwayland.so", "libqoffscreen.so"],
    "xcbglintegrations": ["libqxcb-egl-integration.so", "libqxcb-glx-integration.so"],
    "wayland-shell-integration": ["libxdg-shell.so"],
    "wayland-decoration-client": ["libadwaita.so", "libbradient.so"],
    "wayland-graphics-integration-client": ["libqt-plugin-wayland-egl.so", "libshm-emulation-server.so"],
    "platformthemes": ["libqxdgdesktopportal.so", "libqgtk3.so"],
    "platforminputcontexts": ["libcomposeplatforminputcontextplugin.so", "libibusplatforminputcontextplugin.so",
                              "libfcitx5platforminputcontextplugin.so"],
    "imageformats": ["libqsvg.so", "libqjpeg.so", "libqico.so", "libqgif.so", "libqwebp.so", "libqtiff.so"],
    "iconengines": ["libqsvgicon.so"],
}

REQUIRED_QT_PLUGINS = {
    "platforms": {"libqxcb.so", "libqoffscreen.so"},
    "imageformats": {"libqsvg.so", "libqjpeg.so", "libqico.so", "libqgif.so"},
    "iconengines": {"libqsvgicon.so"},
}

ESSENTIAL_OB = [
    "smilesformat.so", "mdlformat.so", "inchiformat.so", "pdbformat.so", "mol2format.so",
    "xyzformat.so", "rxnformat.so", "chemdrawcdx.so", "cdxmlformat.so", "cmlformat.so",
    "copyformat.so", "asciiformat.so", "svgformat.so", "wlnformat.so",
    "plugin_ops.so", "plugin_forcefields.so", "plugin_charges.so",
    "plugin_descriptors.so", "plugin_fingerprints.so",
]

# Libraries that MUST come from the user's system (ABI tied to kernel, GPU driver, display server,
# font configuration or desktop theme). Everything else reachable from the binary is bundled.
SYSTEM_LIB_PATTERNS = [
    r"ld-linux.*", r"libc\.so.*", r"libm\.so.*", r"libdl\.so.*", r"libpthread\.so.*", r"librt\.so.*",
    r"libresolv\.so.*", r"libutil\.so.*", r"libgcc_s\.so.*",
    r"libGL.*", r"libEGL.*", r"libOpenGL.*", r"libGLX.*", r"libGLdispatch.*", r"libgbm.*", r"libdrm.*",
    r"libvulkan\.so.*",
    r"libX.*", r"libxcb.*", r"libxkbcommon.*", r"libwayland.*", r"libSM\.so.*", r"libICE\.so.*",
    r"libfontconfig.*", r"libfreetype.*", r"libharfbuzz.*", r"libgraphite2.*", r"libexpat.*",
    r"libdbus-1.*", r"libsystemd.*", r"libudev.*",
    r"libglib-2.*", r"libgobject-2.*", r"libgio-2.*", r"libgmodule-2.*", r"libgthread-2.*",
    r"libgtk-3.*", r"libgdk-3.*", r"libgdk_pixbuf.*", r"libpango.*", r"libcairo.*", r"libatk.*",
    r"libatspi.*", r"libepoxy.*", r"libfribidi.*", r"libthai.*", r"libdatrie.*", r"libpixman.*",
    r"libasound.*", r"libpulse.*", r"libffi.*", r"libmount.*", r"libblkid.*", r"libuuid.*",
    r"libselinux.*", r"libpcre2-8.*", r"libcap.*", r"libgcrypt.*", r"libgpg-error.*", r"liblzma.*",
    r"libibus-1.*", r"libFcitx5.*", r"libdecor.*", r"libcloudproviders.*", r"libtinysparql.*",
    r"libsqlite3.*", r"libjbig.*",
    r"libLerc.*", r"libdeflate.*", r"libz\.so.*",
    r"libglycin.*", r"libjson-glib.*", r"libseccomp.*", r"librsvg.*", r"libxml2\.so\.2.*",
]


def run(cmd, **kw):
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True, **kw)


def project_version():
    m = re.search(r"project\(\s*jchemdraft\s+VERSION\s+([0-9.]+)", open(os.path.join(PROJECT, "CMakeLists.txt")).read())
    return m.group(1) if m else "0.0.0"


def configure_and_build():
    run(["cmake", "-S", PROJECT, "-B", BUILD,
         "-DCMAKE_BUILD_TYPE=Release",
         "-DJCHEMDRAFT_BUILD_TESTS=OFF",
         "-DCMAKE_BUILD_RPATH=$ORIGIN/lib",
         "-DCMAKE_EXE_LINKER_FLAGS=-Wl,--disable-new-dtags"])  # DT_RPATH also covers transitive deps
    run(["cmake", "--build", BUILD, "-j", str(os.cpu_count() or 8)])


def is_system_lib(name):
    return any(re.fullmatch(p, name) for p in SYSTEM_LIB_PATTERNS)


def ldd(path):
    out = subprocess.run(["ldd", path], capture_output=True, text=True).stdout
    deps = []
    for line in out.splitlines():
        m = re.match(r"\s*(\S+)\s+=>\s+(/\S+)", line)
        if m:
            deps.append((m.group(1), m.group(2)))
        elif "not found" in line:
            sys.exit(f"Unresolved dependency of {path}: {line.strip()}")
    return deps


def glibc_requirement(paths):
    best = (0, 0)
    for p in paths:
        out = subprocess.run(["objdump", "-T", p], capture_output=True, text=True).stdout
        for maj, mnr in re.findall(r"GLIBC_(\d+)\.(\d+)", out):
            best = max(best, (int(maj), int(mnr)))
    return f"{best[0]}.{best[1]}"


def make_icons():
    from PIL import Image  # system python3-pillow
    src = Image.open(os.path.join(PROJECT, "resources", "icons", "jchemdraft_1024.png")).convert("RGBA")
    for s in (16, 22, 24, 32, 48, 64, 128, 256, 512):
        d = os.path.join(APPDIR, "icons", "hicolor", f"{s}x{s}", "apps")
        os.makedirs(d, exist_ok=True)
        src.resize((s, s), Image.LANCZOS).save(os.path.join(d, "jchemdraft.png"))
    shutil.copy2(os.path.join(PROJECT, "resources", "icons", "jchemdraft_256.png"),
                 os.path.join(APPDIR, "jchemdraft.png"))


def stage(version):
    shutil.rmtree(STAGE_ROOT, ignore_errors=True)
    lib_dir = os.path.join(APPDIR, "lib")
    os.makedirs(lib_dir)

    exe = os.path.join(APPDIR, "jchemdraft")
    shutil.copy2(os.path.join(BUILD, "jchemdraft"), exe)
    rpath = subprocess.run(["readelf", "-d", exe], capture_output=True, text=True).stdout
    if "(RPATH)" not in rpath or "$ORIGIN/lib" not in rpath:
        sys.exit("jchemdraft lacks DT_RPATH $ORIGIN/lib")
    if any("openbabel" in name.lower() for name, _ in ldd(exe)):
        sys.exit("jchemdraft must remain process-isolated from libopenbabel")

    roots = [exe]
    for sub, names in QT_PLUGINS.items():
        d = os.path.join(APPDIR, "plugins", sub)
        os.makedirs(d, exist_ok=True)
        req_set = REQUIRED_QT_PLUGINS.get(sub, set())
        for n in names:
            src = os.path.join(QT_PLUGIN_DIR, sub, n)
            if os.path.isfile(src):
                shutil.copy2(src, d)
                roots.append(os.path.join(d, n))
            elif n in req_set:
                sys.exit(f"Required Qt plugin missing: {src}")

    bundled, queue = {}, list(roots)
    while queue:
        for name, path in ldd(queue.pop()):
            if name in bundled or is_system_lib(name):
                continue
            dst = os.path.join(lib_dir, name)
            shutil.copy2(os.path.realpath(path), dst)
            bundled[name] = dst
            queue.append(dst)

    # Aggregate standalone external Open Babel CLI (`obabel`, GPL-2.0-only) in a separate tools dir
    ob_bin = shutil.which("obabel")
    if ob_bin and os.path.isdir(OB_PLUGIN_DIR):
        ob_root = os.path.join(APPDIR, "tools", "openbabel")
        ob_plug = os.path.join(ob_root, "plugins")
        ob_lib = os.path.join(ob_root, "lib")
        os.makedirs(ob_plug, exist_ok=True)
        os.makedirs(ob_lib, exist_ok=True)
        ob_exe = os.path.join(ob_root, "obabel")
        shutil.copy2(os.path.realpath(ob_bin), ob_exe)
        os.chmod(ob_exe, 0o755)
        ob_roots = [ob_exe]
        for n in ESSENTIAL_OB:
            src = os.path.join(OB_PLUGIN_DIR, n)
            if os.path.isfile(src):
                shutil.copy2(src, ob_plug)
                ob_roots.append(os.path.join(ob_plug, n))
        ob_data = sorted(glob.glob("/usr/share/openbabel/*"))[-1]
        shutil.copytree(ob_data, os.path.join(ob_root, "data"))
        ob_bundled, ob_q = {}, list(ob_roots)
        while ob_q:
            for name, path in ldd(ob_q.pop()):
                if name in ob_bundled or name in bundled or is_system_lib(name):
                    continue
                dst = os.path.join(ob_lib, name)
                shutil.copy2(os.path.realpath(path), dst)
                ob_bundled[name] = dst
                ob_q.append(dst)

    # Bundle standalone zero-JVM OPSIN 2.9.0 helper (`jchemdraft-opsin`, MIT with GraalVM CE GPL-2.0-with-Classpath-exception)
    opsin_src = os.path.join(PROJECT, "build-opsin-cache", "linux-x86_64", "jchemdraft-opsin")
    if not os.path.isfile(opsin_src):
        run([sys.executable, os.path.join(PROJECT, "tools", "build_opsin_native.py"), "--out", opsin_src])
    opsin_dir = os.path.join(APPDIR, "tools", "opsin")
    os.makedirs(opsin_dir, exist_ok=True)
    opsin_exe = os.path.join(opsin_dir, "jchemdraft-opsin")
    shutil.copy2(opsin_src, opsin_exe)
    os.chmod(opsin_exe, 0o755)
    for name, _ in ldd(opsin_exe):
        if not is_system_lib(name):
            sys.exit(f"jchemdraft-opsin links non-system library: {name}")
    op_smoke = subprocess.run([opsin_exe, "-osmi"], input="(2R)-butan-2-ol\n",
                              env={"PATH": "/usr/bin:/bin"}, text=True, capture_output=True, check=True)
    if "O" not in op_smoke.stdout:
        sys.exit(f"Bundled jchemdraft-opsin smoke test failed: {op_smoke.stdout!r}")

    for lic in ("LICENSE", "THIRD_PARTY_LICENSES.md", "SOURCE-AVAILABILITY.md"):
        src_lic = os.path.join(PROJECT, lic)
        if os.path.isfile(src_lic):
            shutil.copy2(src_lic, APPDIR)
    lic_dir = os.path.join(PROJECT, "LICENSES")
    if os.path.isdir(lic_dir):
        shutil.copytree(lic_dir, os.path.join(APPDIR, "LICENSES"), dirs_exist_ok=True)

    with open(os.path.join(APPDIR, "qt.conf"), "w") as f:
        f.write("[Paths]\nPrefix = .\nPlugins = plugins\n")

    make_icons()
    share = os.path.join(APPDIR, "share")
    os.makedirs(share)
    for fn in ("jchemdraft.desktop.in", "jchemdraft-mime.xml"):
        shutil.copy2(os.path.join(LINUX_PKG, fn), share)
    for fn in ("install.sh", "uninstall.sh"):
        shutil.copy2(os.path.join(LINUX_PKG, fn), APPDIR)
        os.chmod(os.path.join(APPDIR, fn), 0o755)

    glibc = glibc_requirement([exe, opsin_exe] + list(bundled.values()))
    readme = open(os.path.join(LINUX_PKG, "README.txt")).read().replace("@VERSION@", version)
    readme = re.sub(r"glibc >= [0-9.]+", f"glibc >= {glibc}", readme)
    open(os.path.join(APPDIR, "README.txt"), "w").write(readme)

    # "Click to run" launcher inside the folder (GNOME/KDE run .desktop files; %k = this file's path)
    launcher = open(os.path.join(LINUX_PKG, "jchemdraft.desktop.in")).read()
    launcher = launcher.replace("TryExec=@EXEC@\n", "")
    launcher = launcher.replace("Exec=@EXEC@ %F", r'Exec=sh -c "exec \\"\\$(dirname \\"\\$1\\")/jchemdraft\\" \\"\\$2\\"" sh %k %f')
    path = os.path.join(APPDIR, "JChemDraft.desktop")
    open(path, "w").write(launcher)
    os.chmod(path, 0o755)

    print(f"Staged {APPDIR}: {len(bundled)} bundled libraries, requires glibc >= {glibc}")
    verify_staged_codecs(exe)


def verify_staged_codecs(exe):
    """Verify the staged binary decodes JPEG/GIF and writes PNG using ONLY staged Qt plugins."""
    from PIL import Image
    with tempfile.TemporaryDirectory(prefix="jcd_stage_codec_") as td:
        env = dict(os.environ, QT_QPA_PLATFORM="offscreen",
                   QT_PLUGIN_PATH=os.path.join(APPDIR, "plugins"),
                   JCHEMDRAFT_DISABLE_UPDATE_CHECK="1")
        for fmt, attr, color, label in [
            ("JPEG", "JPEG", (220, 40, 40), "JPEG"),
            ("GIF", "GIF", (30, 180, 50), "GIF"),
        ]:
            buf = io.BytesIO()
            Image.new("RGB", (16, 16), color).save(buf, format=fmt)
            img_hex = buf.getvalue().hex().upper()
            cdxml_path = os.path.join(td, f"codec_check_{label.lower()}.cdxml")
            out_png = os.path.join(td, f"codec_out_{label.lower()}.png")
            with open(cdxml_path, "w", encoding="utf-8") as f:
                f.write(
                    '<?xml version="1.0" encoding="UTF-8"?>\n'
                    '<CDXML CreationProgram="JChemDraft" BoundingBox="0 0 200 200">'
                    '<page id="1" BoundingBox="0 0 200 200">'
                    f'<embeddedobject id="2" BoundingBox="20 20 120 120" {attr}="{img_hex}"/>'
                    '</page></CDXML>\n'
                )
            run([exe, cdxml_path, "--export", out_png], env=env)
            if not os.path.isfile(out_png):
                sys.exit(f"Staged codec smoke check failed ({label}): output PNG not created")
            im = Image.open(out_png).convert("RGB")
            px = im.getpixel((im.width // 2, im.height // 2))
            if fmt == "JPEG" and not (px[0] > 160 and px[1] < 100 and px[2] < 100):
                sys.exit(f"Staged JPEG decode verification failed: center pixel was {px}, expected red")
            if fmt == "GIF" and not (px[1] > 130 and px[0] < 90 and px[2] < 100):
                sys.exit(f"Staged GIF decode verification failed: center pixel was {px}, expected green")
        # Also verify staged 3D Vulkan Offscreen & EHT HOMO Orbital Render
        xyz_path = os.path.join(td, "water.xyz")
        out_3d = os.path.join(td, "smoke_3d.png")
        with open(xyz_path, "w", encoding="utf-8") as f:
            f.write("3\nWater 3D Smoke\nO 0.0000 0.0000 0.1173\nH 0.0000 0.7572 -0.4692\nH 0.0000 -0.7572 -0.4692\n")
        run([exe, "--render-3d", xyz_path, "--with-eht-homo", "--output", out_3d], env=env)
        if not os.path.isfile(out_3d) or os.path.getsize(out_3d) < 1000:
            sys.exit("Staged 3D Vulkan EHT HOMO render smoke check failed")
    print("Staged codec & 3D render check OK: bundled JPEG/GIF/PNG plugins and 3D EHT HOMO rendered cleanly")


def make_tarball(version):
    os.makedirs(DIST, exist_ok=True)
    out = os.path.join(DIST, f"JChemDraft-{version}-Linux-x86_64.tar.gz")
    run(["tar", "--owner=0", "--group=0", "-czf", out, "-C", STAGE_ROOT, "JChemDraft"])
    print(f"SUCCESS: {out} ({os.path.getsize(out) / 2**20:.1f} MiB)")


if __name__ == "__main__":
    ver = project_version()
    configure_and_build()
    stage(ver)
    make_tarball(ver)
