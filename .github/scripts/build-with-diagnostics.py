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

"""Run a CMake build and print CPack and MSBuild failure logs inline."""

import argparse
import os
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument(
        "build_args", nargs=argparse.REMAINDER, help="Arguments passed to cmake --build"
    )
    args = parser.parse_args()
    build_dir = args.build_dir.resolve()
    msbuild_dir = build_dir / "msbuild-diagnostics"
    environment = os.environ.copy()
    if sys.platform == "win32":
        msbuild_dir.mkdir(parents=True, exist_ok=True)
        # Serial retries must not report a previous command's node failures.
        for log in msbuild_dir.glob("MSBuild_*.failure.txt"):
            log.unlink()
        environment["MSBUILDDEBUGPATH"] = str(msbuild_dir)
    result = subprocess.run(
        ["cmake", "--build", str(build_dir), *args.build_args], env=environment
    )
    if result.returncode == 0:
        return result.returncode

    logs = sorted((build_dir / "_CPack_Packages").rglob("PreinstallOutput.log"))
    logs.extend(sorted(msbuild_dir.glob("MSBuild_*.failure.txt")))
    if not logs:
        print(f"No build failure logs found under {build_dir}", flush=True)
    for log in logs:
        print(f"Build diagnostic: {log.relative_to(build_dir)}", flush=True)
        try:
            print(log.read_text(encoding="utf-8", errors="replace"), flush=True)
        except OSError as error:
            print(f"Unable to read diagnostic: {error}", file=sys.stderr, flush=True)
    return result.returncode


if __name__ == "__main__":
    raise SystemExit(main())
