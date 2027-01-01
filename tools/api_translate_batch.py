#!/usr/bin/env python3
"""
Haunting Ground 批量 API 翻译脚本（零第三方依赖，安全读取本地私有 Key，绝不打印凭据）

特性:
  1. 严格遵循主人约定模型优先级并自动降级:
     Helium -> Gemini 4 Hydrogen -> gemini-3.5-flash-lite -> 3.1
  2. 支持多 Key 轮换（仅从本地私有文件读取，单通道 x-goog-api-key 传递，日志严禁出现任何 Key）
  3. 每模型每日 500 次请求上限记账；连续 2 次不通自动跳过并记冷却时间（5 分钟后重试）
  4. 自动复用 zh_cn/tm.tsv 译文库去重，注入 zh_cn/glossary.tsv 术语表
  5. 严格校验 ID 集合一致与占位符保留（{NL}, {COL:n}, {/COL}, {VAR:n}, {BTN:...}, {C:...}）
  6. 断点续译（每完成一批原子写入 zh_cn/tm.tsv 和 zh_cn/api_state.json）

用法:
  python tools/api_translate_batch.py --probe-models
  python tools/api_translate_batch.py --dry-run
  python tools/api_translate_batch.py --max-batches 5 --batch-size 25
"""

import argparse
import collections
import concurrent.futures
import json
import os
import re
import sys
import threading
import time
import urllib.error
import urllib.request

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.dirname(SCRIPT_DIR)
ZH_DIR = os.path.join(ROOT_DIR, "zh_cn")

DEFAULT_KEY_FILE = os.environ.get("HG_GEMINI_KEY_FILE", "")
DEFAULT_INPUT = os.path.join(ZH_DIR, "en_unique.tsv")
DEFAULT_GLOSSARY = os.path.join(ZH_DIR, "glossary.tsv")
DEFAULT_TM = os.path.join(ZH_DIR, "tm.tsv")
DEFAULT_DICT = os.path.join(ZH_DIR, "dict.tsv")
DEFAULT_STATE = os.path.join(ZH_DIR, "api_state.json")

API_BASE = "https://generativelanguage.googleapis.com/v1beta"
TAG_RE = re.compile(r"\{(?:NL|COL:\d+|/COL|VAR:\d+|ACT:\d+|BTN:[^}]+|C:0x[0-9A-Fa-f:]+|0x[0-9A-Fa-f]+)\}")
DAILY_LIMIT_PER_MODEL = 500
COOLDOWN_SEC = 300

# 按优先级匹配的关键词组（依据 /models 返回的实际可用 ID 动态匹配）
PREFERRED_PATTERNS = [
    ("helium",     re.compile(r"helium", re.I)),
    ("hydrogen",   re.compile(r"hydrogen", re.I)),
    ("3.5-flash-lite", re.compile(r"gemini[-_.]?3[._-]5[-_.]?flash[-_.]?lite", re.I)),
    ("3.1-flash-lite", re.compile(r"gemini[-_.]?3[._-]1[-_.]?flash[-_.]?lite", re.I)),
    ("3.1-fallback",   re.compile(r"gemini[-_.]?3[._-]1", re.I)),
]


def load_keys(path: str):
    """安全读取环境变量 GEMINI_API_KEY 或本地私有 Key 文件（不打印任何内容）。"""
    if not path or not os.path.isfile(path):
        env_key = os.environ.get("GEMINI_API_KEY", "").strip()
        return [env_key] if len(env_key) >= 24 else []
    raw = open(path, "r", encoding="utf-8", errors="ignore").read()
    # 仅提取非空、不含中文注释、长度合理的token（如 AIza... 或类似 API key）
    keys = []
    for line in raw.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        for part in re.split(r"[\s,;]+", line):
            part = part.strip().strip('"').strip("'")
            if len(part) >= 24 and re.fullmatch(r"[A-Za-z0-9_\-\.]+", part):
                if part not in keys:
                    keys.append(part)
    return keys


def api_json(url: str, key: str, payload=None, timeout: int = 60):
    data = json.dumps(payload, ensure_ascii=False).encode("utf-8") if payload is not None else None
    req = urllib.request.Request(
        url,
        data=data,
        headers={
            "x-goog-api-key": key,
            "Content-Type": "application/json",
        },
        method="POST" if data is not None else "GET",
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        body = ""
        try:
            body = e.read().decode("utf-8", errors="ignore")[:300]
        except Exception:
            pass
        # 严禁在错误信息中回显任何 key
        body = body.replace(key, "<REDACTED>")
        return e.code, {"error": body}
    except Exception as e:
        msg = str(e).replace(key, "<REDACTED>")
        return 0, {"error": msg}


def probe_models(key: str):
    st, data = api_json(f"{API_BASE}/models?pageSize=200", key, payload=None, timeout=30)
    if st != 200:
        return st, [], data.get("error", "")
    names = []
    for m in data.get("models", []):
        methods = m.get("supportedGenerationMethods", [])
        if "generateContent" in methods:
            nm = m.get("name", "")
            if nm.startswith("models/"):
                nm = nm[len("models/"):]
            if re.search(r"(image|tts|transcribe|audio|lyria|omni|customtools)", nm, re.I):
                continue
            names.append(nm)
    ordered = []
    for tier, pat in PREFERRED_PATTERNS:
        hits = sorted(n for n in names if pat.search(n) and n not in ordered)
        for h in hits:
            ordered.append(h)
    return 200, ordered, names


def load_tsv_kv(path: str):
    d = collections.OrderedDict()
    if not os.path.isfile(path):
        return d
    with open(path, "r", encoding="utf-8-sig") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) >= 2 and parts[0] and parts[1]:
                d[parts[0]] = parts[1]
    return d


def load_en_unique(path: str):
    items = []
    with open(path, "r", encoding="utf-8-sig") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            if parts[0]:
                items.append(parts[0])
    return items


def check_tags(src: str, dst: str):
    """校验核心动态占位符与分页/选项/对齐控制码未被破坏。"""
    def core_tags(s):
        return sorted(t for t in TAG_RE.findall(s) if not t.startswith("{C:") and t != "{NL}")
    if core_tags(src) != core_tags(dst):
        return False
    if src.count("{C:0x02}") != dst.count("{C:0x02}"):
        return False
    if src.count("{C:0x12}") != dst.count("{C:0x12}"):
        return False
    if src.count("{C:0x14}") != dst.count("{C:0x14}"):
        return False
    src_0f = re.findall(r"\{C:0x0F:[0-9A-Fa-f]{4}\}", src)
    dst_0f = re.findall(r"\{C:0x0F:[0-9A-Fa-f]{4}\}", dst)
    if src_0f != dst_0f:
        return False
    return True


def save_tm_atomic(path: str, tm: dict):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Haunting Ground 译文库 (TM)：<美版原文键>\\t<简体中文译文>\n")
        for k, v in tm.items():
            f.write(f"{k}\t{v}\n")
    os.replace(tmp, path)


def build_prompt(batch, glossary):
    rel_gloss = []
    joined = " ".join(x[1] for x in batch).lower()
    for en, zh in glossary.items():
        if en.lower() in joined:
            rel_gloss.append(f"{en} -> {zh}")
    gloss_str = "\n".join(rel_gloss[:60]) if rel_gloss else "（无）"
    payload = [{"id": i, "en": txt} for i, txt in batch]
    return (
        "你是经典生存恐怖游戏《狂城丽影》(Haunting Ground) 的专业英译中本地化翻译。\n"
        "请将以下 JSON 数组中的英文游戏文本翻译成自然、克制、符合哥特恐怖氛围的简体中文。\n"
        "硬性要求：\n"
        "1. 原样保留所有花括号控制标签：{NL}、{COL:数字}、{/COL}、{VAR:数字}、{BTN:...}、{ACT:数字}、{C:...}、{0x..}，不可删改或翻译标签内部。\n"
        "2. 特别注意：{C:0x02} 是翻页符，{C:0x0F:XXXX} 是选项标记，{C:0x12}/{C:0x14} 是对齐符，必须原样保留且数量与原文完全一致。\n"
        "3. 禁止输出字面 {2（如 PlayStation{2 应写为 PlayStation 2，DUALSHOCK{2 应写为 DUALSHOCK 2）。\n"
        "4. 严格遵守术语表。\n"
        "5. 只返回合法 JSON 数组，每项形如 {\"id\": <原id>, \"zh\": \"<译文>\"}，ID 集合必须与输入完全一致，不要输出任何额外说明或 Markdown 代码块。\n\n"
        f"术语表：\n{gloss_str}\n\n"
        f"待译列表：\n{json.dumps(payload, ensure_ascii=False)}"
    )


def parse_json_array(text: str):
    text = text.strip()
    if text.startswith("```"):
        text = re.sub(r"^```[a-zA-Z]*\s*", "", text)
        text = re.sub(r"\s*```$", "", text)
    return json.loads(text)


def load_state(path: str):
    if os.path.isfile(path):
        try:
            return json.load(open(path, "r", encoding="utf-8"))
        except Exception:
            pass
    return {"date": time.strftime("%Y-%m-%d"), "counts": {}, "fails": {}, "cooldown_until": {}}


def save_state(path: str, st: dict):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(st, f, ensure_ascii=False, indent=2)
    os.replace(tmp, path)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--key-file", default=DEFAULT_KEY_FILE)
    p.add_argument("--input", default=DEFAULT_INPUT)
    p.add_argument("--glossary", default=DEFAULT_GLOSSARY)
    p.add_argument("--tm", default=DEFAULT_TM)
    p.add_argument("--dict-out", default=DEFAULT_DICT)
    p.add_argument("--batch-size", type=int, default=25)
    p.add_argument("--workers", type=int, default=1, help="并发工作线程数（建议不超过 Key 数）")
    p.add_argument("--max-batches", type=int, default=0, help="0 表示跑完")
    p.add_argument("--probe-models", action="store_true")
    p.add_argument("--dry-run", action="store_true")
    args = p.parse_args()

    keys = load_keys(args.key_file)
    print(f"Loaded {len(keys)} API key(s) from private config (values hidden).")
    if not keys:
        sys.exit("[错误] 未在私有配置文件中找到有效 API Key。")

    if args.probe_models:
        st, ordered, all_names = probe_models(keys[0])
        if st != 200:
            sys.exit(f"[错误] 查询模型列表失败: HTTP {st} {all_names}")
        print(f"Total generateContent models: {len(all_names)}")
        print("Matched priority fallback chain:", ordered)
        print("Sample gemini/helium/hydrogen IDs:", [n for n in all_names if re.search(r"helium|hydrogen|flash|3\.1|3\.5", n, re.I)][:40])
        return

    glossary = load_tsv_kv(args.glossary)
    tm = load_tsv_kv(args.tm)
    # 兼容并导入已有 dict.tsv 词条入 TM
    existing_dict = load_tsv_kv(args.dict_out)
    for k, v in existing_dict.items():
        tm.setdefault(k, v)

    all_en = load_en_unique(args.input)
    pending = [k for k in all_en if k not in tm]
    print(f"Glossary: {len(glossary)} | TM existing: {len(tm)} | Total unique EN: {len(all_en)} | Pending: {len(pending)}")
    if args.dry_run:
        batches = (len(pending) + args.batch_size - 1) // args.batch_size
        print(f"[DRY-RUN] Would send ~{batches} batch(es) of {args.batch_size} entries.")
        return
    if not pending:
        print("All entries already in TM!")
        return

    st_code, models, extra = probe_models(keys[0])
    if st_code != 200 or not models:
        sys.exit(f"[错误] 无可用优先级模型: HTTP {st_code} {extra}")
    print("Active model priority chain:", models)

    state = load_state(DEFAULT_STATE)
    today = time.strftime("%Y-%m-%d")
    if state.get("date") != today:
        state = {"date": today, "counts": {}, "fails": {}, "cooldown_until": {}}

    batches_done = 0
    ok_total = 0
    fail_total = 0
    lock = threading.Lock()
    stop_flag = threading.Event()

    chunks = [pending[s : s + args.batch_size] for s in range(0, len(pending), args.batch_size)]
    if args.max_batches > 0:
        chunks = chunks[: args.max_batches]

    workers = max(1, min(args.workers, len(chunks)))
    print(f"Dispatching {len(chunks)} batch(es) with workers={workers}...", flush=True)

    def run_one(bidx: int, chunk):
        nonlocal batches_done, ok_total, fail_total
        if stop_flag.is_set():
            return
        batch = [(idx, txt) for idx, txt in enumerate(chunk)]
        prompt = build_prompt(batch, glossary)

        with lock:
            now = time.time()
            chosen = None
            for m in models:
                if state["counts"].get(m, 0) >= DAILY_LIMIT_PER_MODEL:
                    continue
                if state["cooldown_until"].get(m, 0) > now:
                    continue
                chosen = m
                break
            if not chosen:
                stop_flag.set()
                print("[暂停] 所有优先级模型均已达日限额或处于冷却中，已保存断点。", flush=True)
                return
            state["counts"][chosen] = state["counts"].get(chosen, 0) + 1
            save_state(DEFAULT_STATE, state)
            key = keys[bidx % len(keys)]

        req_body = {
            "contents": [{"parts": [{"text": prompt}]}],
            "generationConfig": {"temperature": 0.2, "responseMimeType": "application/json"},
        }
        t0 = time.time()
        status, resp = api_json(f"{API_BASE}/models/{chosen}:generateContent", key, payload=req_body, timeout=120)
        dt = time.time() - t0

        with lock:
            if status != 200:
                state["fails"][chosen] = state["fails"].get(chosen, 0) + 1
                print(f"[失败] batch={bidx+1}/{len(chunks)} model={chosen} HTTP={status} dt={dt:.1f}s fails={state['fails'][chosen]} err={str(resp.get('error',''))[:120]}", flush=True)
                if state["fails"][chosen] >= 2:
                    state["cooldown_until"][chosen] = time.time() + COOLDOWN_SEC
                    state["fails"][chosen] = 0
                    print(f"[冷却] 模型 {chosen} 连续 2 次失败，冷却 {COOLDOWN_SEC}s，切换下一顺位模型。", flush=True)
                save_state(DEFAULT_STATE, state)
                fail_total += len(chunk)
                return

            state["fails"][chosen] = 0
            try:
                cand_text = resp["candidates"][0]["content"]["parts"][0]["text"]
                arr = parse_json_array(cand_text)
                if not isinstance(arr, list):
                    raise ValueError("response is not JSON list")
                expected = {i: txt for i, txt in batch}
                accepted = 0
                rejected = 0
                seen_ids = set()
                for item in arr:
                    if not isinstance(item, dict):
                        continue
                    iid = item.get("id")
                    zh = item.get("zh")
                    if not isinstance(iid, int) or iid not in expected or iid in seen_ids or not isinstance(zh, str):
                        continue
                    seen_ids.add(iid)
                    zh = zh.replace("\r", " ").replace("\n", "{NL}").replace("\t", " ").strip()
                    if not zh:
                        rejected += 1
                        continue
                    if not check_tags(expected[iid], zh):
                        rejected += 1
                        continue
                    tm[expected[iid]] = zh
                    accepted += 1
                ok_total += accepted
                fail_total += len(chunk) - accepted
                batches_done += 1
                save_tm_atomic(args.tm, tm)
                save_state(DEFAULT_STATE, state)
                print(f"[OK] batch={bidx+1}/{len(chunks)} model={chosen} dt={dt:.1f}s accepted={accepted}/{len(chunk)} rej={rejected} tm_total={len(tm)}", flush=True)
            except Exception as e:
                fail_total += len(chunk)
                save_state(DEFAULT_STATE, state)
                print(f"[解析失败] batch={bidx+1}/{len(chunks)} model={chosen} dt={dt:.1f}s: {e}", flush=True)

    if workers == 1:
        for bidx, chunk in enumerate(chunks):
            run_one(bidx, chunk)
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
            futs = [ex.submit(run_one, bidx, chunk) for bidx, chunk in enumerate(chunks)]
            concurrent.futures.wait(futs)

    print(f"\nDone: batches={batches_done}, accepted={ok_total}, skipped_or_failed={fail_total}, tm_total={len(tm)}", flush=True)


if __name__ == "__main__":
    main()
