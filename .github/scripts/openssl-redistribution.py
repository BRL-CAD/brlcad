#!/usr/bin/env python3
#
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions
# are met:
#
# 1. Redistributions of source code must retain the above copyright
# notice, this list of conditions and the following disclaimer.
#
# 2. Redistributions in binary form must reproduce the above copyright
# notice, this list of conditions and the following disclaimer in the
# documentation and/or other materials provided with the distribution.
#
# 3. The name of the author may not be used to endorse or promote
# products derived from this software without specific prior written
# permission.
#
# THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
# OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
# WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
# DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
# DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
# GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
# INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
# WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
# NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
# SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
#

"""Write the redistribution manifest for a Windows runner's OpenSSL.

The prefix must hold only OpenSSL, because its top-level license.txt is
recorded as the notice for the DLLs.  See
misc/CMake/windows-runtime-redistribution.md for the manifest format.
"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

MANIFEST_SCHEMA = 1
RUNTIME_PATTERNS = ("libcrypto-*.dll", "libssl-*.dll")
VERSION_PATTERN = re.compile(
    r'^#\s*define\s+OPENSSL_FULL_VERSION_STR\s+"([^"]+)"', re.MULTILINE
)


def describe(path):
    """Return the manifest fields that identify a file."""
    return {
        "file": path.as_posix(),
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
    }


def build_manifest(prefix):
    """Pair each OpenSSL runtime DLL with the license installed beside it."""
    header = prefix / "include" / "openssl" / "opensslv.h"
    version = VERSION_PATTERN.search(header.read_text(encoding="utf-8"))
    if not version:
        raise ValueError(f"no OpenSSL version in {header}")

    notices = [describe(prefix / "license.txt")]
    runtimes = []
    for pattern in RUNTIME_PATTERNS:
        libraries = sorted((prefix / "bin").glob(pattern))
        if not libraries:
            raise ValueError(f"no {pattern} in {prefix / 'bin'}")
        for library in libraries:
            runtimes.append(
                {
                    **describe(library),
                    "package": f"openssl-{version.group(1)}",
                    "notices": notices,
                }
            )
    return {"schema": MANIFEST_SCHEMA, "runtimes": runtimes}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path, help="OpenSSL installation")
    parser.add_argument("output", type=Path, help="manifest to write")
    args = parser.parse_args()

    try:
        manifest = build_manifest(args.prefix.resolve())
    except (OSError, ValueError) as error:
        print(f"Cannot describe OpenSSL: {error}", file=sys.stderr)
        return 1
    text = json.dumps(manifest, indent=2)
    args.output.write_text(text + "\n", encoding="utf-8")
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
