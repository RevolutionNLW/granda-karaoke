#!/usr/bin/env python3
"""Independent hashlib/hmac cross-checks for tst_songdelivery."""

import hashlib
import hmac

ACCESS = "AKIDEXAMPLE"
SECRET = "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY"
STAMP = "20150830T123600Z"


def h(key: bytes, value: str) -> bytes:
    return hmac.new(key, value.encode(), hashlib.sha256).digest()


def signature(method: str, path: str, host: str, payload: bytes, region: str,
              service: str, content_hash_header: bool) -> str:
    payload_hash = hashlib.sha256(payload).hexdigest()
    headers = {"host": host, "x-amz-date": STAMP}
    if content_hash_header:
        headers["x-amz-content-sha256"] = payload_hash
    names = ";".join(sorted(headers))
    canonical_headers = "".join(f"{name}:{headers[name]}\n" for name in sorted(headers))
    canonical = f"{method}\n{path}\n\n{canonical_headers}\n{names}\n{payload_hash}"
    short = STAMP[:8]
    scope = f"{short}/{region}/{service}/aws4_request"
    string_to_sign = f"AWS4-HMAC-SHA256\n{STAMP}\n{scope}\n{hashlib.sha256(canonical.encode()).hexdigest()}"
    key = h(("AWS4" + SECRET).encode(), short)
    key = h(key, region)
    key = h(key, service)
    key = h(key, "aws4_request")
    return hmac.new(key, string_to_sign.encode(), hashlib.sha256).hexdigest()


print(signature("GET", "/", "example.amazonaws.com", b"", "us-east-1", "service", False))
print(signature("PUT", "/test-bucket/fks-songs/test.bin", "example.r2.cloudflarestorage.com",
                b"hello from FKS\n", "auto", "s3", True))
