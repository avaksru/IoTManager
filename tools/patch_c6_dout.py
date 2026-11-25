#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# Патч заголовка ESP-образа под режим flash DOUT (+ пересчёт SHA256-дайджеста).
#
# Часть партий плат ESP32-C6 (шилд OpenTherm) имеет флеш, разведённый в режиме
# Dual Output — образ со штатным DIO/QIO на них не стартует («Invalid image block,
# can't boot»). Режим задаётся байтом 0x2 заголовка образа: 0x00=QIO, 0x01=QOUT,
# 0x02=DIO, 0x03=DOUT.
#
# После смены байта режима меняются байты образа, поэтому SHA256-дайджест,
# добавленный в конец образа (hash_appended, так строит esptool/IDF), пересчитывается
# на месте — так же, как это делает esptool (merge_bin: «SHA digest in image updated»).
# Применимо к bootloader.bin и к объединённым образам (образ на 0x0 — bootloader).
#
# Для новых сборок используйте tools/create_flash_bin.py — там dout ставится
# автоматически (см. README «Прошивка вручную»).
#
# Использование:
#   python tools/patch_c6_dout.py <файл.bin> [<файл.bin> ...]
# например:
#   python tools/patch_c6_dout.py iotm/ESP32C6_8MB/flash.bin iotm/ESP32C6_8MB/bootloader.bin

import hashlib
import struct
import sys

MODE_DOUT = 0x03
HEADER_NAMES = {0x00: "QIO", 0x01: "QOUT", 0x02: "DIO", 0x03: "DOUT"}


def image_digest_info(data):
    """Разбирает ESP-образ и возвращает (позиция SHA256, дайджест_актуален) или None.

    Раскладка как в esptool (bin_image.py): заголовок 24 байта, байт 8 == 0xEE,
    байт 23 == hash_appended; за сегментами байт чексуммы на позиции,
    оканчивающейся на %16 == 15, затем 32 байта SHA256.
    """
    if len(data) < 25 or data[0] != 0xE9 or data[8] != 0xEE:
        return None
    if data[23] != 1:  # дайджест в образ не добавлялся
        return None
    pos = 24
    for _ in range(data[1]):
        if pos + 8 > len(data):
            return None
        seg_len = struct.unpack("<I", data[pos + 4:pos + 8])[0]
        pos += 8 + seg_len
    pos += 15 - pos % 16  # выравнивание как в esptool (align_file_position)
    digest_at = pos + 1   # байт простой чексуммы (на него смен режима не влияет)
    if digest_at + 32 > len(data):
        return None
    matches = hashlib.sha256(data[:digest_at]).digest() == data[digest_at:digest_at + 32]
    return digest_at, matches


def patch_file(path):
    """Ставит байт режима в DOUT и пересчитывает SHA256-дайджест образа. True — успешно."""
    with open(path, "r+b") as f:
        data = bytearray(f.read())
        if len(data) < 4 or data[0] != 0xE9:
            print(f"[SKIP] {path}: нет ESP-заголовка (первые байты {bytes(data[:4]).hex()})")
            return False

        old_mode = data[2]
        if old_mode != MODE_DOUT:
            data[2] = MODE_DOUT
            f.seek(2)
            f.write(bytes([MODE_DOUT]))

        info = image_digest_info(data)
        if info is None:
            print(f"[OK]   {path}: {HEADER_NAMES.get(old_mode, hex(old_mode))} -> DOUT, SHA256-дайджеста в образе нет")
            return True
        digest_at, was_valid = info
        if was_valid and old_mode == MODE_DOUT:
            print(f"[OK]   {path}: уже DOUT, дайджест актуален")
            return True
        new_digest = hashlib.sha256(bytes(data[:digest_at])).digest()
        f.seek(digest_at)
        f.write(new_digest)
        if old_mode != MODE_DOUT:
            print(f"[FIX]  {path}: {HEADER_NAMES.get(old_mode, hex(old_mode))} -> DOUT, SHA256-дайджест пересчитан (в {hex(digest_at)})")
        else:
            print(f"[FIX]  {path}: режим уже DOUT, пересчитан SHA256-дайджест (в {hex(digest_at)})")
        return True


def main():
    if len(sys.argv) < 2:
        print("Использование: python tools/patch_c6_dout.py <файл.bin> [...]")
        print("Пример: python tools/patch_c6_dout.py iotm/ESP32C6_8MB/flash.bin iotm/ESP32C6_8MB/bootloader.bin")
        sys.exit(1)
    failed = False
    for path in sys.argv[1:]:
        try:
            if not patch_file(path):
                failed = True
        except OSError as e:
            print(f"[ERR]  {path}: {e}")
            failed = True
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
