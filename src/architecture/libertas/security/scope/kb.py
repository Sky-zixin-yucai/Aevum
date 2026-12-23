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


def version_match(version: str, item: Dict[str, Any],
                  product_name: str = "") -> Tuple[float, str]:
    """这条记录和手上这个版本对得上多少。返回 (0|0.5|1.0, 说明)。

    判断顺序，按证据可信度从高到低：
    - 官方 CPE 区间：先只挑「这条记录里跟当前产品同名」的那几组区间来判断。
      别把别家产品的区间套到这个产品身上——按关键词检索出来的记录，
      描述里提到的版本很可能属于另一个组件（nginx 的搜索就捞到一堆
      「< 6.1.1.0」的别家记录，套上去就把 1.18.0 全判成受影响）；
    - 记录里没有官方区间时，才退回描述解析出来的区间；
    - 受影响产品字符串里带着这个版本号 → 1.0；标题/描述里出现完整版本号 → 1.0；
    - 都不成立就 0.5，并写明这半格是怎么来的。
    """
    from . import corpus

    tokens = _version_tokens(version)
    if not tokens:
        return 0.0, "版本未知，只核到产品"

    name = str(product_name or "").strip().lower()
    cpe_ranges = [e for e in (item.get("affected_ranges") or []) if isinstance(e, dict)]
    mine = []
    if name:
        # 必须产品同名：CPE 里的 nginx_ingress_controller 是另一件东西，
        # 用子串匹配就会把「< 2.3.3」套到 nginx 1.18.0 身上，凭空判成受影响。
        mine = [e for e in cpe_ranges
                if str(e.get("product") or "").strip().lower() == name]
    judged = False
    for entry in mine:
        rng = {
            "start": entry.get("start") or entry.get("exact") or "",
            "end": entry.get("end") or entry.get("exact") or "",
            "start_inclusive": bool(entry.get("start_incl", True)),
            "end_inclusive": bool(entry.get("end_incl", True)),
            "exclude": [],
            "usable": True,
            "range_from": "cpe",
        }
        inside = corpus.in_range(version, rng)
        if inside is True:
            return 1.0, f"官方区间 {corpus.describe_range(rng)} 内含 {version}"
        if inside is False:
            judged = True
    if judged:
        return 0.0, f"官方区间不含 {version}（版本这一格不记命中）"
    if cpe_ranges and name and not mine:
        # 有官方区间，但没有一条属于这个产品：描述里的版本跟这个产品无关，
        # 不能拿它判命中，也不能判否定。
        return 0.5, "这条的官方区间属于别的产品，版本对不上号"

    rng = corpus.parse_range(item.get("description") or "")
    known_products = [str(p).lower() for p in (item.get("affected_products") or [])]
    product_known = any(name and name in p for p in known_products) if name else True
    if rng and not product_known:
        # 描述里那点版本信息只属于被提到的某个组件，没证据说明就是这个产品
        return 0.5, "只有描述里的区间，产品对不上号（不据此记命中）"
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


def belongs_to(item: Dict[str, Any], product: str) -> bool:
    """这条记录是不是真属于这个产品，而不只是在描述里被提到。

    按关键词检索会把「某文章提到 nginx」的记录一并捞上来；拿它们算命中，
    精度就废了（实测 537 条 nginx 命中里只有 35 条真属于 nginx）。
    这里的口径：官方 CPE 里有同名产品，或受影响产品字符串里写着这个名字。
    """
    name = str(product or "").strip().lower()
    if not name:
        return False
    for entry in (item.get("affected_ranges") or []):
        if not isinstance(entry, dict):
            continue
        if str(entry.get("product") or "").strip().lower() == name:
            return True
    for raw in (item.get("affected_products") or []):
        text = str(raw).strip().lower()
        if not text:
            continue
        # affected_products 里是 "vendor product" 拼起来的，按词比
        if text == name or text.split(" ")[-1] == name or f" {name}" in text:
            return True
    return False


def query(product: str, version: str = "", limit: int = 50,
          use_cache: bool = True) -> Dict[str, Any]:
    """按产品（可带版本）查知识库，返回可直接给排序层用的摘要。

    结论只用「真属于这个产品」的记录来下；只在描述里提到的另外记账，
    免得把别人的漏洞算成这个产品的命中。
    """
    keyword = str(product or "").strip().lower()
    if not keyword:
        return {"success": False, "error": "product 不能为空"}

    key = (keyword, str(version or ""), int(limit))
    now = time.time()
    if use_cache:
        with _LOCK:
            hit = _CACHE.get(key)
            if hit and (now - hit[0]) < _CACHE_TTL:
                payload = dict(hit[1])
                payload["cached"] = True
                return payload

    started = time.time()
    # 多取一批再筛：只取 limit 条的话，按 CVSS 排在前面的往往是"提到过这个名字"
    # 的别的产品漏洞，真正属于这个产品的记录反而被挤在外面。
    fetch_limit = max(int(limit) * 4, 200)
    try:
        result = _manager().intel(action="search", keyword=keyword,
                                  limit=fetch_limit, sort="cvss")
    except Exception as exc:  # noqa: BLE001
        return {"success": False, "product": keyword,
                "error": f"{type(exc).__name__}: {exc}"}

    items: List[Dict[str, Any]] = list(result.get("items") or [])
    # 只在描述里提到这个产品的，单独放一边：它们还当参考资料，但不参与判定
    strict = [it for it in items if belongs_to(it, keyword)]
    loose = [it for it in items if it not in strict]
    total_all = int(result.get("total") or len(items))
    best_cvss = 0.0
    best_match = 0.0
    notes: List[str] = []
    scored: List[Dict[str, Any]] = []
    hits = misses = unknowns = 0
    miss_note = ""
    for item in strict:
        score, why = version_match(version, item, keyword)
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
    elif strict and version and misses and not unknowns:
        best_match = 0.0
        notes = [f"库里 {misses} 条写了受影响区间，都不含 {version}"]
    elif strict and version and misses and unknowns:
        best_match = 0.5
        notes = [f"库里 {misses} 条区间不含 {version}，另有 {unknowns} 条没写区间"]
    elif strict and version:
        best_match = 0.5
        notes = [f"库里 {unknowns or len(strict)} 条都没写版本区间，只核到产品"]
    elif strict:
        best_match = 0.5
    if not notes and strict and not version:
        notes = ["没拿到版本，只核到产品"]
    if not strict:
        notes = [f"库里没有属于 {keyword} 的受影响记录，只有 {len(loose)} 条提到它的其它漏洞"]
    scored.sort(key=lambda x: (-float(x["cvss"]), -float(x["ver_match"])))

    payload: Dict[str, Any] = {
        "success": True,
        "product": keyword,
        "version": str(version or ""),
        "total": total_all,
        "belongs": len(strict),
        "mentions_only": len(loose),
        "returned": len(strict),
        "in_kb": bool(strict),
        "best_cvss": round(best_cvss, 1),
        "ver_match": best_match,
        "ver_note": (notes[0] if notes else ""),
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
