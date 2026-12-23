import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def pack(kind, values):
    return struct.pack(f"={len(values)}{kind}", *values)


def run(data, *args, error=None):
    result = subprocess.run([sys.argv[1], *args], input=data, capture_output=True, timeout=10)
    if error is None:
        assert not result.returncode, (args, result.stderr)
    else:
        assert result.returncode and error in result.stderr, (args, result.returncode, result.stderr)
    return result


def convert(data, source, destination, *flags):
    return run(data, "convert", *flags, source, destination)


def scalar_tests():
    samples = [-1.25, 2, 350]
    doubles = pack("d", samples)
    assert convert(b"# comment\r\n # another\n-1.25 2\n3.5e2", "ascii", "hd").stdout == doubles
    assert run(b"", "convert", "ascii", "hd", "-1.25", "2", "350").stdout == doubles
    assert convert(doubles, "hd", "ascii").stdout.splitlines() == [b"    -1.25", b"        2", b"      350"]
    assert convert(doubles, "hd", "ascii", "-i").stdout.splitlines() == [
        b"0     -1.25", b"1         2", b"2       350"
    ]
    signed = [-32768, -2, 32767]
    unsigned = [13, 32768, 65535]
    bytes_ = [10, 26, 255]
    for source, kind, values, divisor in (
        ("huc", "B", bytes_, 255), ("hss", "h", signed, 32768), ("hus", "H", unsigned, 65536)
    ):
        raw = pack(kind, values)
        assert convert(raw, source, "hd").stdout == pack("d", values)
        assert convert(raw, source, "hd", "-n").stdout == pack("d", [value * (1 / divisor) for value in values])
        assert convert(raw, source, "hd", "-s", "-.5").stdout == pack("d", [-value / 2 for value in values])
        if source != "huc":
            assert convert(raw, source, "hf").stdout == pack("f", values)
            assert convert(raw, source, "hf", "-n").stdout == pack("f", [value / divisor for value in values])
            assert convert(raw, source, "hf", "-s", "1.5").stdout == pack("f", [value * 1.5 for value in values])
    assert convert(pack("h", signed), "hss", "ascii").stdout.splitlines() == [b"-32768", b"-2", b"32767"]
    assert convert(pack("H", unsigned), "hss", "ascii").stdout.splitlines() == [b"13", b"-32768", b"-1"]
    assert convert(pack("H", unsigned), "hus", "ascii").stdout.splitlines() == [b"13", b"32768", b"65535"]

    for source, destination, input_kind, output_kind in (("hd", "hf", "d", "f"), ("hf", "hd", "f", "d")):
        raw = pack(input_kind, samples)
        for flags in ((), ("-n",)):
            assert convert(raw, source, destination, *flags).stdout == pack(output_kind, samples)
        assert convert(raw, source, destination, "-s", "2").stdout == pack(output_kind, [value * 2 for value in samples])

    for source, input_kind, destination, output_kind, factor, minimum, maximum in (
        ("hd", "d", "huc", "B", 255, 0, 255),
        ("hd", "d", "hss", "h", 32767, -32768, 32767),
        ("hd", "d", "hus", "H", 65536, 0, 65535),
        ("hf", "f", "hss", "h", 32767, -32768, 32767),
    ):
        samples = [minimum - 1, maximum + 1, minimum, maximum, 2.75, -2.75]
        raw = pack(input_kind, samples)
        default = convert(raw, source, destination)
        assert default.stdout == pack(output_kind, [minimum, maximum, minimum, maximum, 2, max(-2, minimum)])
        assert f"clipped 1 high, {1 if minimum else 2} low".encode() in default.stderr
        assert convert(raw, source, destination, "-s", ".5").stdout == pack(
            output_kind, [int(min(max(value * .5, minimum), maximum)) for value in samples]
        )
        normalized = convert(pack(input_kind, [-2, -.5, .5, 2]), source, destination, "-n")
        assert normalized.stdout == pack(output_kind, [minimum, max(minimum, int(-.5 * factor)), int(.5 * factor), maximum])
        assert b"clipped 1 high" in normalized.stderr

    word_stream = pack("H", [0x0D0A, 0xFF1A, 0x01FF] * 200)
    assert run(word_stream, "bytes", "high").stdout == bytes([0x0D, 0xFF, 0x01]) * 200
    assert run(word_stream, "bytes", "low").stdout == bytes([0x0A, 0x1A, 0xFF]) * 200
    assert run(pack("h", signed), "hss", "hd").stdout == pack("d", signed)
    network_values = [-3.5, 1.25]
    assert run(pack("d", network_values), "hd", "nd").stdout == struct.pack(">2d", *network_values)
    assert convert(b"", "hd", "hf").stdout == b""
    run(b"# comment\nnot a number", "convert", "ascii", "hd", error=b"invalid ASCII sample")
    run(b"", "convert", "-s", "0", "hd", "hf", error=b"nonzero")
    run(pack("d", [float("nan")]), "convert", "hd", "hss", error=b"NaN")
    run(b"\x01", "convert", "hd", "hf", error=b"incomplete binary")


def complex_tests(directory):
    data = pack("d", [3, 4, 0, 0, -1, 0] * 200)
    for field, expected in (
        ("-r", [3, 0, -1]), ("-i", [4, 0, 0]), ("-m", [5, 0, 1]), ("-z", [0, 0, 0])
    ):
        assert run(data, "extract", field).stdout == pack("d", expected * 200)
    phase = run(data, "extract", "-p").stdout
    expected = [math.atan2(3, 4), 0, -math.pi / 2] * 200
    assert len(phase) == len(pack("d", expected))
    assert all(math.isclose(actual, wanted, abs_tol=1e-15) for (actual,), wanted in zip(struct.iter_unpack("=d", phase), expected))
    assert run(data, "extract", "-z", "-i", "-r", "-m").stdout == pack(
        "d", [3, 4, 5, 0, 0, 0, 0, 0, -1, 0, 1, 0] * 200
    )
    real_file, imag_file = directory / "real.bin", directory / "imag.bin"
    real_file.write_bytes(pack("d", [1, 2, 3]))
    imag_file.write_bytes(pack("d", [4, 5]))
    assert run(b"", "interleave", str(real_file), str(imag_file)).stdout == pack("d", [1, 4, 2, 5, 3, 0])
    assert run(pack("d", [4, 5]), "interleave", str(real_file), "-").stdout == pack("d", [1, 4, 2, 5, 3, 0])
    assert run(pack("d", [4, 5]), "interleave", "-", ".").stdout == pack("d", [4, 0, 5, 0])
    assert run(b"", "interleave", ".", str(imag_file)).stdout == pack("d", [0, 4, 0, 5])
    assert run(pack("d", [1] * 1024 + [2]), "interleave", "-", "-").stdout == pack("d", [1, 2] + [1, 0] * 1023)
    run(pack("d", [0]), "extract", "-r", error=b"incomplete binary")


def dump_tests(directory):
    raw = struct.pack(">6d", 1, 2, 3, 4, 5, 6)
    assert run(raw, "dump").stdout.splitlines() == [b" 1", b" 2", b" 3", b" 4", b" 5", b" 6"]
    sample = directory / "data-w2-n3.d"
    sample.write_bytes(raw)
    expected = [b"0 0 1.0% 2.0%", b"1 0 3.0% 4.0%", b"0 1 5.0% 6.0%"]
    for width in (("-a",), ("-s", "2"), ("-w", "2", "-n", "3")):
        actual = run(b"", "dump", *width, "-c", "-#", "2", "-f", " %.1f%%", str(sample)).stdout
        assert actual.splitlines() == expected
    run(raw, "dump", "-#", "4", error=b"incomplete binary")
    for invalid in ("%n", "%s", "%f%f", "%*f", "trailing %"):
        run(raw, "dump", "-f", invalid, error=b"floating-point conversion")

    pixels = bytes([10, 127, 126, 26, 255])
    bitmap = directory / "levels-w2-n3.bw"
    bitmap.write_bytes(pixels)
    for width in (("-a",), ("-s", "2"), ("-w", "2", "-n", "3")):
        assert run(b"", "bitmap", *width, str(bitmap)).stdout == b"#-\n##\n-"
    assert run(pixels, "bitmap", "-w", "2").stdout == b"#-\n##\n-"


def pattern_tests(directory):
    input_file = directory / "host.dat"
    output_file = directory / "network.dat"
    samples = [0, 1, -2, 32767]
    input_file.write_bytes(pack("h", samples))
    expected = struct.pack(">4i", *samples)
    assert run(b"", "hss", "n32", str(input_file)).stdout == expected
    assert run(b"", "hss", "n32", str(input_file), str(output_file)).stdout == b""
    assert output_file.read_bytes() == expected
    assert run(b"\x00\x1a\xff", "", "").stdout == b"\x00\x1a\xff"


if __name__ == "__main__":
    scalar_tests()
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        complex_tests(directory)
        dump_tests(directory)
        pattern_tests(directory)
