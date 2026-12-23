"""指纹语料：把公开漏洞库整理成「能拿去判断的指纹卡」。

为什么要单独一层：库里一条记录有几十个受影响产品、几十条参考链接，直接丢给
排序层或板子都没法用。判断「这台机器是不是那个版本」只需要三样东西——产品、
版本区间、以及一条能人工复核的出处。这一层就只留这三样，再给一个完整度分数。

关键立场（与 kb.py 一致）：区间只从记录自己的文字里摘，摘不到就留空，不按
「大概如此」去补。NVD 的 affected_products 多数只有产品名，硬推区间会造出假命中。
所以每张卡都写明 range_from：`description` 表示从描述原文解析，需要人工看一眼。

产物：
- fingerprint_corpus.jsonl：每张卡一行，按完整度倒序，供人看与复核；
- fingerprint_burn.json：给板子用的紧凑表（产品 → 区间 → CVE/CVSS），只留能判的；
- summary()：条数、能判版本的条数、来源分布、紧凑表体积估计。
"""

from __future__ import annotations

import json
import os
import re
import time
from typing import Any, Dict, Iterable, List, Optional, Tuple

# ---- 版本比较 -------------------------------------------------------------

_PRERELEASE = ("alpha", "beta", "rc", "pre", "preview", "snapshot", "dev")


def _vkey(text: str) -> Optional[Tuple[int, ...]]:
    """版本号 → 可比较的元组。只取数字段，预发布标记排在同号正式版之前。

    例：9.0.31 → (9,0,31,0)；2.0-beta9 → (2,0,0,-1)。取不到数字就返回 None，
    宁可判不了，也不拿字符串瞎比。
    """
    raw = str(text or "").strip().lower()
    if not raw:
        return None
    nums = re.findall(r"\d+", raw)
    if not nums:
        return None
    head = [int(n) for n in nums[:3]]
    while len(head) < 3:
        head.append(0)
    pre = -1 if any(tag in raw for tag in _PRERELEASE) else 0
    tail = int(nums[3]) if len(nums) > 3 else 0
    return (head[0], head[1], head[2], pre, tail)


def compare(a: str, b: str) -> Optional[int]:
    """a < b 返回 -1，相等 0，a > b 返回 1；任一侧解析不了返回 None。"""
    ka, kb = _vkey(a), _vkey(b)
    if ka is None or kb is None:
        return None
    return (ka > kb) - (ka < kb)


# ---- 区间解析 -------------------------------------------------------------
# 只认明确的英文写法；中文描述、模糊措辞一律不猜。
# 有上界的区间才算「能判」：只写「5.6.0 起」的记录，后面往往还有修复版本没提到，
# 拿它去判会把修好的机器也报成受影响——宁可标成「判不了」，等人工看原文。
_FILLER = r"(?:\s+versions?)?"
_RANGE_PATTERNS: List[Tuple[str, str]] = [
    (r"(?P<a>\d[\w.\-]*)\s+(?:through|thru|to)\s+(?P<b>\d[\w.\-]*)", "range"),
    (r"(?:before|prior\s+to|earlier\s+than|lower\s+than)" + _FILLER + r"\s+(?P<b>\d[\w.\-]*)", "lt"),
    (r"(?:up\s+to|through|at\s+or\s+before)" + _FILLER + r"\s+(?P<b>\d[\w.\-]*)", "le"),
    (r"(?P<b>\d[\w.\-]*)\s+and\s+(?:earlier|before|prior)", "le"),
    (r"(?:starting\s+(?:at|with)|from)" + _FILLER + r"\s+(?P<a>\d[\w.\-]*)"
     r"(?:\s+(?:through|to)" + _FILLER + r"\s+(?P<b>\d[\w.\-]*))?", "from"),
]
_EXCLUDE_RE = re.compile(
    r"excluding\s+(?:[a-z]+\s+){0,4}?(?P<list>\d[\w.\-]*(?:\s*,\s*(?:and\s+)?\d[\w.\-]*)*)",
    re.I,
)


def parse_range(description: str) -> Dict[str, Any]:
    """从描述里摘一个版本区间。摘不到返回空 dict（不编）。

    返回里带 usable：只有上界明确（含「早于 X」「直到 X」）才算能判断；
    只有下界的（「5.6.0 起」）留作参考，不参与判断。
    """
    text = str(description or "")
    if not text:
        return {}
    low = text.lower()
    for pattern, kind in _RANGE_PATTERNS:
        match = re.search(pattern, low, re.I)
        if not match:
            continue
        groups = match.groupdict()
        start = groups.get("a") or ""
        end = groups.get("b") or ""
        if kind == "lt":
            start = ""
        if not end:
            continue  # 只有下界：换下一个写法找，找不到就当没有
        exclude: List[str] = []
        em = _EXCLUDE_RE.search(text)
        if em:
            exclude = [t.strip() for t in re.split(r",|\band\b", em.group("list")) if t.strip()]
        return {
            "start": start,
            "end": end,
            "start_inclusive": True,
            "end_inclusive": (kind != "lt"),
            "exclude": exclude,
            "usable": True,
            "range_from": "description",
            "range_text": match.group(0).strip(),
        }
    return {}


def in_range(version: str, rng: Dict[str, Any]) -> Optional[bool]:
    """版本是否落在区间里。缺版本、区间不完整或不可用时返回 None（不知道就说不知道）。"""
    if not version or not rng:
        return None
    if not rng.get("usable", True):
        return None
    excluded = rng.get("exclude") or []
    for item in excluded:
        if compare(version, item) == 0:
            return False
    start = str(rng.get("start") or "")
    end = str(rng.get("end") or "")
    if start:
        rel = compare(version, start)
        if rel is None:
            return None
        if rel < 0 or (rel == 0 and not rng.get("start_inclusive", True)):
            return False
    if end:
        rel = compare(version, end)
        if rel is None:
            return None
        if rel > 0 or (rel == 0 and not rng.get("end_inclusive", True)):
            return False
    if not start and not end:
        return None
    return True


def describe_range(rng: Dict[str, Any]) -> str:
    if not rng:
        return ""
    start = str(rng.get("start") or "")
    end = str(rng.get("end") or "")
    if start and end:
        text = f"{start} – {end}"
    elif end:
        text = ("≤ " if rng.get("end_inclusive") else "< ") + end
    elif start:
        text = f"≥ {start}"
    else:
        return ""
    excluded = rng.get("exclude") or []
    if excluded:
        text += "（不含 " + "、".join(excluded) + "）"
    return text


# ---- 指纹卡 ---------------------------------------------------------------

# 完整度权重：能判版本的区间最值钱，其次是能人工复核的出处。
_W = {
    "range": 0.35,
    "refs3": 0.15,
    "refs8": 0.05,
    "cwe": 0.10,
    "vector": 0.10,
    "exploit": 0.10,
    "patch": 0.05,
    "products": 0.10,
}


def _completeness(card: Dict[str, Any]) -> Tuple[float, List[str]]:
    score = 0.0
    why: List[str] = []
    if card.get("range"):
        score += _W["range"]
        why.append("有版本区间")
    refs = card.get("references") or []
    if len(refs) >= 3:
        score += _W["refs3"]
        why.append("出处 ≥3")
    if len(refs) >= 8:
        score += _W["refs8"]
    if card.get("cwe"):
        score += _W["cwe"]
        why.append("有 CWE")
    if card.get("cvss_vector"):
        score += _W["vector"]
    if card.get("exploit_available"):
        score += _W["exploit"]
        why.append("有已知利用")
    if card.get("patch_available"):
        score += _W["patch"]
    if card.get("products"):
        score += _W["products"]
    return round(min(score, 1.0), 2), why


def card_of(record: Dict[str, Any]) -> Dict[str, Any]:
    """一条库记录 → 一张指纹卡。产品名按 "vendor product" 拆开。"""
    products: List[Dict[str, str]] = []
    for raw in (record.get("affected_products") or []):
        text = str(raw).strip()
        if not text:
            continue
        parts = text.split(" ", 1)
        vendor = parts[0] if len(parts) == 2 else ""
        name = parts[1] if len(parts) == 2 else parts[0]
        products.append({"vendor": vendor, "product": name, "raw": text})
    refs = [str(r) for r in (record.get("references") or []) if r][:12]
    card: Dict[str, Any] = {
        "vuln_id": record.get("vuln_id") or record.get("local_id") or "",
        "title": (record.get("title") or "")[:120],
        "cvss": float(record.get("cvss_score") or 0),
        "severity": record.get("severity") or "",
        "cvss_vector": record.get("cvss_vector") or "",
        "cwe": list(record.get("cwe_ids") or [])[:6],
        "source": record.get("source") or "",
        "published": str(record.get("published_date") or "")[:10],
        "products": products[:40],
        "range": parse_range(record.get("description") or ""),
        "references": refs,
        "exploit_available": bool(record.get("exploit_available")),
        "patch_available": bool(record.get("patch_available")),
        "exploit_urls": [str(u) for u in (record.get("exploit_urls") or [])][:3],
        "patch_urls": [str(u) for u in (record.get("patch_urls") or [])][:3],
    }
    score, why = _completeness(card)
    card["completeness"] = score
    card["complete_because"] = why
    card["range_text_human"] = describe_range(card["range"])
    return card


def load_library(path: Optional[str] = None) -> List[Dict[str, Any]]:
    """读库文件里的记录列表。库是 {version, vulnerabilities: [...]} 结构。"""
    target = path or library_path()
    if not os.path.exists(target):
        return []
    with open(target, "r", encoding="utf-8") as handle:
        payload = json.load(handle)
    if isinstance(payload, dict):
        rows = payload.get("vulnerabilities") or []
    else:
        rows = payload
    return [row for row in rows if isinstance(row, dict)]


def library_path() -> str:
    """默认库文件：数据目录下 vuln_feeds/vulnerabilities.json。"""
    try:
        from libertas.paths import get_data_dir  # type: ignore

        base = str(get_data_dir())
    except Exception:  # noqa: BLE001
        base = os.environ.get("LIBERTAS_DATA_DIR") or os.path.join(os.path.expanduser("~"), "LibertasData")
    return os.path.join(base, "vuln_feeds", "vulnerabilities.json")


def corpus_dir() -> str:
    try:
        from libertas.paths import get_data_dir  # type: ignore

        base = str(get_data_dir())
    except Exception:  # noqa: BLE001
        base = os.environ.get("LIBERTAS_DATA_DIR") or os.path.join(os.path.expanduser("~"), "LibertasData")
    return os.path.join(base, "scope")


def build(records: Optional[Iterable[Dict[str, Any]]] = None) -> List[Dict[str, Any]]:
    """建语料：每张卡一行，按完整度倒序，同 CVE 只留一张。"""
    rows = list(records) if records is not None else load_library()
    seen: Dict[str, Dict[str, Any]] = {}
    for row in rows:
        card = card_of(row)
        key = card["vuln_id"] or card["title"]
        if not key:
            continue
        old = seen.get(key)
        if old is None or card["completeness"] >= old["completeness"]:
            seen[key] = card
    cards = sorted(seen.values(), key=lambda c: (-c["completeness"], -c["cvss"], c["vuln_id"]))
    return cards


def burn_table(cards: List[Dict[str, Any]]) -> Dict[str, Any]:
    """给板子的紧凑表：只留「产品 + 区间 + CVE/CVSS」，判不了的区间不要。

    一条一行，字段名压到一个字母，是为了省下镜像里的空间；体积在这儿算出来，
    烧之前先看数，别等烧完才发现放不下。
    """
    rows: List[Dict[str, Any]] = []
    for card in cards:
        rng = card.get("range") or {}
        if not rng:
            continue
        for prod in card.get("products") or []:
            name = (prod.get("product") or "").strip()
            if not name:
                continue
            rows.append({
                "p": name[:48],
                "v": card["vuln_id"],
                "s": str(rng.get("start") or ""),
                "e": str(rng.get("end") or ""),
                "ei": 1 if rng.get("end_inclusive") else 0,
                "x": (rng.get("exclude") or [])[:4],
                "c": card["cvss"],
            })
    rows.sort(key=lambda r: (r["p"], -float(r["c"] or 0)))
    blob = json.dumps({"v": 1, "rows": rows}, ensure_ascii=False, separators=(",", ":"))
    return {
        "success": True,
        "rows": len(rows),
        "products": len({r["p"] for r in rows}),
        "bytes": len(blob.encode("utf-8")),
        "table": {"v": 1, "rows": rows},
        "blob": blob,
    }


def summary(cards: List[Dict[str, Any]]) -> Dict[str, Any]:
    with_range = [c for c in cards if c.get("range")]
    by_source: Dict[str, int] = {}
    for card in cards:
        src = card.get("source") or "unknown"
        by_source[src] = by_source.get(src, 0) + 1
    burn = burn_table(cards) if cards else {"rows": 0, "bytes": 0, "products": 0}
    return {
        "success": True,
        "cards": len(cards),
        "with_range": len(with_range),
        "with_refs": len([c for c in cards if len(c.get("references") or []) >= 3]),
        "avg_completeness": round(sum(c["completeness"] for c in cards) / len(cards), 2) if cards else 0.0,
        "by_source": by_source,
        "burn_rows": burn["rows"],
        "burn_bytes": burn["bytes"],
        "path": library_path(),
    }


def write_outputs(cards: List[Dict[str, Any]], out_dir: Optional[str] = None) -> Dict[str, Any]:
    """落盘：语料 jsonl + 烧录用紧凑表。返回写到哪里、多大。"""
    target = out_dir or corpus_dir()
    os.makedirs(target, exist_ok=True)
    corpus_path = os.path.join(target, "fingerprint_corpus.jsonl")
    with open(corpus_path, "w", encoding="utf-8") as handle:
        for card in cards:
            handle.write(json.dumps(card, ensure_ascii=False) + "\n")
    burn = burn_table(cards)
    burn_path = os.path.join(target, "fingerprint_burn.json")
    with open(burn_path, "w", encoding="utf-8") as handle:
        json.dump(burn["table"], handle, ensure_ascii=False, separators=(",", ":"))
    return {
        "success": True,
        "corpus_path": corpus_path,
        "corpus_rows": len(cards),
        "burn_path": burn_path,
        "burn_rows": burn["rows"],
        "burn_bytes": burn["bytes"],
        "built_at": int(time.time()),
    }
