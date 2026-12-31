"""Build GX Glass icon and version resources with the Python standard library."""

import argparse
import math
from pathlib import Path
from struct import pack


def align(data):
    """Pad a Windows resource record to a DWORD boundary."""
    return data + b"\0" * (-len(data) % 4)


def resource(kind, index, data, flags=0x1030):
    header = pack(
        "<IIHHHHIHHII", len(data), 32, 0xFFFF, kind, 0xFFFF, index, 0, flags, 0, 0, 0
    )
    return header + align(data)


def icon_color(u, v):
    """Draw three overlapping pink diamonds on a rounded tile."""
    distance = math.hypot(max(abs(u) - 17, 0), max(abs(v) - 17, 0))
    if distance >= 13:
        return None
    color = (75, 54, 76) if distance > 11.8 else (19, 17, 28)
    for offset, rgb in (
        (10, (143, 34, 81)),
        (0, (211, 36, 90)),
        (-10, (255, 45, 95)),
    ):
        d = abs(u) + 2 * abs(v - offset)
        if d < 21:
            color = (255, 118, 153) if v < offset and d > 18 else rgb
    return color


def icon_bitmap(size):
    """Create a bottom-up BGRA bitmap using 4x4 samples per pixel."""
    rows = bytearray()
    for y in range(size - 1, -1, -1):
        for x in range(size):
            channels = [0, 0, 0]
            coverage = 0
            for a in range(4):
                for b in range(4):
                    u = (x + (a + 0.5) * 0.25) * 64 / size - 32
                    v = (y + (b + 0.5) * 0.25) * 64 / size - 32
                    rgb = icon_color(u, v)
                    if rgb is not None:
                        for k in range(3):
                            channels[k] += rgb[2 - k]
                        coverage += 1
            rows.extend(round(c / max(1, coverage)) for c in channels)
            rows.append(round(coverage * 255 / 16))

    # The bitmap header counts the color image and its one-bit AND mask.
    header = pack("<IIIHHIIIIII", 40, size, 2 * size, 1, 32, 0, len(rows), 0, 0, 0, 0)
    mask = bytes(((size + 31) // 32) * 4 * size)
    return header + rows + mask


def wide(text):
    return (text + "\0").encode("utf-16le")


def version_block(name, data=b"", children=(), text=False):
    length = len(data) // (2 if text else 1)
    body = align(pack("<HHH", 0, length, int(text)) + wide(name)) + data
    for child in children:
        body = align(body) + child
    return pack("<H", len(body)) + body[2:]


def version_info():
    strings = {
        "FileDescription": "GX Glass — прозрачный режим для Opera GX",
        "FileVersion": "1.1.0.0",
        "InternalName": "GXGlass",
        "OriginalFilename": "GX Glass.exe",
        "ProductName": "GX Glass",
        "ProductVersion": "1.1",
    }
    entries = [version_block(k, wide(v), text=True) for k, v in strings.items()]
    table = version_block("041904B0", children=entries, text=True)
    info = version_block("StringFileInfo", children=[table], text=True)
    translation = version_block("Translation", pack("<HH", 1049, 1200))
    var = version_block("VarFileInfo", children=[translation], text=True)
    fixed = pack("<13I", 0xFEEF04BD, 65536, 65537, 0, 65537, 0, 63, 0, 0x40004, 1, 0, 0, 0)
    return version_block("VS_VERSION_INFO", fixed, [info, var])


def build_resources():
    sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128]
    output = resource(0, 0, b"", 0)
    group = pack("<HHH", 0, 1, len(sizes))
    for index, size in enumerate(sizes, 1):
        image = icon_bitmap(size)
        output += resource(3, index, image)  # RT_ICON
        group += pack("<BBBBHHIH", size, size, 0, 0, 1, 32, len(image), index)
    output += resource(14, 1, group)  # RT_GROUP_ICON
    output += resource(16, 1, version_info())  # RT_VERSION
    return output


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    default = Path(__file__).resolve().parent / "build" / "GX.res"
    parser.add_argument("output", nargs="?", type=Path, default=default)
    target = parser.parse_args().output
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(build_resources())
