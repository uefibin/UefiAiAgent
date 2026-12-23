#!/usr/bin/env python3
"""
Generate a UEFI EFI_SIGNATURE_LIST (cacerts.esl) Root CA bundle for TlsCaCertificate.
Uses Windows ROOT certificate store via Python's built-in ssl.enum_certificates()
or an optional PEM bundle (--pem).
"""

import argparse
import base64
import os
import re
import ssl
import struct
import sys
import uuid

# gEfiCertX509Guid = { 0xa5c059a1, 0x94e4, 0x4aa7, { 0x87, 0xb5, 0xab, 0x15, 0x5c, 0x2b, 0xf0, 0x72 } }
EFI_CERT_X509_GUID = uuid.UUID("a5c059a1-94e4-4aa7-87b5-ab155c2bf072").bytes_le
OWNER_GUID = uuid.UUID("4b7e91c2-3a8f-4d1e-892c-1a6f7b8c9d0e").bytes_le

MAJOR_CA_KEYWORDS = (
    b"DigiCert",
    b"ISRG Root",
    b"Let's Encrypt",
    b"Google Trust Services",
    b"GTS Root",
    b"GlobalSign",
    b"Sectigo",
    b"USERTrust",
    b"AAA Certificate Services",
    b"Baltimore",
    b"Amazon Root",
    b"Starfield",
    b"Entrust",
    b"Cloudflare",
    b"COMODO",
    b"Microsoft",
    b"Go Daddy",
    b"Buypass",
    b"SSL.com",
    b"GeoTrust",
    b"VeriSign",
    b"IdenTrust",
    b"HARICA",
    b"Certainly",
)

MAX_ESL_BYTES = 240 * 1024  # Safe margin below OVMF PcdMaxVolatileVariableSize (256KB)


def wrap_der_as_esl(der_bytes: bytes) -> bytes:
    sig_size = 16 + len(der_bytes)
    list_size = 28 + sig_size
    header = struct.pack("<16sIII", EFI_CERT_X509_GUID, list_size, 0, sig_size)
    return header + OWNER_GUID + der_bytes


def load_pem_certs(pem_path: str) -> list[bytes]:
    with open(pem_path, "r", encoding="utf-8", errors="ignore") as f:
        text = f.read()
    blocks = re.findall(
        r"-----BEGIN CERTIFICATE-----\s*(.*?)\s*-----END CERTIFICATE-----",
        text,
        flags=re.DOTALL,
    )
    return [base64.b64decode(b) for b in blocks if b.strip()]


def load_windows_root_certs(major_only: bool) -> list[bytes]:
    certs = []
    seen = set()
    for store in ("ROOT", "CA"):
        for der, encoding, trust in ssl.enum_certificates(store):
            if encoding != "x509_asn":
                continue
            if der in seen:
                continue
            if major_only:
                if not any(kw.lower() in der.lower() for kw in MAJOR_CA_KEYWORDS):
                    continue
            seen.add(der)
            certs.append(der)
    return certs


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate UEFI cacerts.esl Root CA bundle")
    parser.add_argument("-o", "--output", required=True, help="Output .esl file path")
    parser.add_argument("--pem", help="Optional input PEM bundle instead of Windows ROOT/CA store")
    parser.add_argument("--major-only", action="store_true", help="Filter to MAJOR_CA_KEYWORDS subset")
    args = parser.parse_args()

    if args.pem:
        certs = load_pem_certs(args.pem)
    else:
        if not hasattr(ssl, "enum_certificates"):
            print("ERROR: ssl.enum_certificates() unavailable; supply --pem <bundle.pem>", file=sys.stderr)
            return 2
        certs = load_windows_root_certs(args.major_only)

    if not certs:
        print("ERROR: No X.509 certificates collected.", file=sys.stderr)
        return 1

    out_chunks = []
    total_size = 0
    included = 0
    for der in certs:
        entry = wrap_der_as_esl(der)
        if total_size + len(entry) > MAX_ESL_BYTES:
            break
        out_chunks.append(entry)
        total_size += len(entry)
        included += 1

    os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(b"".join(out_chunks))

    print(f"Wrote {included} X.509 Root CAs ({total_size} bytes) to {args.output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
