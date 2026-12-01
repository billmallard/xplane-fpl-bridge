"""Fetch the X-Plane plugin SDK (XPSDK420) into the given directory.

The SDK is Laminar Research's, under its own BSD-style licence; it is fetched at
build time, not vendored into this repository. The download is checked against
a pinned SHA-256 so a changed file fails the build instead of shipping.

Usage: python tools/fetch_sdk.py [dest]   (default: sdk)
"""
import hashlib
import io
import sys
import urllib.request
import zipfile

URL = "https://developer.x-plane.com/wp-content/plugins/code-sample-generation/sdk_zip_files/XPSDK420.zip"
SHA256 = "42aeb0d525f2a7f8fd55541c071319f08967b6ec216edde197c75034ef6bcf5a"

dest = sys.argv[1] if len(sys.argv) > 1 else "sdk"
req = urllib.request.Request(URL, headers={"User-Agent": "xplane-fpl-bridge-build"})
with urllib.request.urlopen(req, timeout=120) as r:
    data = r.read()
digest = hashlib.sha256(data).hexdigest()
if digest != SHA256:
    sys.exit(f"XPSDK420.zip SHA-256 is {digest}, expected {SHA256}; refusing to build with it")
zipfile.ZipFile(io.BytesIO(data)).extractall(dest)
print(f"XPSDK420 -> {dest}")
