"""Pack the mole icon and an original background loop into assets.bin."""
import math
import struct
from pathlib import Path

root = Path(__file__).resolve().parent
RATE = 16000


def read_pbm(path):
    data = Path(path).read_bytes()
    if not data.startswith(b"P4"):
        raise ValueError("icon.pbm must be a binary P4 image")
    index = 2
    tokens = []
    while len(tokens) < 2:
        while index < len(data) and data[index] in b" \t\r\n":
            index += 1
        if index < len(data) and data[index] == ord("#"):
            while index < len(data) and data[index] != ord("\n"):
                index += 1
            continue
        start = index
        while index < len(data) and data[index] not in b" \t\r\n":
            index += 1
        if start == index:
            raise ValueError("incomplete PBM header")
        tokens.append(data[start:index])
    width, height = int(tokens[0]), int(tokens[1])
    if index >= len(data) or data[index] not in b" \t\r\n":
        raise ValueError("PBM raster is not separated from the header")
    index += 1
    stride = (width + 7) // 8
    raster = data[index:index + stride * height]
    if len(raster) != stride * height:
        raise ValueError("PBM raster length does not match 128-style dimensions")
    return width, height, stride, raster


def mole_image():
    width, height, stride, raster = read_pbm(root / "icon.pbm")
    # PBM uses 1 for black. A2I1 uses 1 for white, MSB on the left.
    bitmap = bytes(byte ^ 0xFF for byte in raster)
    header = b"A2I1" + struct.pack("<HHHH", width, height, stride, 0)
    header += bytes((255, 0, 0, 0, 255, 255, 255, 255))
    return header + bitmap


def note(frequency, seconds):
    count = int(RATE * seconds)
    attack = int(RATE * 0.02)
    release = int(RATE * 0.05)
    samples = []
    for index in range(count):
        envelope = 1.0
        if index < attack:
            envelope = index / attack
        elif index > count - release:
            envelope = max(0.0, (count - index) / release)
        value = 8192 * envelope * math.sin(2 * math.pi * frequency * index / RATE)
        samples.append(int(value))
    return samples


def silence(seconds):
    return [0] * int(RATE * seconds)


def music_wav():
    # Original phrase for this game. Not transcribed from an existing tune.
    pitches = (330, 330, 392, 330, 440, 392, 330, 294, 262, 294, 330, 392)
    samples = []
    for _ in range(2):
        for pitch in pitches:
            samples.extend(note(pitch, 0.28))
            samples.extend(silence(0.04))
        samples.extend(silence(0.36))
    samples.extend(note(262, 0.6))
    samples.extend(silence(0.4))
    pcm = b"".join(struct.pack("<h", max(-32767, min(32767, sample))) for sample in samples)
    header = bytearray(44)
    header[0:4] = b"RIFF"
    header[8:12] = b"WAVE"
    header[12:16] = b"fmt "
    struct.pack_into("<IHHIIHH", header, 16, 16, 1, 1, RATE, RATE * 2, 2, 16)
    header[36:40] = b"data"
    struct.pack_into("<I", header, 4, len(pcm) + 36)
    struct.pack_into("<I", header, 40, len(pcm))
    data = bytes(header) + pcm
    if data[0:4] != b"RIFF" or data[8:12] != b"WAVE" or data[20:22] != b"\x01\x00":
        raise ValueError("WAV header is not the host 16 kHz mono PCM layout")
    if int.from_bytes(data[24:28], "little") != RATE or int.from_bytes(data[34:36], "little") != 16:
        raise ValueError("WAV sample layout is not 16 kHz 16-bit")
    return data


image = mole_image()
music = music_wav()
(root / "assets.bin").write_bytes(image + music)
(root / "mole_assets.h").write_text(
    "#pragma once\n#include <stdint.h>\n\n"
    "// 构建生成：老鼠图标 A2I1，随后是循环背景音乐 WAV。\n"
    "static const uint32_t mole_image_offset = 0;\n"
    "static const uint32_t mole_image_length = %uu;\n"
    "static const uint32_t music_offset = %uu;\n"
    "static const uint32_t music_length = %uu;\n"
    "#define MOLE_ASSETS_SIZE %uu\n" % (len(image), len(image), len(music), len(image) + len(music)),
    encoding="utf-8",
)
