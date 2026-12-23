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


_DATE_LIKE = re.compile(r"^\d{4}[-/.]\d{1,2}([-/.]\d{1,2})?$|^\d{4}$")


def _looks_like_version(text: str) -> bool:
    """这串东西像不像版本号。

    描述里常出现 "before 066e83c (2024-05-20)" 这种提交号/日期，被当成版本上界就会
    把 4.0.4 判成"≤ 2024-05-20 命中"——误报，而且看着还挺合理。
    """
    raw = str(text or "").strip()
    if not raw or _DATE_LIKE.match(raw):
        return False
    if not re.search(r"\d", raw):
        return False
    # 光秃秃一个小整数多半不是版本："≤ 255 字节"、"≤ 7 天"、"TLS 1.2" 里的 1.2 才是版本。
    # 真版本上界几乎都带点（3.0.11）或长到像构建号（20240101）。
    if re.fullmatch(r"\d{1,3}", raw):
        return False
    return True


def parse_ranges(description: str) -> List[Dict[str, Any]]:
    """从描述里把所有版本区间都摘出来（可能不止一段）。摘不到返回空列表（不编）。

    一段不够用：NVD 的 CPE 常常只给一段，另一段只写在描述里。实测
    CVE-2017-12615 的官方区间只有 7.0.0–7.0.79，8.5.0–8.5.19 只在描述里
    「7.0.0 through 7.0.79 and 8.5.0 through 8.5.19」，只取第一段就会把
    真受影响的 8.5.19 判成不受影响。

    返回里带 usable：只有上界明确（含「早于 X」「直到 X」）才算能判断；
    只有下界的（「5.6.0 起」）留作参考，不参与判断。
    """
    text = str(description or "")
    if not text:
        return []
    low = text.lower()
    exclude: List[str] = []
    em = _EXCLUDE_RE.search(text)
    if em:
        exclude = [t.strip() for t in re.split(r",|\band\b", em.group("list")) if t.strip()]

    out: List[Dict[str, Any]] = []
    seen_text: List[str] = []
    used: List[Tuple[int, int]] = []
    for pattern, kind in _RANGE_PATTERNS:
        for match in re.finditer(pattern, low, re.I):
            # 「7.0.0 through 7.0.79」会同时被 range 和 le 两种写法各命中一次：
            # 后一种只剩「through 7.0.79」（≤ 7.0.79），当成独立区间会把
            # 7.0.80 这种其实修好的版本也算进去。同一段文字只算一次。
            span_key = (match.start(), match.end())
            if any(span_key[0] < b and a < span_key[1] for a, b in used):
                continue
            groups = match.groupdict()
            start = groups.get("a") or ""
            end = groups.get("b") or ""
            if kind == "lt":
                start = ""
            if not end:
                continue  # 只有下界：不算能判的区间
            if not _looks_like_version(end) or (start and not _looks_like_version(start)):
                continue  # 日期 / 提交号 / 纯年份：不是版本，别拿来判
            span = match.group(0).strip()
            if span in seen_text:
                continue
            seen_text.append(span)
            used.append(span_key)
            out.append({
                "start": start,
                "end": end,
                "start_inclusive": True,
                "end_inclusive": (kind != "lt"),
                "exclude": exclude,
                "usable": True,
                "range_from": "description",
                "range_text": span,
            })
    return out


def parse_range(description: str) -> Dict[str, Any]:
    """取描述里的第一段区间（老接口，保留兼容）。要多段用 parse_ranges。"""
    ranges = parse_ranges(description)
    return ranges[0] if ranges else {}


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
    """一条库记录 → 一张指纹卡。产品名按 "vendor product" 拆开。

    版本区间有两种来源，优先用官方的那一种：
    - `affected_ranges`：NVD 的 CPE 区间（versionStartIncluding / versionEndExcluding），
      明确到厂商+产品+上下界，是权威来源；
    - 描述文字里解析出来的：只在没有 CPE 区间时兜底，且标明 range_from=description。
    """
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

    # 官方 CPE 区间：一条条目就是一个「产品 + 区间」，直接转成行
    cpe_rows: List[Dict[str, Any]] = []
    for entry in (record.get("affected_ranges") or []):
        if not isinstance(entry, dict):
            continue
        name = str(entry.get("product") or "").strip()
        start = str(entry.get("start") or "").strip()
        end = str(entry.get("end") or "").strip()
        exact = str(entry.get("exact") or "").strip()
        if not name:
            continue
        if exact:
            start, end = exact, exact
        if not (start or end):
            continue
        cpe_rows.append({
            "product": name,
            "vendor": str(entry.get("vendor") or ""),
            "start": start,
            "end": end,
            "start_inclusive": bool(entry.get("start_incl", True)),
            "end_inclusive": bool(entry.get("end_incl", True)),
            "exclude": [],
            "usable": True,
            "range_from": "cpe",
        })
        if not any(p["product"] == name for p in products):
            products.append({"vendor": str(entry.get("vendor") or ""), "product": name, "raw": name})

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
        "cpe_rows": cpe_rows[:40],
        "range": parse_range(record.get("description") or ""),
        "references": refs,
        "exploit_available": bool(record.get("exploit_available")),
        "patch_available": bool(record.get("patch_available")),
        "exploit_urls": [str(u) for u in (record.get("exploit_urls") or [])][:3],
        "patch_urls": [str(u) for u in (record.get("patch_urls") or [])][:3],
    }
    if cpe_rows:
        # 有官方区间就以它为准，描述里解析的只留作参考不再参与判断
        card["range"] = {
            "start": cpe_rows[0]["start"],
            "end": cpe_rows[0]["end"],
            "start_inclusive": cpe_rows[0]["start_inclusive"],
            "end_inclusive": cpe_rows[0]["end_inclusive"],
            "exclude": [],
            "usable": True,
            "range_from": "cpe",
            "range_text": "",
        }
    score, why = _completeness(card)
    card["completeness"] = score
    card["complete_because"] = why
    card["range_text_human"] = describe_range(card["range"])
    if cpe_rows and len(cpe_rows) > 1:
        card["range_text_human"] += f"（另有 {len(cpe_rows) - 1} 条产品区间）"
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


def rows_of(card: Dict[str, Any]) -> List[Dict[str, Any]]:
    """一张卡 → 若干烧录行。有官方 CPE 区间就一条产品一行；否则用描述区间铺产品名。

    CPE 行才是能判的：产品与区间本来就绑在一起。描述解析出来的区间只挂得住
    「这张卡涉及哪些产品」，所以退回那种写法时，每条产品都带着同一个区间。
    """
    out: List[Dict[str, Any]] = []
    for entry in card.get("cpe_rows") or []:
        out.append({
            "p": (entry.get("product") or "")[:48],
            "v": card["vuln_id"],
            "s": str(entry.get("start") or ""),
            "e": str(entry.get("end") or ""),
            "ei": 1 if entry.get("end_inclusive") else 0,
            "si": 1 if entry.get("start_inclusive") else 0,
            "x": [],
            "c": card["cvss"],
        })
    if out:
        return [r for r in out if r["p"]]
    rng = card.get("range") or {}
    if not rng:
        return []
    for prod in card.get("products") or []:
        name = (prod.get("product") or "").strip()
        if not name:
            continue
        out.append({
            "p": name[:48],
            "v": card["vuln_id"],
            "s": str(rng.get("start") or ""),
            "e": str(rng.get("end") or ""),
            "ei": 1 if rng.get("end_inclusive") else 0,
            "si": 1 if rng.get("start_inclusive", True) else 0,
            "x": (rng.get("exclude") or [])[:4],
            "c": card["cvss"],
        })
    return out


def burn_table(cards: List[Dict[str, Any]]) -> Dict[str, Any]:
    """给板子的紧凑表：只留「产品 + 区间 + CVE/CVSS」，判不了的区间不要。

    一条一行，字段名压到一个字母，是为了省下镜像里的空间；体积在这儿算出来，
    烧之前先看数，别等烧完才发现放不下。
    """
    rows: List[Dict[str, Any]] = []
    for card in cards:
        rows.extend(rows_of(card))
    rows.sort(key=lambda r: (r["p"], -float(r.get("c") or 0)))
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
    fit = fit_rows(cards)
    return {
        "success": True,
        "cards": len(cards),
        "with_range": len(with_range),
        "with_refs": len([c for c in cards if len(c.get("references") or []) >= 3]),
        "avg_completeness": round(sum(c["completeness"] for c in cards) / len(cards), 2) if cards else 0.0,
        "by_source": by_source,
        "burn_rows": burn["rows"],
        "burn_bytes": burn["bytes"],
        "fit_rows": fit["rows"],
        "fit_bytes": fit["bytes"],
        "budget": fit["budget"],
        "path": library_path(),
    }


# ---- 紧凑二进制：板子上那张表 ---------------------------------------------
# 为什么不用 JSON：一条记录在 JSON 里 ~120 字节，二进制里 ~12 字节——差十倍，
# 板子只剩几十 KB 空间时，这个差别决定能装 500 条还是 5000 条。

MAGIC = b"MHF1"
ROW_FIXED = 12          # 粗估：产品增量 + CVSS + flags + 两个版本 + CVE 年/编号
_MARGIN_BYTES = 16384   # 给内核留的余量：别把最后 16 KB 也塞满


def _varint(value: int) -> bytes:
    out = bytearray()
    value = int(value) & 0xFFFFFFFF
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _pack_version(text: str) -> bytes:
    """版本 → 3 个 varint。预发布标记折进 major 的最低位（beta 排在同号正式版前）。"""
    key = _vkey(text)
    if key is None:
        return b""
    major, minor, patch, pre, _tail = key
    return _varint((major << 1) | (1 if pre < 0 else 0)) + _varint(minor) + _varint(patch)


def _pack_cve(vuln_id: str) -> bytes:
    match = re.search(r"CVE-(\d{4})-(\d+)", str(vuln_id), re.I)
    if not match:
        return _varint(0) + _varint(0)
    return _varint(int(match.group(1)) - 1999) + _varint(int(match.group(2)))


def pack(rows: List[Dict[str, Any]]) -> bytes:
    """把烧录行编成二进制。行按产品分组（产品索引做差量），同产品内按 CVSS 降序。"""
    products = sorted({r["p"] for r in rows})
    index = {name: i for i, name in enumerate(products)}
    ordered = sorted(rows, key=lambda r: (index[r["p"]], -float(r.get("c") or 0)))

    body = bytearray()
    body += MAGIC
    body += _varint(1)
    body += _varint(len(products))
    for name in products:
        raw = name.encode("utf-8")
        body += _varint(len(raw)) + raw

    last_product = 0
    body += _varint(len(ordered))
    for row in ordered:
        pidx = index[row["p"]]
        body += _varint(pidx - last_product)
        last_product = pidx
        body += bytes([min(100, int(round(float(row.get("c") or 0) * 10)))])
        start = str(row.get("s") or "")
        end = str(row.get("e") or "")
        exclude = row.get("x") or []
        flags = 0
        if row.get("ei"):
            flags |= 1
        if start:
            flags |= 2
        if end:
            flags |= 4
        if exclude:
            flags |= 8
        body += bytes([flags])
        if start:
            body += _pack_version(start)
        if end:
            body += _pack_version(end)
        body += _pack_cve(row.get("v") or "")
        if exclude:
            body += _varint(len(exclude))
            for item in exclude:
                body += _pack_version(item)
    return bytes(body)


def _row_cost(row: Dict[str, Any]) -> int:
    """单行成本（不含产品字典），用于填表时估算。"""
    cost = 2 + 2  # 产品增量 + CVSS + flags
    if str(row.get("s") or ""):
        cost += 3
    if str(row.get("e") or ""):
        cost += 3
    cost += 4  # CVE 年 + 编号（编号可能 2 字节，按 4 算保守）
    cost += len(row.get("x") or []) * 4
    return cost


def board_budget(elf_path: Optional[str] = None) -> Dict[str, Any]:
    """板子还能放多少字节：RAM 总量 − 镜像段占用 − 栈（.bss 里已算）− 余量。

    ESP32-S31 只有 512 KB SRAM，镜像整体加载进 RAM，没有独立的大文件系统，
    所以这张表跟内核抢的是同一块内存。数字从 ELF 实测，不写死估计值。
    """
    import struct

    ram = 0x80000
    path = elf_path or os.path.join("src", "kernel", "fortuna", "build", "esp32s31", "fortuna-s31.elf")
    used = 0
    measured = False
    try:
        data = open(path, "rb").read()
        shoff, = struct.unpack_from("<I", data, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
        for i in range(shnum):
            off = shoff + i * shentsize
            _name, _typ, flags, _addr, _offset, size = struct.unpack_from("<IIIIII", data, off)
            if flags & 0x2:          # SHF_ALLOC：真占 RAM 的段（含 NOBITS 的 bss/栈）
                used += size
        measured = True
    except Exception:  # noqa: BLE001
        used = 0
    if not measured:
        # 量不到镜像就按上次实测的占用报，并明说是估计
        used = 443_966
    free = ram - used
    budget = max(0, free - _MARGIN_BYTES)
    return {
        "ram": ram,
        "used": used,
        "free": free,
        "margin": _MARGIN_BYTES,
        "budget": budget,
        "measured": measured,
        "elf": path,
    }


def _fit_picked(cards: List[Dict[str, Any]], limit: int) -> Tuple[List[Dict[str, Any]], Dict[str, int], int, int]:
    """按 CVSS 从高到低往预算里塞，塞不下的跳过继续试小的（不是简单截前 N 条）。

    返回 (选中行, 产品索引, 用掉字节, 候选总数)。fit_rows 只报数，
    write_outputs 要落盘，两边必须用同一份选中结果，否则写的和报的对不上。
    """
    rows: List[Dict[str, Any]] = []
    for card in cards:
        rows.extend(rows_of(card))
    rows.sort(key=lambda r: (-float(r.get("c") or 0), r["p"], r["v"]))
    picked: List[Dict[str, Any]] = []
    products: Dict[str, int] = {}
    used = len(MAGIC) + 2
    for row in rows:
        if row["p"] in products:
            # 产品名已经进过表，只花行本身的钱
            pass
        cost = _row_cost(row)
        if row["p"] not in products:
            cost += len(row["p"].encode("utf-8")) + 1
        if used + cost > limit:
            continue
        if row["p"] not in products:
            products[row["p"]] = len(products)
        used += cost
        picked.append(row)
    return picked, products, used, len(rows)


def fit_rows(cards: List[Dict[str, Any]], budget: Optional[int] = None) -> Dict[str, Any]:
    """在预算内能装多少条：按 CVSS 从高到低填，装不下就停，并报截掉多少。

    为什么按 CVSS 而不是按完整度：板子上的用途是"先看哪个"，高分漏洞即使
    版本区间不全，也值得先站住一个位置；完整度用来在同分时排序。
    """
    cap = board_budget()
    limit = int(budget if budget is not None else cap["budget"])
    picked, products, _used, available = _fit_picked(cards, limit)
    blob = pack(picked)
    return {
        "rows": len(picked),
        "available": available,
        "bytes": len(blob),
        "budget": limit,
        "cut": max(0, available - len(picked)),
        "products": len(products),
        "capacity": cap,
    }


def write_outputs(cards: List[Dict[str, Any]], out_dir: Optional[str] = None) -> Dict[str, Any]:
    """落盘：语料 jsonl + 烧录用紧凑表（JSON 与二进制两份，附体积与容量判断）。"""
    target = out_dir or corpus_dir()
    os.makedirs(target, exist_ok=True)
    corpus_path = os.path.join(target, "fingerprint_corpus.jsonl")
    with open(corpus_path, "w", encoding="utf-8") as handle:
        for card in cards:
            handle.write(json.dumps(card, ensure_ascii=False) + "\n")
    burn = burn_table(cards)
    fit = fit_rows(cards)
    picked, _products, _used, _available = _fit_picked(cards, fit["budget"])
    # burn.json 只放真正会烧进板子的那批：全量那种写法容易被当成"装得下"，
    # 后面改版式时还会拿错基数量体积。全量留在 fingerprint_corpus.jsonl 里。
    burn_path = os.path.join(target, "fingerprint_burn.json")
    with open(burn_path, "w", encoding="utf-8") as handle:
        json.dump({"v": 1, "rows": picked}, handle, ensure_ascii=False, separators=(",", ":"))
    blob = pack(picked)
    bin_path = os.path.join(target, "fingerprint_burn.bin")
    with open(bin_path, "wb") as handle:
        handle.write(blob)
    meta = {
        "built_at": int(time.time()),
        "rows": fit["rows"],
        "available": fit["available"],
        "cut": fit["cut"],
        "products": fit["products"],
        "bytes": len(blob),
        "budget": fit["budget"],
        "capacity": fit["capacity"],
        "format": "MHF1",
        "source": library_path(),
    }
    meta_path = os.path.join(target, "fingerprint_burn.meta.json")
    with open(meta_path, "w", encoding="utf-8") as handle:
        json.dump(meta, handle, ensure_ascii=False, indent=2)
    return {
        "success": True,
        "corpus_path": corpus_path,
        "corpus_rows": len(cards),
        "burn_path": burn_path,
        "burn_rows": len(picked),
        "burn_candidates": burn["rows"],
        "burn_bytes": burn["bytes"],
        "bin_path": bin_path,
        "bin_bytes": len(blob),
        "fit": {
            "rows": fit["rows"], "available": fit["available"], "cut": fit["cut"],
            "budget": fit["budget"], "products": fit["products"],
            "capacity": fit["capacity"],
        },
        "meta_path": meta_path,
        "built_at": int(time.time()),
    }


