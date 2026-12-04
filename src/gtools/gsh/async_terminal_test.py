# BRL-CAD
#
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License
# version 2.1 as published by the Free Software Foundation.
#
# This library is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this file; see the file named COPYING for more
# information.

import os
import pty
import select
import subprocess
import sys
import time


def read_until(master, token):
    data = b""
    deadline = time.monotonic() + 5
    while token not in data and time.monotonic() < deadline:
        if select.select([master], [], [], 0.1)[0]:
            data += os.read(master, 65536)
    if token not in data:
        raise RuntimeError(f"Missing {token!r} in {data!r}")
    return data


def main():
    master, slave = pty.openpty()
    process = subprocess.Popen(
        [sys.argv[1], "async"], stdin=slave, stdout=slave, stderr=slave,
        env={**os.environ, "TERM": "xterm"})
    try:
        read_until(master, b"test> ")
        os.write(master, b"partial_")
        read_until(master, b"ASYNC:ready")
        os.write(master, b"command\r")
        read_until(master, b"RESULT:partial_command")
        if process.wait(timeout=5) != 0:
            raise RuntimeError("Line editor exited unsuccessfully")
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=5)
        os.close(master)
        os.close(slave)


if __name__ == "__main__":
    main()
