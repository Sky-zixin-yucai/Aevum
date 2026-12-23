"""知识库核对：拿指纹去问 feed_sync，回答「这条指纹在库里有多少条、版本对不对得上」。

分工写死在这里：
- 知识库只提供情报（有哪些 CVE、CVSS 多少、影响什么产品）。
- 「这台机器到底是不是那个版本」由指纹层回答，知识库不参与。
- 版本对不对得上，只看库里记录自己写的受影响产品/描述，不做区间推断——
  NVD 的 affected_products 大多只有产品名没有版本区间，硬推会造出假命中。
  所以这里宁可给 0.5（产品对上、版本无从判断）也不猜成 1.0。
"""

from __future__ import annotations

import re
import threading
import time
from typing import Any, Dict, List, Optional, Tuple

_CACHE_TTL = 60.0                # 秒：同一产品一分钟内不重复问库
_CACHE: Dict[Tuple[str, int], Tuple[float, Dict[str, Any]]] = {}
_LOCK = threading.Lock()


def _manager():
    from libertas.security.feed_sync import get_feed_sync_manager

    return get_feed_sync_manager()


def _version_tokens(version: str) -> List[str]:
    """版本号能拿出来比的几种写法：整串、major.minor。"""
    text = str(version or "").strip().lower()
    if not text:
        return []
    out = [text]
    match = re.match(r"^(\d+)\.(\d+)", text)
    if match:
        out.append(f"{match.group(1)}.{match.group(2)}")
    return list(dict.fromkeys(out))


def version_match(version: str, item: Dict[str, Any]) -> Tuple[float, str]:
    """这条记录和手上这个版本对得上多少。返回 (0|0.5|1.0, 说明)。

    三类硬证据，按可信度从高到低：
    - 描述里写了明确的版本区间（corpus 解析出的，有上界才算），本机版本落在里面 → 1.0；
      落在外面 → 0.0，并写明区间——这一格最重要，它能把"产品对了但版本早修好了"的假命中挡掉；
    - 受影响产品字符串里带着这个版本号 → 1.0；
    - 标题/描述里出现完整版本号 → 1.0。
    都没有就 0.5，写明「库里这条没写版本区间」，让人知道这半格是怎么来的。
    """
    from . import corpus

    tokens = _version_tokens(version)
    if not tokens:
        return 0.0, "版本未知，只核到产品"

    rng = corpus.parse_range(item.get("description") or "")
    inside = corpus.in_range(version, rng)
    if inside is True:
        return 1.0, f"描述区间 {corpus.describe_range(rng)} 内含 {version}"
    if inside is False:
        return 0.0, f"描述区间 {corpus.describe_range(rng)} 不含 {version}（版本这一格不记命中）"

    products = [str(p).lower() for p in (item.get("affected_products") or [])]
    for product in products:
        for token in tokens:
            if token and token in product:
                return 1.0, f"受影响产品里写着 {token}"
    text = " ".join(str(item.get(k) or "") for k in ("title", "description")).lower()
    for token in tokens:
        if token and re.search(r"(?<![\d.])" + re.escape(token) + r"(?![\d.])", text):
            return 1.0, f"描述里写着 {token}"
    if products:
        return 0.5, "产品对得上，库里这条没写版本区间"
    return 0.5, "产品对得上（受影响产品字段为空）"


def query(product: str, version: str = "", limit: int = 50,
          use_cache: bool = True) -> Dict[str, Any]:
    """按产品（可带版本）查知识库，返回可直接给排序层用的摘要。"""
    keyword = str(product or "").strip().lower()
    if not keyword:
        return {"success": False, "error": "product 不能为空"}

    key = (keyword, int(limit))
    now = time.time()
    if use_cache:
        with _LOCK:
            hit = _CACHE.get(key)
            if hit and (now - hit[0]) < _CACHE_TTL:
                payload = dict(hit[1])
                payload["cached"] = True
                return payload

    started = time.time()
    try:
        result = _manager().intel(action="search", keyword=keyword,
                                  limit=int(limit), sort="cvss")
    except Exception as exc:  # noqa: BLE001
        return {"success": False, "product": keyword,
                "error": f"{type(exc).__name__}: {exc}"}

    items: List[Dict[str, Any]] = list(result.get("items") or [])
    best_cvss = 0.0
    best_match = 0.0
    notes: List[str] = []
    scored: List[Dict[str, Any]] = []
    hits = misses = unknowns = 0
    miss_note = ""
    for item in items:
        score, why = version_match(version, item)
        cvss = float(item.get("cvss_score") or 0)
        best_cvss = max(best_cvss, cvss)
        if score >= 1.0:
            hits += 1
            if not notes:
                notes = [why]
        elif score <= 0.0 and version:
            misses += 1
            miss_note = miss_note or why
        else:
            unknowns += 1
        scored.append({
            "vuln_id": item.get("vuln_id") or item.get("local_id") or "",
            "title": (item.get("title") or "")[:120],
            "cvss": cvss,
            "severity": item.get("severity") or "",
            "published": str(item.get("published_date") or "")[:10],
            "ver_match": score,
            "ver_note": why,
        })
    # 版本这一格怎么汇总：有一条对得上就算对得上；全都写明不含才敢判 0；
    # 剩下「有区间不含、也有记录没写区间」的情况，只能给 0.5 并把两种都说清楚。
    if hits:
        best_match = 1.0
    elif items and version and misses and not unknowns:
        best_match = 0.0
        notes = [f"库里 {misses} 条写了受影响区间，都不含 {version}"]
    elif items and version and misses and unknowns:
        best_match = 0.5
        notes = [f"库里 {misses} 条区间不含 {version}，另有 {unknowns} 条没写区间"]
    elif items and version:
        best_match = 0.5
        notes = [f"库里 {unknowns or len(items)} 条都没写版本区间，只核到产品"]
    elif items:
        best_match = 0.5
    if not notes and items and not version:
        notes = ["没拿到版本，只核到产品"]
    scored.sort(key=lambda x: (-float(x["cvss"]), -float(x["ver_match"])))

    payload: Dict[str, Any] = {
        "success": True,
        "product": keyword,
        "version": str(version or ""),
        "total": int(result.get("total") or len(items)),
        "returned": len(items),
        "in_kb": bool(items),
        "best_cvss": round(best_cvss, 1),
        "ver_match": best_match,
        "ver_note": (notes[0] if notes else ("库里没有这个产品的记录" if not items else "")),
        "top": scored[:5],
        "elapsed": round(time.time() - started, 2),
    }
    with _LOCK:
        _CACHE[key] = (now, dict(payload))
    return payload


def sources() -> Dict[str, Any]:
    """信息流的源清单：这部分直接沿用知识库的注册表，不另建一份。

    瞄准镜需要知道「我这次判断背后有哪些源、各自同步到哪」——同一条结论，
    背后是四个源还是一条手工直查，分量是不一样的。
    """
    try:
        feeds = _manager().list_feeds()
        stats = _manager().intel(action="stats").get("stats") or {}
    except Exception as exc:  # noqa: BLE001
        return {"success": False, "error": f"{type(exc).__name__}: {exc}"}
    return {
        "success": True,
        "library": {
            "total": stats.get("total") or 0,
            "critical": stats.get("critical") or 0,
            "by_source": stats.get("by_source") or {},
        },
        "sources": [
            {
                "id": f.get("source_id") or f.get("id"),
                "name": f.get("name"),
                "enabled": bool(f.get("enabled")),
                "url": f.get("url") or "",
                "last_sync": f.get("last_sync") or 0,
                "count": f.get("last_sync_count") or f.get("count") or 0,
            }
            for f in feeds
        ],
    }


def clear_cache() -> None:
    with _LOCK:
        _CACHE.clear()
