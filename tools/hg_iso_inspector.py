#!/usr/bin/env python3
"""
Haunting Ground / Demento PS2 ISO & DATA.CVM 零依赖体检工具 (纯 Python 3)
功能:
  1. 解析 PS2 ISO9660 识别游戏编号 (SLUS-21075 美版 / SLPM-65913 日版或中文汉化版 / SLES-52877 欧版)
  2. 对美版 SLUS-21075 自动校验官方 disc.json 的精确 SHA-256
  3. 无需解压，直接透视 ISO 内的 DATA.CVM (跳过 3 扇区 CVM 头) 内部目录树，列出所有文本/字库文件

用法:
  python3 hg_iso_inspector.py <path_to_game.iso> [--no-hash]
"""

import argparse
import hashlib
import os
import struct
import sys
from typing import Dict, List, Tuple


SECTOR = 2048
CVM_HDR_SECTORS = 3

OFFICIAL_SHA256 = {
    "SLUS_210.75": (3650608, "3b374d53a499d2c17b205274ee9eb34280768f294f970ebf6ae6731f6a2dacb8"),
    "DATA.CVM": (1577156608, "308f99c32f65f72f649a978956379433d13ba2e26b8f654b1385fb651bac658c"),
}


def walk_iso9660(f, base_offset: int) -> Dict[str, Tuple[int, int]]:
    """从 base_offset 处解析 ISO9660 文件系统，返回 {UPPER_PATH: (abs_byte_offset, size)}。"""
    f.seek(base_offset + 16 * SECTOR)
    pvd = f.read(SECTOR)
    if len(pvd) < SECTOR or pvd[1:6] != b"CD001":
        raise ValueError("未找到有效的 ISO9660 PVD (CD001)")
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


def sha256_range(f, offset: int, size: int) -> str:
    h = hashlib.sha256()
    f.seek(offset)
    left = size
    while left > 0:
        chunk = f.read(min(left, 1 << 22))
        if not chunk:
            break
        h.update(chunk)
        left -= len(chunk)
    return h.hexdigest()


def inspect(path: str, compute_hash: bool):
    print(f"=== 正在体检: {path} ===")
    sz = os.path.getsize(path)
    print(f"文件大小: {sz / (1024**3):.2f} GB ({sz:,} bytes)")

    with open(path, "rb") as f:
        iso_files = walk_iso9660(f, 0)
        print(f"ISO 顶层文件数: {len(iso_files)}")

        if "SYSTEM.CNF" not in iso_files:
            print("[错误] 未找到 SYSTEM.CNF，非 PS2 光盘镜像。")
            return
        cnf_off, cnf_sz = iso_files["SYSTEM.CNF"]
        f.seek(cnf_off)
        cnf = f.read(min(cnf_sz, 512)).decode("latin1", errors="replace").strip()
        print("\n--- SYSTEM.CNF ---")
        print(cnf)

        region = "未知版本"
        if "SLUS_210.75" in cnf:
            region = "PS2 美版 Haunting Ground (SLUS-21075, NTSC-U)"
        elif "SLPM_659.13" in cnf:
            region = "PS2 日版/民间中文版 Demento (SLPM-65913, NTSC-J)"
        elif "SLES_528.77" in cnf:
            region = "PS2 欧版 Haunting Ground (SLES-52877, PAL)"
        print(f"\n识别版本: {region}")

        # 校验美版官方 SHA-256
        if "SLUS_210.75" in cnf:
            print("\n--- 美版官方校验 (对照 tools/release/disc.json) ---")
            for fname, (exp_sz, exp_h) in OFFICIAL_SHA256.items():
                if fname not in iso_files:
                    print(f"  [缺失] {fname}")
                    continue
                off, fsz = iso_files[fname]
                sz_ok = fsz == exp_sz
                if compute_hash:
                    actual_h = sha256_range(f, off, fsz)
                    h_ok = actual_h == exp_h
                    tag = "PASS" if (sz_ok and h_ok) else "MISMATCH"
                    print(f"  [{tag}] {fname:<14} size={fsz:,} (期望 {exp_sz:,}) sha256={actual_h[:16]}...")
                else:
                    tag = "SIZE_OK" if sz_ok else "SIZE_MISMATCH"
                    print(f"  [{tag}] {fname:<14} size={fsz:,} (期望 {exp_sz:,}) [已跳过 SHA-256]")

        # 透视 DATA.CVM
        if "DATA.CVM" in iso_files:
            cvm_off, cvm_sz = iso_files["DATA.CVM"]
            f.seek(cvm_off)
            magic = f.read(4)
            print(f"\n--- DATA.CVM 内部结构 (magic={magic!r}, size={cvm_sz:,}) ---")
            try:
                cvm_files = walk_iso9660(f, cvm_off + CVM_HDR_SECTORS * SECTOR)
                print(f"DATA.CVM 内文件总数: {len(cvm_files)}")
                msg_files = sorted(
                    (p, s) for p, (_, s) in cvm_files.items()
                    if any(k in p for k in ("MSG", "SUBSCR/", "ERRMES", "FONT", "TXT"))
                )
                print(f"文本/字库相关文件 ({len(msg_files)} 个):")
                for p, s in msg_files[:40]:
                    print(f"  /{p:<36} {s:>10,} bytes")
                if len(msg_files) > 40:
                    print(f"  ... (其余 {len(msg_files) - 40} 个省略)")
            except Exception as e:
                print(f"  [警告] 解析 DATA.CVM 内部 ISO9660 失败: {e}")

        # 结论建议
        print("\n--- 汉化路线建议 ---")
        if "SLUS_210.75" in cnf:
            print("  => 可作为 HauntingGround-Recomp-Project 主游戏盘 (ingest.py)。")
        elif "SLPM_659.13" in cnf:
            print("  => 此为日版/中文汉化盘，不可直接作为重编译主盘启动；")
            print("     但可用 tools/cvm_msg_extractor.py 提取其中的中文文本，作为美版 PC 主机侧 Hook 汉化的译文底稿！")
        else:
            print("  => 不支持作为重编译主盘，仅可作参考。")


def main():
    p = argparse.ArgumentParser(description="Haunting Ground / Demento ISO & DATA.CVM 体检工具")
    p.add_argument("isos", nargs="+", help="一个或多个 .iso 路径")
    p.add_argument("--no-hash", action="store_true", help="跳过 1.5GB DATA.CVM 的 SHA-256 计算以加快速度")
    args = p.parse_args()
    for iso in args.isos:
        inspect(iso, not args.no_hash)
        print()


if __name__ == "__main__":
    main()
