#!/usr/bin/env python3
"""Prepare the pinned source releases used by the in-host online services."""

import argparse
import hashlib
from pathlib import Path
import shutil
import sys
import tarfile
import tempfile
import urllib.request


ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / ".online-deps"
RELEASES = (
    (
        "mbedtls", "mbedtls-4.3.0", "mbedtls-4.3.0.tar.bz2",
        "https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.3.0/",
        "1c87cba094cb40f097ebe0eba440a74939b71dab4e1d0d566bc90749ff381d18",
    ),
    (
        "nghttp2", "nghttp2-1.71.0", "nghttp2-1.71.0.tar.gz",
        "https://github.com/nghttp2/nghttp2/releases/download/v1.71.0/",
        "0cdd35ecec77919b4b7b245f87fe8d2216e3d62da854eb0838c594ff058042fc",
    ),
)
KEY = hashlib.sha256("".join(release[-1] for release in RELEASES).encode()).hexdigest()[:16]
REQUIRED = (
    "mbedtls/LICENSE",
    "mbedtls/library/ssl_tls.c",
    "mbedtls/library/ssl_debug_helpers_generated.c",
    "mbedtls/tf-psa-crypto/LICENSE",
    "mbedtls/tf-psa-crypto/include/psa/crypto.h",
    "nghttp2/COPYING",
    "nghttp2/lib/includes/nghttp2/nghttp2ver.h",
    "nghttp2/lib/nghttp2_session.c",
)


def ready(directory: Path) -> bool:
    return all((directory / relative).is_file() for relative in REQUIRED)


def prepare(directory: Path, archives: Path | None) -> None:
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as temporary:
        scratch = Path(temporary)
        sources = scratch / "sources"
        sources.mkdir()
        for name, prefix, filename, base_url, digest in RELEASES:
            archive = archives / filename if archives else scratch / filename
            if not archives:
                print(f"Downloading {filename}", file=sys.stderr)
                with urllib.request.urlopen(base_url + filename, timeout=60) as response, archive.open("wb") as target:
                    shutil.copyfileobj(response, target)
            with archive.open("rb") as stream:
                if hashlib.file_digest(stream, "sha256").hexdigest() != digest:
                    raise ValueError(f"{archive.name}: SHA-256 verification failed")
                stream.seek(0)
                with tarfile.open(fileobj=stream, mode="r:*") as source:
                    source.extractall(scratch, filter="data")
            (scratch / prefix).rename(sources / name)
        if not ready(sources):
            raise ValueError("the verified releases are missing required source files")
        try:
            sources.rename(directory)
        except OSError:
            # Another build may have published the same verified inputs.
            if not ready(directory):
                raise


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--path", action="store_true", help="print the prepared path without downloading")
    mode.add_argument("--archives", type=Path, help="verify and unpack release files from this local directory")
    args = parser.parse_args()
    directory = CACHE / KEY
    try:
        if not ready(directory):
            if args.path:
                raise ValueError("run python3 scripts/fetch_online_deps.py from the repository root")
            if directory.exists():
                raise ValueError(f"incomplete cache at {directory}; move it aside and run this command again")
            prepare(directory, args.archives)
    except (OSError, ValueError, tarfile.TarError) as error:
        print(f"Online dependencies: {error}", file=sys.stderr)
        return 1
    print(directory.as_posix())
    return 0


if __name__ == "__main__":
    sys.exit(main())
