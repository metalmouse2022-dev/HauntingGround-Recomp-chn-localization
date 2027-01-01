#!/usr/bin/env python3
"""
Haunting Ground (USA SLUS-21075) 全量静态英文文本提取工具（零依赖）
提取范围:
  1. /SUBSCR/MSG_BASE.BIN, MSG_SUB.BIN, MSG_END.BIN
  2. 全部 ST_*/ST_*.PAC 内嵌消息段（自动校验 u16 count + u16 offsets 指针表）
  3. 同步扫描其余 .PAC / .BIN 文件，确认无遗漏消息库

输出:
  zh_cn/en_master.json   全部来源条目明细（source, id, text, raw_hex）
  zh_cn/en_unique.tsv    去重英文键总表（key, occurrences, sources, char_len）
"""

import collections
import json
import os
import struct
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.dirname(SCRIPT_DIR)
sys.path.insert(0, SCRIPT_DIR)

from cvm_msg_extractor import decode_hg_string, open_cvm_files, parse_msg_bank

DEFAULT_CVM = os.path.join(ROOT_DIR, "HauntingGround-Recomp-Project", "game", "DATA.CVM")
OUT_JSON = os.path.join(ROOT_DIR, "zh_cn", "en_master.json")
OUT_TSV = os.path.join(ROOT_DIR, "zh_cn", "en_unique.tsv")

# 已知合法控制码集合（用于校验某段字节是否真是消息库）
VALID_CTRL = set(range(0x00, 0x1E)) | set(range(0xC0, 0xD4)) | {0xFF}


def is_msg_bank(sec: bytes) -> bool:
    """判定一段二进制数据是否为 Haunting Ground 消息表（允许复用/回跳偏移）。"""
    n = len(sec)
    if n < 8:
        return False
    cnt = struct.unpack_from("<H", sec, 0)[0]
    if cnt == 0 or cnt > 4096:
        return False
    hdr_end = 2 + cnt * 2
    if hdr_end >= n:
        return False
    offs = [struct.unpack_from("<H", sec, 2 + i * 2)[0] for i in range(cnt)]
    min_off = min(offs)
    max_off = max(offs)
    # 允许少量对齐填充以及复用/空条目回跳 first_off
    if min_off < hdr_end or min_off > hdr_end + 64 or max_off >= n:
        return False
    # 采样文本区，确认存在可读 ASCII 文本且控制码合法
    body = sec[min_off:].rstrip(b"\x00")
    if len(body) < 4:
        return False
    ascii_cnt = sum(1 for b in body if 0x20 <= b < 0x7F)
    ctrl_cnt = sum(1 for b in body if b in VALID_CTRL)
    good_ratio = (ascii_cnt + ctrl_cnt) / len(body)
    return ascii_cnt >= 3 and good_ratio >= 0.80


def extract_pac_msg_banks(blob: bytes):
    """读取 PAC 头部 u32 偏移表（不遇 0 提前中止），返回所有通过校验的消息段 [(sec_idx, sec_off, entries)]。"""
    if len(blob) < 16:
        return []
    first = struct.unpack_from("<I", blob, 0)[0]
    if first == 0 or first > len(blob) or (first % 4 != 0) or first > 0x2000:
        return []
    max_entries = min(first // 4, 256)
    slots = [struct.unpack_from("<I", blob, i * 4)[0] for i in range(max_entries)]
    valid = [(i, v) for i, v in enumerate(slots) if 0 < v < len(blob)]
    if not valid:
        return []
    uniq_offs = sorted(set(v for _, v in valid))
    next_map = {
        o: (uniq_offs[k + 1] if k + 1 < len(uniq_offs) else len(blob))
        for k, o in enumerate(uniq_offs)
    }

    seen_offs = set()
    found = []
    for idx, s in valid:
        if s in seen_offs:
            continue
        seen_offs.add(s)
        e = next_map[s]
        if e <= s + 8:
            continue
        sec = blob[s:e]
        if is_msg_bank(sec):
            entries = parse_msg_bank(sec, "ascii")
            # 过滤纯空/纯控制符
            real = [x for x in entries if x["text"] and any(c.isalpha() for c in x["text"])]
            if real:
                found.append((idx, s, entries))
    return found


def has_meaningful_text(s: str) -> bool:
    """过滤完全空白或仅含占位控制码的条目（保留短英文 UI 如 YES/NO）。"""
    # 粗略剥离 {...} 标签后看是否还有可见字符
    out = []
    in_b = False
    for ch in s:
        if ch == "{":
            in_b = True
        elif ch == "}":
            in_b = False
        elif not in_b:
            out.append(ch)
    rem = "".join(out).strip()
    return any(c.isalnum() for c in rem)


def main():
    cvm_path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_CVM
    f, files = open_cvm_files(cvm_path)
    all_records = []
    source_stats = []
    unique_map = collections.OrderedDict()  # key -> [count, set(sources)]

    def record(src: str, mid: int, text: str, raw_hex: str):
        all_records.append({"source": src, "id": mid, "text": text, "raw_hex": raw_hex})
        if not has_meaningful_text(text):
            return
        if text not in unique_map:
            unique_map[text] = [1, [src]]
        else:
            unique_map[text][0] += 1
            if len(unique_map[text][1]) < 4 and src not in unique_map[text][1]:
                unique_map[text][1].append(src)

    try:
        # 1. SUBSCR/MSG_*.BIN
        for path in ("SUBSCR/MSG_BASE.BIN", "SUBSCR/MSG_SUB.BIN", "SUBSCR/MSG_END.BIN"):
            if path not in files:
                continue
            off, sz = files[path]
            f.seek(off)
            blob = f.read(sz)
            entries = parse_msg_bank(blob, "ascii")
            n_real = 0
            for e in entries:
                if e["text"]:
                    record(f"/{path}", e["id"], e["text"], e["raw_hex"])
                    if has_meaningful_text(e["text"]):
                        n_real += 1
            source_stats.append((f"/{path}", len(entries), n_real))

        # 2. 扫描全部 .PAC 文件（主要是 168 个 ST_*/ST_*.PAC）
        pac_paths = sorted(k for k in files if k.endswith(".PAC"))
        pac_hit = 0
        pac_total_entries = 0
        other_hits = []
        for path in pac_paths:
            off, sz = files[path]
            f.seek(off)
            blob = f.read(sz)
            banks = extract_pac_msg_banks(blob)
            if not banks:
                continue
            pac_hit += 1
            for sec_idx, sec_off, entries in banks:
                src = f"/{path}#sec{sec_idx}"
                n_real = 0
                for e in entries:
                    if e["text"]:
                        record(src, e["id"], e["text"], e["raw_hex"])
                        if has_meaningful_text(e["text"]):
                            n_real += 1
                pac_total_entries += n_real
                if not path.startswith("ST_"):
                    other_hits.append((src, n_real))
        print(f"Scanned {len(pac_paths)} .PAC files -> {pac_hit} contain message banks ({pac_total_entries} meaningful entries)")
        if other_hits:
            print("Non-ST PAC hits:", other_hits[:20])

        # 3. 检查非 SUBSCR 的 .BIN 文件是否还有遗漏消息表（排除 DE*/EV* MARK/PARAMS）
        other_bins = sorted(k for k in files if k.endswith(".BIN") and not k.startswith(("SUBSCR/", "SYSTEM/", "DE", "EV")))
        if other_bins:
            print("Other .BIN files:", other_bins[:20])
    finally:
        f.close()

    os.makedirs(os.path.dirname(OUT_JSON), exist_ok=True)
    total_chars = sum(len(k) for k in unique_map)
    total_words = sum(len(k.split()) for k in unique_map)

    with open(OUT_JSON, "w", encoding="utf-8") as out:
        json.dump({
            "source_cvm": os.path.basename(cvm_path),
            "total_records": len(all_records),
            "unique_meaningful": len(unique_map),
            "unique_words": total_words,
            "unique_chars": total_chars,
            "records": all_records,
        }, out, ensure_ascii=False, indent=2)

    with open(OUT_TSV, "w", encoding="utf-8", newline="\n") as out:
        out.write("# key\tcount\tsources\tchar_len\n")
        for key, (cnt, srcs) in unique_map.items():
            out.write(f"{key}\t{cnt}\t{','.join(srcs)}\t{len(key)}\n")

    print("\n=== SUBSCR MSG_*.BIN ===")
    for src, tot, real in source_stats:
        print(f"  {src:<26} total={tot:>4}  meaningful={real:>4}")
    print(f"\n=== TOTAL SUMMARY ===")
    print(f"  Total non-empty records : {len(all_records):,}")
    print(f"  Unique meaningful keys  : {len(unique_map):,}")
    print(f"  Unique word count       : {total_words:,}")
    print(f"  Unique char count       : {total_chars:,}")
    print(f"  Wrote JSON : {OUT_JSON}")
    print(f"  Wrote TSV  : {OUT_TSV}")


if __name__ == "__main__":
    main()
