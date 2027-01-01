#!/usr/bin/env python3
"""
Haunting Ground / Demento DATA.CVM 文本提取工具 (纯 Python 3，零依赖)
支持直接从已解压的 game/DATA.CVM 或 PS2 .iso 镜像中的 DATA.CVM 提取 /SUBSCR/MSG_*.BIN 等消息表，
按美版 SLUS_210.75 的 bank + u16[id*2 + 2] 指针表结构解码并导出为 JSON。

用法:
  1. 列出 DATA.CVM 内所有 .BIN 文件:
     python3 cvm_msg_extractor.py list /path/to/DATA.CVM_or_ISO
  2. 提取并解码指定消息文件为 JSON (美版 ASCII):
     python3 cvm_msg_extractor.py extract /path/to/DATA.CVM_or_ISO /SUBSCR/MSG_BASE.BIN out_base.json
  3. 从日版/中文版 ISO 导出原始消息字节 (hex + 可选 Shift-JIS/GBK 试解码) 以便对齐翻译:
     python3 cvm_msg_extractor.py extract /path/to/Demento_CHS.iso /SUBSCR/MSG_BASE.BIN out_chs_raw.json --encoding raw
"""

import argparse
import json
import os
import struct
import sys
from typing import Dict, List, Optional, Tuple


SECTOR = 2048
CVM_HDR_SECTORS = 3

BTN_NAMES = {
    0xC0: "Circle",
    0xC1: "Triangle",
    0xC2: "Square",
    0xC3: "Cross",
    0xC4: "L1",
    0xC5: "L2",
    0xC6: "R1",
    0xC7: "R2",
    0xC8: "Select",
    0xC9: "Start",
}


def walk_iso9660(f, base_offset: int) -> Dict[str, Tuple[int, int]]:
    f.seek(base_offset + 16 * SECTOR)
    pvd = f.read(SECTOR)
    if len(pvd) < SECTOR or pvd[1:6] != b"CD001":
        raise ValueError("未找到有效的 ISO9660 文件系统")
    root = pvd[156:190]
    root_lba = struct.unpack_from("<I", root, 2)[0]
    root_sz = struct.unpack_from("<I", root, 10)[0]
    files: Dict[str, Tuple[int, int]] = {}

    def _walk(lba: int, size: int, prefix: str):
        f.seek(base_offset + lba * SECTOR)
        data = f.read(((size + SECTOR - 1) // SECTOR) * SECTOR)
        pos = 0
        while pos < size:
            rec_len = data[pos]
            if rec_len == 0:
                pos = ((pos // SECTOR) + 1) * SECTOR
                continue
            ext_lba = struct.unpack_from("<I", data, pos + 2)[0]
            ext_sz = struct.unpack_from("<I", data, pos + 10)[0]
            flags = data[pos + 25]
            nl = data[pos + 32]
            raw_name = data[pos + 33 : pos + 33 + nl]
            pos += rec_len
            if raw_name in (b"\x00", b"\x01"):
                continue
            name = raw_name.decode("latin1").split(";")[0].upper()
            path = f"{prefix}/{name}" if prefix else name
            if flags & 0x02:
                _walk(ext_lba, ext_sz, path)
            else:
                files[path] = (base_offset + ext_lba * SECTOR, ext_sz)

    _walk(root_lba, root_sz, "")
    return files


def open_cvm_files(path: str):
    """接受 DATA.CVM 或包含 DATA.CVM 的 .iso，返回 (file_handle, cvm_files_dict)。"""
    f = open(path, "rb")
    head = f.read(4)
    if head == b"CVMH":
        return f, walk_iso9660(f, CVM_HDR_SECTORS * SECTOR)
    # 当作 PS2 ISO 打开并寻找 DATA.CVM
    iso_files = walk_iso9660(f, 0)
    if "DATA.CVM" not in iso_files:
        f.close()
        raise ValueError("该 ISO 中未找到 DATA.CVM")
    cvm_off, _ = iso_files["DATA.CVM"]
    return f, walk_iso9660(f, cvm_off + CVM_HDR_SECTORS * SECTOR)


def decode_hg_string(buf: bytes, start: int, encoding: str) -> Tuple[str, str]:
    """
    遵循 recomp/game/keycaps.c (0x3821f0) 的控制码长度表解码一条以 0x00 结尾的字符串。
    返回 (decoded_text, raw_hex)。
    """
    i = start
    n = len(buf)
    out: List[str] = []
    raw_start = start

    while i < n:
        b = buf[i]
        if b == 0:
            break
        if b == 1:
            out.append("{NL}")
            i += 1
        elif b == 3 and i + 2 < n:
            col = buf[i + 1]
            g = buf[i + 2]
            if g in BTN_NAMES and i + 3 < n and buf[i + 3] == 4:
                out.append(f"{{BTN:{BTN_NAMES[g]}:c{col}}}")
                i += 4
            else:
                out.append(f"{{COL:{col}}}")
                i += 2
        elif b == 4:
            out.append("{/COL}")
            i += 1
        elif b == 8 and i + 1 < n:
            out.append(f"{{VAR:{buf[i+1]}}}")
            i += 2
        elif b == 0x13 and i + 1 < n:
            out.append(f"{{ACT:{buf[i+1]}}}")
            i += 2
        elif b in (0x11, 0x15) and i + 2 < n:
            mid = (buf[i + 1] << 8) | buf[i + 2]
            tag = "JMP" if b == 0x11 else "CALL"
            out.append(f"{{{tag}:0x{mid:04X}}}")
            i += 3
        elif b in (2, 5, 6, 0xD, 0x12, 0x14, 0x16, 0x17, 0x18):
            out.append(f"{{C:0x{b:02X}}}")
            i += 1
        elif b in (7, 9, 0xA, 0xC, 0x10, 0x1A, 0x1B, 0x1C, 0x1D) and i + 1 < n:
            out.append(f"{{C:0x{b:02X}:{buf[i+1]:02X}}}")
            i += 2
        elif b in (0xB, 0xE, 0xF, 0x19) and i + 2 < n:
            out.append(f"{{C:0x{b:02X}:{buf[i+1]:02X}{buf[i+2]:02X}}}")
            i += 3
        else:
            if encoding == "ascii":
                if 0x20 <= b < 0x7F:
                    out.append(chr(b))
                elif b in BTN_NAMES:
                    out.append(f"{{BTN:{BTN_NAMES[b]}}}")
                else:
                    out.append(f"{{0x{b:02X}}}")
                i += 1
            else:
                out.append(f"\\x{b:02X}")
                i += 1

    raw_hex = buf[raw_start:i].hex()
    return "".join(out), raw_hex


def parse_msg_bank(data: bytes, encoding: str) -> List[dict]:
    """
    解析 Haunting Ground 消息库:
    头部 u16 count = u16[0]（或根据首个偏移量推断），随后 u16[id + 1] 为相对 bank 起点的字节偏移。
    """
    if len(data) < 6:
        return []
    first_off = struct.unpack_from("<H", data, 2)[0]
    declared_cnt = struct.unpack_from("<H", data, 0)[0]
    # 校验是否为合法 u16 偏移表
    max_by_first = (first_off - 2) // 2 if first_off >= 4 else 0
    count = declared_cnt if (0 < declared_cnt <= max_by_first and 2 + declared_cnt * 2 <= len(data)) else max_by_first

    entries = []
    for mid in range(count):
        off = struct.unpack_from("<H", data, 2 + mid * 2)[0]
        if off >= len(data):
            continue
        text, raw_hex = decode_hg_string(data, off, encoding)
        entries.append({"id": mid, "offset": off, "text": text, "raw_hex": raw_hex, "zh": ""})
    return entries


def main():
    p = argparse.ArgumentParser(description="Haunting Ground DATA.CVM 文本提取工具")
    sub = p.add_subparsers(dest="cmd", required=True)

    p1 = sub.add_parser("list", help="列出 CVM 内所有 .BIN 文件")
    p1.add_argument("source", help="DATA.CVM 或 .iso 路径")

    p2 = sub.add_parser("extract", help="提取并解码指定消息文件为 JSON")
    p2.add_argument("source", help="DATA.CVM 或 .iso 路径")
    p2.add_argument("cvm_path", help="CVM 内部路径，如 /SUBSCR/MSG_BASE.BIN")
    p2.add_argument("output", help="输出 JSON 路径")
    p2.add_argument("--encoding", choices=["ascii", "raw"], default="ascii")

    args = p.parse_args()
    f, files = open_cvm_files(args.source)
    try:
        if args.cmd == "list":
            bins = sorted((k, v[1]) for k, v in files.items() if k.endswith(".BIN"))
            for k, sz in bins:
                print(f"/{k:<40} {sz:>10,} bytes")
            print(f"共 {len(bins)} 个 .BIN 文件")
        elif args.cmd == "extract":
            key = args.cvm_path.upper().lstrip("/")
            if key not in files:
                sys.exit(f"[错误] CVM 中未找到: /{key}")
            off, sz = files[key]
            f.seek(off)
            blob = f.read(sz)
            entries = parse_msg_bank(blob, args.encoding)
            with open(args.output, "w", encoding="utf-8") as out:
                json.dump({"source": f"/{key}", "size": sz, "count": len(entries), "entries": entries}, out, ensure_ascii=False, indent=2)
            print(f"已提取 /{key} ({sz:,} bytes) -> {len(entries)} 条消息 -> {args.output}")
    finally:
        f.close()


if __name__ == "__main__":
    main()
