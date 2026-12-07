"""Package an existing 470 ELF and generated audio for copying to an SD card."""
import hashlib
import json
from pathlib import Path
import struct
import zipfile


def main():
    app = Path(__file__).resolve().parent
    elf = app / 'build/470/mp3_player.elf'
    content = elf.read_bytes()
    if content[:6] != b'\x7fELF\x01\x01' or struct.unpack_from('<H', content, 18)[0] != 243:
        raise ValueError('Expected a 32-bit little-endian RISC-V ELF for 470')
    audio = [app / 'build/test-audio' / f'test-{i:02}.mp3' for i in (1, 2)]
    for path in audio:
        if not path.is_file() or not path.stat().st_size:
            raise ValueError('Generate the two test audio files first')
    manifest = {
        'id': '6e7e08c33bf64e0aa131ff985207d6af', 'appId': 'mp3_player',
        'name': 'MP3 播放器', 'nameEn': 'MP3 Player',
        'description': 'MP3 播放、三种格式 URL 流式播放与文件管理',
        'descriptionEn': 'MP3 playback, URL streaming, downloads and file management',
        'installedName': 'mp3_player', 'version': '0.3.1',
        'target': 'esp32s31', 'abiVersion': 1,
        'size': len(content), 'sha256': hashlib.sha256(content).hexdigest(),
    }
    manifest_path = elf.with_name('manifest.json')
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    destination = app.parent / 'mp3_player_470_test.zip'
    with zipfile.ZipFile(destination, 'w', zipfile.ZIP_DEFLATED) as package:
        package.write(elf, 'metalio/e-ink/apps/mp3_player/mp3_player.elf')
        package.write(manifest_path, 'metalio/e-ink/apps/mp3_player/manifest.json')
        for path in audio:
            package.write(path, 'metalio/e-ink/apps/mp3_player/music/' + path.name)
    print(destination)


if __name__ == '__main__':
    main()
