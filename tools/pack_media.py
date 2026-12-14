#!/usr/bin/env python3
"""
Construit le pack multimedia place sur le disque de demarrage au secteur
2048 : le module FFmpeg (media/ffmpeg.mod) puis les fichiers de media/files/.

    python3 tools/pack_media.py build/media.pak

Format (voir kernel/media/media.c) : 8 secteurs d'en-tete, puis les
donnees alignees sur 512 octets. Les noms (47 caracteres ASCII maximum,
sans espace) sont ceux tapes avec ffprobe / ffplay.
"""
import os, struct, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER_SECTORS = 8
MAX_ENTRIES = 72
NAME_LEN = 48
MAX_FILE = 0x02000000 - 512


def main(out):
    module_path = os.path.join(ROOT, "media/ffmpeg.mod")
    module = open(module_path, "rb").read() if os.path.exists(module_path) else b""
    if not module:
        print("AVERTISSEMENT : media/ffmpeg.mod absent (bash media/build_ffmpeg.sh)")

    files_dir = os.path.join(ROOT, "media/files")
    names = sorted(os.listdir(files_dir)) if os.path.isdir(files_dir) else []
    names = [n for n in names if os.path.isfile(os.path.join(files_dir, n)) and not n.startswith(".")]
    if len(names) > MAX_ENTRIES:
        sys.exit("%d fichiers maximum dans media/files" % MAX_ENTRIES)

    body = bytearray()

    def add(data):
        sector = HEADER_SECTORS + len(body) // 512
        body.extend(data + b"\0" * (-len(data) % 512))
        return sector

    module_sector = add(module)
    table = b""
    for name in names:
        if len(name.encode()) >= NAME_LEN or not name.isascii() or " " in name:
            sys.exit("nom invalide (47 caracteres ASCII, sans espace) : " + name)
        data = open(os.path.join(files_dir, name), "rb").read()
        if len(data) > MAX_FILE:
            sys.exit(name + " : 32 Mo maximum")
        table += struct.pack("<48sII", name.encode(), add(data), len(data))

    header = struct.pack("<4sIIII3I", b"MKMP", 1, len(names), module_sector, len(module), 0, 0, 0) + table
    header += b"\0" * (HEADER_SECTORS * 512 - len(header))
    open(out, "wb").write(header + body)
    print("[media] %s : module %d Ko, %d fichier(s)" % (out, len(module) // 1024, len(names)))


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build/media.pak"))
