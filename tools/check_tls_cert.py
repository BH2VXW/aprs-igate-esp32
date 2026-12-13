#!/usr/bin/env python3
"""
Check the embedded certificate the way mbedTLS does.

Why this exists
---------------
The ESP32 framework ships mbedTLS 2.16.9, and its
mbedtls_x509_crt_parse() decides between PEM and DER with this test:

    if( buflen != 0 && buf[buflen - 1] == '\\0' &&
        strstr( (const char *) buf, "-----BEGIN CERTIFICATE-----" ) != NULL )
    {
        buf_format = MBEDTLS_X509_FORMAT_PEM;
    }

The terminating NUL therefore has to be *inside* the length that is handed
to the library.  Passing strlen() instead of strlen() + 1 makes mbedTLS
treat the PEM text as DER, and the handshake fails with
MBEDTLS_ERR_PEM_NO_HEADER_FOOTER_PRESENT (-0x2180) - which looks like a
broken certificate but is not one at all.

This script applies the same rules to the PEM that is compiled into
src/tls_cert.cpp, so a mistake like that is caught here instead of on the
device.

Usage:
    python tools/check_tls_cert.py
"""

import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, ".."))
SOURCE = os.path.join(ROOT, "src", "tls_cert.cpp")

# The rules of mbedtls_pem_read_buffer() in mbedTLS 2.16.9.
HEADER = "-----BEGIN CERTIFICATE-----"
FOOTER = "-----END CERTIFICATE-----"
KEY_HEADERS = ("-----BEGIN RSA PRIVATE KEY-----",
               "-----BEGIN PRIVATE KEY-----",
               "-----BEGIN EC PRIVATE KEY-----")

failures = []


def check(name, ok, detail=""):
    print("  %s  %s%s" % ("PASS" if ok else "FAIL", name,
                           ("  " + detail) if detail else ""))
    if not ok:
        failures.append(name)


def read_embedded(name):
    """Read the string literal that holds the given array."""
    with open(SOURCE, encoding="utf-8") as f:
        source = f.read()
    match = re.search(r"const char %s\[\] =\s*(.*?);" % name, source, re.S)
    if not match:
        return None
    body = match.group(1)
    # The file holds one quoted line per source line, each ending in \n.
    pieces = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
    if not pieces:
        return None
    text = "".join(piece.encode().decode("unicode_escape") for piece in pieces)
    return text


def mbedtls_accepts(text, length, header, footer):
    """Apply the checks of mbedtls_x509_crt_parse() and
    mbedtls_pem_read_buffer() to a PEM text.

    "text" is the NUL terminated string as it sits in memory, "length" is
    the number of bytes the firmware declares to the library.
    """
    # This is the gate of mbedtls_x509_crt_parse(): the terminating NUL
    # has to be inside the declared length, otherwise the text is taken
    # for DER and the parse fails.
    buf = text[:length]
    if not buf or buf[-1] != "\0":
        return False, "the NUL is not inside the declared length -> treated as DER"

    start = buf.find(header)
    if start < 0:
        return False, "header not found"
    end = buf.find(footer)
    if end < 0 or end <= start:
        return False, "footer not found"
    # After the header there has to be a newline.
    after = buf[start + len(header)]
    if after == " ":
        after = buf[start + len(header) + 1]
    if after == "\r":
        after = buf[start + len(header) + 2]
    if after != "\n":
        return False, "no newline behind the header"
    return True, "ok"


def main():
    cert = read_embedded("kTlsCertificate")
    key = read_embedded("kTlsPrivateKey")
    if cert is None or key is None:
        print("cannot find the certificate in %s" % SOURCE)
        return 1

    print("certificate (%d bytes)" % len(cert))
    check("the text starts with the header", cert.startswith(HEADER),
          repr(cert[:30]))
    check("the text ends with the footer and a newline",
          cert.rstrip("\n").endswith(FOOTER))

    # The length that the firmware hands to mbedTLS.
    cert_text = cert + "\0"
    ok, why = mbedtls_accepts(cert_text, len(cert), HEADER, FOOTER)
    check("mbedTLS rejects the certificate with strlen (the bug we hit)",
          not ok, why)
    ok, why = mbedtls_accepts(cert_text, len(cert) + 1, HEADER, FOOTER)
    check("mbedTLS accepts the certificate with strlen + 1", ok, why)

    print("private key (%d bytes)" % len(key))
    check("the key has a header mbedTLS knows",
          any(key.startswith(h) for h in KEY_HEADERS), repr(key[:32]))
    key_text = key + "\0"
    key_header = next(h for h in KEY_HEADERS if key.startswith(h))
    key_footer = key_header.replace("BEGIN", "END")
    ok, why = mbedtls_accepts(key_text, len(key), key_header, key_footer)
    check("mbedTLS rejects the private key with strlen (the bug we hit)",
          not ok, why)
    ok, why = mbedtls_accepts(key_text, len(key) + 1, key_header, key_footer)
    check("mbedTLS accepts the private key with strlen + 1", ok, why)

    # Let openssl have the last word on the cryptography.
    with tempfile.TemporaryDirectory() as tmp:
        cert_path = os.path.join(tmp, "cert.pem")
        key_path = os.path.join(tmp, "key.pem")
        with open(cert_path, "w", newline="") as f:
            f.write(cert)
        with open(key_path, "w", newline="") as f:
            f.write(key)

        def run(*args):
            return subprocess.run(args, capture_output=True, text=True)

        result = run("openssl", "x509", "-in", cert_path, "-noout")
        check("openssl reads the certificate", result.returncode == 0,
              result.stderr.strip())

        result = run("openssl", "rsa", "-in", key_path, "-noout", "-check")
        check("openssl reads the private key", result.returncode == 0,
              result.stderr.strip())

        def modulus(path, *args):
            out = run(*(args + (path, "-noout", "-modulus"))).stdout
            return out.strip()

        cert_mod = modulus(cert_path, "openssl", "x509")
        key_mod = modulus(key_path, "openssl", "rsa")
        check("the key belongs to the certificate", cert_mod == key_mod)

        result = run("openssl", "x509", "-in", cert_path, "-noout",
                     "-ext", "subjectAltName")
        check("the certificate names aprs-gw.local",
              "DNS:aprs-gw.local" in result.stdout)

    print("")
    if failures:
        print("%d check(s) failed" % len(failures))
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
