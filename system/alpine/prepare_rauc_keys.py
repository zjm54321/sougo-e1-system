#!/usr/bin/env python3
"""Validate existing RAUC identities; create a local PKI only when absent."""

from __future__ import annotations

import argparse
import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/build"))
from common import REPO_ROOT, capture, paths, require, run, stamp


def matching(key: Path, cert: Path) -> None:
    """Require a certificate to match its supplied private key."""
    require(capture("openssl", "pkey", "-in", key, "-pubout")
            == capture("openssl", "x509", "-in", cert, "-pubkey", "-noout"),
            f"Private key does not match certificate: {cert}")


def prepare() -> None:
    """Never replace an existing trust anchor or generate an identity in CI."""
    keys = REPO_ROOT / "system/keys"
    work, _ = paths()
    keys.mkdir(parents=True, exist_ok=True)
    work.mkdir(parents=True, exist_ok=True)
    ca_cert, ca_key = keys / "rauc-ca.cert.pem", keys / "rauc-ca.key.pem"
    cert = Path(os.environ.get("RAUC_SIGNING_CERT") or keys / "rauc-release.cert.pem")
    key = Path(os.environ.get("RAUC_SIGNING_KEY") or keys / "rauc-release.key.pem")
    if all(item.is_file() and item.stat().st_size for item in (ca_cert, cert, key)):
        run("openssl", "verify", "-CAfile", ca_cert, "-purpose", "any", cert)
        matching(key, cert)
        key.chmod(0o600)
        return
    require(os.environ.get("CI", "false") != "true",
            "CI requires an existing CA certificate, release certificate and RAUC_SIGNING_KEY.")
    for identity_cert, identity_key in ((ca_cert, ca_key), (cert, key)):
        require(not identity_cert.is_symlink() and not identity_key.is_symlink(), "Refusing symlinked PKI identity")
        require(not identity_cert.exists() or identity_key.exists(), f"Restore matching key: {identity_key}")
    for item in (ca_key, key):
        if not item.exists():
            previous = os.umask(0o077)
            try:
                run("openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:4096", "-out", item)
            finally:
                os.umask(previous)
    if not ca_cert.exists():
        run("openssl", "req", "-new", "-x509", "-sha256", "-days", "3650", "-key", ca_key, "-out", ca_cert,
            "-subj", "/O=Sogou E1/CN=Sogou E1 RAUC Root CA",
            "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign",
            "-addext", "subjectKeyIdentifier=hash", "-addext", "authorityKeyIdentifier=keyid:always,issuer")
    with tempfile.TemporaryDirectory(prefix="rauc-pki.", dir=work) as directory:
        temporary = Path(directory)
        if not cert.exists():
            csr, extensions = temporary / "release.csr.pem", temporary / "extensions.conf"
            run("openssl", "req", "-new", "-sha256", "-key", key, "-out", csr,
                "-subj", "/O=Sogou E1/CN=Sogou E1 RAUC Release Signer")
            extensions.write_text("[v3_release]\nbasicConstraints=critical,CA:FALSE\nsubjectKeyIdentifier=hash\n"
                                  "authorityKeyIdentifier=keyid:always,issuer\nkeyUsage=critical,digitalSignature\n"
                                  "extendedKeyUsage=critical,codeSigning\n")
            run("openssl", "x509", "-req", "-sha256", "-days", "3650", "-in", csr, "-CA", ca_cert,
                "-CAkey", ca_key, "-set_serial", "0x" + capture("openssl", "rand", "-hex", "16"),
                "-extfile", extensions, "-extensions", "v3_release", "-out", cert)
    for item in (ca_key, key):
        item.chmod(0o600)
    for item in (ca_cert, cert):
        item.chmod(0o644)
    run("openssl", "verify", "-check_ss_sig", "-CAfile", ca_cert, ca_cert)
    run("openssl", "verify", "-CAfile", ca_cert, "-purpose", "any", cert)
    text = capture("openssl", "x509", "-in", cert, "-noout", "-text")
    require("Code Signing" in text and "CA:FALSE" in text, "Release certificate lacks Code Signing constraints")
    matching(ca_key, ca_cert)
    matching(key, cert)


def main() -> None:
    """Validate or prepare keys independently of build and packing stages."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stamp", type=Path)
    args = parser.parse_args()
    prepare()
    stamp(args.stamp)


if __name__ == "__main__":
    main()
