"""Generate two original MP3 test melodies; requires FFmpeg with libmp3lame."""
import argparse
from array import array
import math
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import wave


def write_melody(path, rate, channels, notes):
    frames = array('h')
    for index, note in enumerate(notes * 4):
        length = rate * (index + 1) * 9 // 20 - rate * index * 9 // 20
        frequency = 440 * 2 ** ((note - 69) / 12)
        for i in range(length):
            t = i / rate
            envelope = min(1, t / 0.02, (length - i) / (rate * 0.08))
            tone = math.sin(2 * math.pi * frequency * t)
            harmonic = 0.2 * math.sin(4 * math.pi * frequency * t)
            sample = int(7000 * envelope * (tone + harmonic))
            frames.append(sample)
            if channels == 2:
                frames.append(int(sample * 0.8))
    if sys.byteorder != 'little':
        frames.byteswap()
    with wave.open(str(path), 'wb') as output:
        output.setparams((channels, 2, rate, 0, 'NONE', 'not compressed'))
        output.writeframes(frames.tobytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ffmpeg', default='ffmpeg')
    args = parser.parse_args()
    encoder = shutil.which(args.ffmpeg)
    if not encoder:
        parser.error('FFmpeg executable not found; specify --ffmpeg')
    destination = Path(__file__).resolve().parent / 'build' / 'test-audio'
    destination.mkdir(parents=True, exist_ok=True)
    tracks = [
        ('test-01', 44100, 2, [60, 64, 67, 72, 67, 64, 62, 60], ['-b:a', '128k']),
        ('test-02', 22050, 1, [69, 67, 64, 62, 64, 67, 69, 72], ['-q:a', '3']),
    ]
    with tempfile.TemporaryDirectory() as temporary:
        for name, rate, channels, notes, options in tracks:
            source = Path(temporary) / (name + '.wav')
            write_melody(source, rate, channels, notes)
            target = destination / (name + '.mp3')
            subprocess.run([encoder, '-v', 'error', '-y', '-i', str(source),
                            '-c:a', 'libmp3lame', *options, '-metadata',
                            'title=' + name, str(target)], check=True)
            print(target)


if __name__ == '__main__':
    main()
