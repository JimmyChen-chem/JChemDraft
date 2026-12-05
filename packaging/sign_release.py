#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
"""Digital Code-Signing & Release Manifest Signer for JChemDraft — Signer: Jimmy.

Generates (or reuses) a self-signed X.509 Code Signing certificate with Subject:
    CN=Jimmy, O=Jimmy
and provides:
  1. `sign_pe(pe_path)`: Embeds a PKCS#7 / Authenticode WIN_CERTIFICATE signature
     into Windows PE32 / PE32+ executables (`.exe`) and updates the PE CheckSum.
  2. `sign_dist_manifest(dist_dir)`: Writes `Jimmy-CodeSign.crt`, `SHA256SUMS.txt`,
     and detached RSA-SHA256 signature `SHA256SUMS.sig` across release packages.
"""
import hashlib
import os
import struct
import subprocess
import sys
import tempfile

PROJECT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
CERT_DIR = os.path.join(PROJECT, "packaging", "certs")
KEY_PEM = os.path.join(CERT_DIR, "jimmy_codesign_key.pem")
CERT_PEM = os.path.join(CERT_DIR, "jimmy_codesign_cert.pem")


def ensure_jimmy_certificate():
    os.makedirs(CERT_DIR, exist_ok=True)
    if os.path.isfile(KEY_PEM) and os.path.isfile(CERT_PEM):
        subj = subprocess.check_output(
            ["openssl", "x509", "-in", CERT_PEM, "-noout", "-subject"], text=True
        )
        if "Jimmy" in subj:
            return KEY_PEM, CERT_PEM

    openssl_cnf = """[req]
distinguished_name = dn
x509_extensions = v3_cs
prompt = no

[dn]
CN = Jimmy
O = Jimmy

[v3_cs]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = critical,codeSigning
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid,issuer
"""
    with tempfile.NamedTemporaryFile("w", suffix=".cnf", delete=False) as tf:
        tf.write(openssl_cnf)
        cnf_path = tf.name
    try:
        subprocess.run(
            [
                "openssl", "req", "-x509", "-newkey", "rsa:3072", "-nodes",
                "-keyout", KEY_PEM, "-out", CERT_PEM,
                "-sha256", "-days", "3650", "-config", cnf_path,
            ],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        os.chmod(KEY_PEM, 0o600)
    finally:
        if os.path.exists(cnf_path):
            os.remove(cnf_path)
    return KEY_PEM, CERT_PEM


def _pe_offsets(data: bytes):
    if len(data) < 0x100 or data[:2] != b"MZ":
        raise ValueError("Not a valid MZ/PE executable")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\x00\x00":
        raise ValueError("Missing PE\\0\\0 header signature")
    opt_off = pe_off + 24
    size_of_opt = struct.unpack_from("<H", data, pe_off + 20)[0]
    magic = struct.unpack_from("<H", data, opt_off)[0]
    checksum_off = opt_off + 64
    if magic == 0x20B:      # PE32+ (x86_64): DataDirectory[0] at +112, Security [4] at +144
        num_dd = struct.unpack_from("<I", data, opt_off + 108)[0]
        sec_dir_off = opt_off + 144
        min_opt = 152
    elif magic == 0x10B:    # PE32 (x86, e.g. NSIS stub): DataDirectory[0] at +96, Security [4] at +128
        num_dd = struct.unpack_from("<I", data, opt_off + 92)[0]
        sec_dir_off = opt_off + 128
        min_opt = 136
    else:
        raise ValueError(f"Unsupported PE OptionalHeader magic: 0x{magic:04x}")
    if size_of_opt < min_opt or num_dd < 5:
        raise ValueError(f"PE header lacks Security DataDirectory (size={size_of_opt}, num_dd={num_dd})")
    return checksum_off, sec_dir_off


def _compute_pe_checksum(buf: bytearray, checksum_off: int) -> int:
    struct.pack_into("<I", buf, checksum_off, 0)
    total = 0
    pad_len = len(buf) % 2
    mv = bytes(buf) + (b"\x00" if pad_len else b"")
    for (word,) in struct.iter_unpack("<H", mv):
        total += word
        total = (total & 0xFFFF) + (total >> 16)
    total = (total & 0xFFFF) + (total >> 16)
    return (total + len(buf)) & 0xFFFFFFFF


def _build_spc_indirect_data(pe_sha256: bytes) -> bytes:
    assert len(pe_sha256) == 32
    # SpcAttributeTypeAndOptionalValue (SPC_PE_IMAGE_DATA_OBJID = 1.3.6.1.4.1.311.2.1.15)
    spc_attr = bytes.fromhex(
        "3015"
        "060a2b06010401823702010f"
        "3007030100a0028200"
    )
    # DigestInfo (SHA-256 = 2.16.840.1.101.3.4.2.1)
    digest_info = bytes.fromhex("3031300d060960864801650304020105000420") + pe_sha256
    body = spc_attr + digest_info
    assert len(body) == 0x4A
    return b"\x30\x4a" + body


def sign_pe(pe_path: str):
    key_pem, cert_pem = ensure_jimmy_certificate()
    raw = bytearray(open(pe_path, "rb").read())
    checksum_off, sec_dir_off = _pe_offsets(raw)

    # Strip any prior certificate table if re-signing
    old_cert_off, old_cert_len = struct.unpack_from("<II", raw, sec_dir_off)
    if old_cert_off > 0 and old_cert_off + old_cert_len <= len(raw):
        del raw[old_cert_off:]
    struct.pack_into("<II", raw, sec_dir_off, 0, 0)
    struct.pack_into("<I", raw, checksum_off, 0)

    # Pad image to 8-byte boundary before Authenticode hashing
    if len(raw) % 8 != 0:
        raw.extend(b"\x00" * (8 - (len(raw) % 8)))

    # Authenticode SHA-256 excludes CheckSum (4B) and Certificate Table entry (8B)
    h = hashlib.sha256()
    h.update(raw[:checksum_off])
    h.update(raw[checksum_off + 4:sec_dir_off])
    h.update(raw[sec_dir_off + 8:])
    spc_der = _build_spc_indirect_data(h.digest())

    with tempfile.NamedTemporaryFile("wb", suffix=".der", delete=False) as tf_in:
        tf_in.write(spc_der)
        in_path = tf_in.name
    out_path = in_path + ".p7b"
    try:
        subprocess.run(
            [
                "openssl", "cms", "-sign", "-binary", "-nodetach", "-nosmimecap",
                "-in", in_path, "-signer", cert_pem, "-inkey", key_pem,
                "-outform", "DER", "-out", out_path, "-md", "sha256",
                "-econtent_type", "1.3.6.1.4.1.311.2.1.4",
            ],
            check=True,
        )
        pkcs7_der = open(out_path, "rb").read()
    finally:
        for p in (in_path, out_path):
            if os.path.exists(p):
                os.remove(p)

    # WIN_CERTIFICATE: dwLength (includes 8B header), wRevision=0x0200, wCertificateType=0x0002
    win_cert_raw_len = 8 + len(pkcs7_der)
    pad = (8 - (win_cert_raw_len % 8)) % 8
    win_cert_padded_len = win_cert_raw_len + pad
    win_cert = struct.pack("<IHH", win_cert_padded_len, 0x0200, 0x0002) + pkcs7_der + (b"\x00" * pad)

    cert_table_offset = len(raw)
    raw.extend(win_cert)
    struct.pack_into("<II", raw, sec_dir_off, cert_table_offset, win_cert_padded_len)
    pe_csum = _compute_pe_checksum(raw, checksum_off)
    struct.pack_into("<I", raw, checksum_off, pe_csum)

    with open(pe_path, "wb") as f:
        f.write(raw)
    print(f"Signed PE (Signer=Jimmy): {pe_path} (cert_offset=0x{cert_table_offset:x}, len={win_cert_padded_len})")


def sign_dist_manifest(dist_dir: str):
    key_pem, cert_pem = ensure_jimmy_certificate()
    os.makedirs(dist_dir, exist_ok=True)
    pub_crt = os.path.join(dist_dir, "Jimmy-CodeSign.crt")
    with open(CERT_PEM, "rb") as src, open(pub_crt, "wb") as dst:
        dst.write(src.read())

    pkg_exts = (".tar.gz", ".exe", ".dmg")
    entries = sorted(
        fn for fn in os.listdir(dist_dir)
        if fn.endswith(pkg_exts) and os.path.isfile(os.path.join(dist_dir, fn))
    )
    lines = ["# JChemDraft Release SHA-256 Checksums — Signed by Jimmy\n"]
    for fn in entries:
        fp = os.path.join(dist_dir, fn)
        digest = hashlib.sha256(open(fp, "rb").read()).hexdigest()
        lines.append(f"{digest}  {fn}\n")

    sums_path = os.path.join(dist_dir, "SHA256SUMS.txt")
    sig_path = os.path.join(dist_dir, "SHA256SUMS.sig")
    with open(sums_path, "w") as f:
        f.writelines(lines)

    subprocess.run(
        ["openssl", "dgst", "-sha256", "-sign", key_pem, "-out", sig_path, sums_path],
        check=True,
    )
    print(f"Signed release manifest (Signer=Jimmy): {sums_path} + {sig_path}")


def sign_platform_manifest(dist_dir: str, platform: str, version: str = ""):
    """Per-host signing (0.6.0 split): the Mac signs only the macOS dmg, the Fedora host signs the Linux and
    Windows packages. Writes SHA256SUMS-<platform>.txt + .sig covering only `JChemDraft-<version>-<platform>-*`
    packages, so neither host overwrites the other's manifest. Both hosts must use the same Jimmy key pair
    (compare `openssl x509 -in packaging/certs/jimmy_codesign_cert.pem -noout -fingerprint -sha256`)."""
    key_pem, _ = ensure_jimmy_certificate()
    os.makedirs(dist_dir, exist_ok=True)
    with open(CERT_PEM, "rb") as src, open(os.path.join(dist_dir, "Jimmy-CodeSign.crt"), "wb") as dst:
        dst.write(src.read())
    pkg_exts = (".tar.gz", ".exe", ".dmg")
    prefix = f"JChemDraft-{version}-" if version else "JChemDraft-"
    entries = sorted(
        fn for fn in os.listdir(dist_dir)
        if fn.endswith(pkg_exts) and fn.startswith(prefix) and f"-{platform}-" in fn
        and os.path.isfile(os.path.join(dist_dir, fn))
    )
    if not entries:
        sys.exit(f"No {platform} packages matching {prefix}* in {dist_dir}")
    lines = [f"# JChemDraft {version or ''} {platform} SHA-256 Checksums — Signed by Jimmy\n".replace("  ", " ")]
    for fn in entries:
        digest = hashlib.sha256(open(os.path.join(dist_dir, fn), "rb").read()).hexdigest()
        lines.append(f"{digest}  {fn}\n")
    sums_path = os.path.join(dist_dir, f"SHA256SUMS-{platform}.txt")
    sig_path = os.path.join(dist_dir, f"SHA256SUMS-{platform}.sig")
    with open(sums_path, "w") as f:
        f.writelines(lines)
    subprocess.run(["openssl", "dgst", "-sha256", "-sign", key_pem, "-out", sig_path, sums_path], check=True)
    print(f"Signed {platform} manifest (Signer=Jimmy): {sums_path} + {sig_path}")


if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "--pe":
        for p in sys.argv[2:]:
            sign_pe(p)
    elif len(sys.argv) >= 3 and sys.argv[1] == "--manifest":
        sign_dist_manifest(sys.argv[2])
    elif len(sys.argv) >= 4 and sys.argv[1] == "--platform-manifest":
        # sign_release.py --platform-manifest dist macOS 0.6.0   (Mac)
        # sign_release.py --platform-manifest dist Linux 0.6.0   /  ... Windows 0.6.0   (Fedora)
        sign_platform_manifest(sys.argv[2], sys.argv[3], sys.argv[4] if len(sys.argv) >= 5 else "")
    else:
        ensure_jimmy_certificate()
        print(f"Ready: {CERT_PEM}")
