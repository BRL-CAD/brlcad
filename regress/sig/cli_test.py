import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def pack(fmt, samples):
    return struct.pack(f"={len(samples)}{fmt}", *samples)


def unpack(fmt, data):
    return tuple(value for (value,) in struct.iter_unpack("=" + fmt, data))


def expect_samples(output, expected):
    values = unpack("d", output.stdout)
    assert len(values) == len(expected), (len(values), len(expected))
    for index, (value, reference) in enumerate(zip(values, expected)):
        assert math.isclose(value, reference, rel_tol=1e-12, abs_tol=1e-12), (
            index, value, reference
        )


def main():
    tools = {Path(exe).stem: exe for exe in sys.argv[1:]}

    def run(tool, samples, *args, success=True):
        result = subprocess.run(
            [tools[tool], *args], input=samples, capture_output=True, timeout=10
        )
        assert (result.returncode == 0) == success, (tool, args, result.stderr)
        return result

    raw = bytes.fromhex("0d0a1a000000f03f")
    assert run("dmod", raw).stdout == raw
    assert run("dsel", pack("d", [1]) + raw + pack("d", [2]), "1", "1").stdout == raw
    expect_samples(run("dmod", pack("d", [-3.0, 1.0]), "-a", "1", "-A", "-m", "3"), [6, 6])
    expect_samples(run("dmod", pack("d", [-3.0, 1.0]), "-AAAAAm3"), [9, 3])
    shorts = pack("h", [-32768, -2, 32767])
    for tool, expected in (("imod", [-32768, -4, 32767]), ("smod", [-32768, -3, 32767])):
        result = run(tool, shorts, "-m", "2")
        assert result.stdout == pack("h", expected), tool
        assert b"clipped 1 high, 1 low" in result.stderr, tool
    result = run("umod", pack("H", [0, 13, 65535]), "-m", "2", "-s", "1")
    assert result.stdout == pack("H", [0, 25, 65535])
    assert b"clipped 1 high, 1 low" in result.stderr

    result = run("dstats", pack("d", [-4.0, -2.0])).stdout.decode().splitlines()
    assert result[2].split() == ["Max", "-2"], result
    assert result[-1].split() == ["Var", "1"], result
    for tool, fmt, values in (("istats", "h", [-1, 1]), ("ustats", "H", [0, 2])):
        result = run(tool, pack(fmt, values)).stdout.decode().splitlines()
        assert result[-1].split() == ["SStdev:", "1.41421"], result
    histogram = run("ihist", shorts, "-v").stdout.decode().splitlines()
    assert histogram[2] == "Min = -32768", histogram
    assert histogram[-3:] == ["-32768 1", "-2 1", "32767 1"], histogram
    run("ihist", b"", success=False)

    expect_samples(run("dauto", pack("d", [1, 2, 3]), "4"), [3.5, 8.0 / 3, 1.5, 0])
    expect_samples(run("dauto2", pack("d", [2, -2, 2, -2]), "4"), [4, -3, 2, -1])
    expect_samples(run("damdf", pack("d", [1, 2, 3]), "4"), [1024, 1019, 1020, 1023])
    expect_samples(run("dpeak", pack("d", [0, 4, 0, 0, 0, 2, 1]), "8"), [5])
    run("dpeak", b"", "-1", success=False)

    samples = pack("d", [1, 2, 3, 4, 5])
    expect_samples(run("dwin", samples, "4", ".5"), [1, 2, 3, 4, 3, 4, 5, 0])
    expect_samples(run("dwin", samples, "-m", "4"), [0, 0, 1, 2, 3, 4, 5, 0])
    expect_samples(run("dwin", samples, "2", "4"), [1, 2, 5, 0])
    expect_samples(run("dwin", samples, "-w", "4"), [0, 1, 1.5, 0, 0, 0, 0, 0])
    assert run("dwin", b"", "4").stdout == b""
    for alignment in ("-e", "-m"):
        expect_samples(run("dwin", b"", alignment, "4"), [0] * 4)

    fft_width = 1024
    result = run("dfft", pack("d", [0, 1]), "-p", "256")
    expect_samples(result, [-2.0 * index / fft_width for index in range(fft_width // 2)])
    assert b"adding 1022 zeros" in result.stderr
    silence = run("dfft", pack("d", [0]), "-A", "-L", "-N").stdout.splitlines()
    assert len(silence) == fft_width // 2 and all(float(line.split()[1]) == 0 for line in silence)
    impulse = pack("d", [1])
    log_bins = run("dfft", impulse, "-A", "-c", "-l").stdout.splitlines()
    assert len(log_bins) == fft_width // 2 and all(len(line.split()) == 2 for line in log_bins)
    expected_db = 10 * math.log10(1 / fft_width**2)
    expect_samples(run("dfft", impulse, "-l"), [expected_db] * (fft_width // 2))

    with tempfile.TemporaryDirectory() as directory:
        kernel = Path(directory) / "filter.doubles"
        kernel.write_bytes(pack("d", [1, 2, 3]))
        expect_samples(run("dconv", pack("d", [1, 2, 3, 4, 5, 6, 7]), str(kernel)),
                       [1, 4, 10, 16, 22, 28, 34, 32, 21, 0])
        kernel.write_bytes(pack("d", [1, 2]))
        run("dconv", samples, str(kernel), success=False)

    expect_samples(run("bw-d", bytes([10, 26, 255]), "-n"), [10 / 255, 26 / 255, 1])
    expect_samples(run("i-d", shorts, ".5"), [-16384, -1, 16383.5])
    expect_samples(run("u-d", pack("H", [13, 32768, 65535]), "-n"), [13 / 65536, .5, 65535 / 65536])


if __name__ == "__main__":
    main()
