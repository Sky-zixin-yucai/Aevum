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


# 产品索引：把「这个产品有哪些记录」从"按 CVSS 搜前 200 条再筛"改成直接取。
# 旧做法在 weblogic 上直接判错：库里 181 条属于它，但那 200 条窗口被 9.8 分记录占满，
# 真值那条根本不在窗口里，于是结论变成"181 条区间都不含这个版本"——假阴性，且看起来很正常。
_INDEX: Dict[str, Any] = {"stamp": None, "by_token": {}}
_INDEX_LOCK = threading.Lock()


def _library_stamp(mgr) -> Tuple[int, float]:
    try:
        total = len(getattr(mgr, "_vulnerabilities", {}) or {})
        newest = 0.0
        for v in list(getattr(mgr, "_vulnerabilities", {}).values())[:5000]:
            newest = max(newest, float(getattr(v, "last_updated", 0) or 0))
        return total, newest
    except Exception:  # noqa: BLE001
        return 0, 0.0


def _index():
    """按产品词建索引：token → 记录列表。库变了（条数/更新时间变）就重建。"""
    mgr = _manager()
    stamp = _library_stamp(mgr)
    with _INDEX_LOCK:
        if _INDEX["stamp"] == stamp and _INDEX["by_token"]:
            return _INDEX["by_token"]
        by_token: Dict[str, List[Dict[str, Any]]] = {}
        for vuln in list(getattr(mgr, "_vulnerabilities", {}).values()):
            try:
                d = vuln.to_dict()
            except Exception:  # noqa: BLE001
                continue
            tokens = set()
            for rng in d.get("affected_ranges") or []:
                tokens.update(_name_tokens(str(rng.get("product") or "")))
            for prod in d.get("affected_products") or []:
                tokens.update(_name_tokens(str(prod)))
            for token in tokens:
                by_token.setdefault(token, []).append(d)
        _INDEX["stamp"] = stamp
        _INDEX["by_token"] = by_token
        return by_token


def _cve_link(item: Dict[str, Any]) -> str:
    """给人点的那一个链接：优先官方编号页，其次记录里自带的参考。"""
    vid = str(item.get("vuln_id") or "").strip().upper()
    if vid.startswith("CVE-"):
        return f"https://nvd.nist.gov/vuln/detail/{vid}"
    refs = item.get("references") or []
    for ref in refs:
        if isinstance(ref, str) and ref.startswith("http"):
            return ref
        if isinstance(ref, dict) and str(ref.get("url") or "").startswith("http"):
            return str(ref["url"])
    return ""


def candidates_for(product: str) -> List[Dict[str, Any]]:
    """这个产品的候选记录（已按产品词命中，不按 CVSS 截断）。"""
    tokens = _name_tokens(product)
    if not tokens:
        return []
    index = _index()
    picked: Dict[str, Dict[str, Any]] = {}
    for token in tokens:
        for d in index.get(token, []) or []:
            key = str(d.get("vuln_id") or d.get("local_id") or id(d))
            picked[key] = d
    return list(picked.values())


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


_GENERIC_WORDS = {
    "server", "manager", "framework", "application", "http", "web", "core",
    "enterprise", "platform", "service", "services", "software", "tool", "suite",
}

# 这些词缀跟在产品名后面时，指的是"另一个项目"，不是本体。
# `nginx_ui` 是管理面板、`nginx_proxy_manager` 是 jc21 的转发面板、
# `ingress_nginx` 是 k8s 控制器——它们的 2.x 不是 nginx 的 2.x。
# 不拦的话，nginx 1.27.5 会被判进 "< 2.3.3" 的区间，前九名全是别人的洞。
_DERIVED_SUFFIX = {
    "ui", "proxy", "ingress", "dashboard", "exporter", "operator",
    "helm", "chart", "plugin", "theme", "addon", "widget", "panel",
}


def _name_tokens(name: str) -> List[str]:
    """产品名切成有意义的小词：CPE 写法 weblogic_server 与口语 weblogic 要能对上。"""
    text = re.sub(r"[_\-]+", " ", str(name or "").strip().lower())
    return [t for t in re.split(r"\s+", text) if t and t not in _GENERIC_WORDS]


def same_product(cpe_name: str, product: str) -> bool:
    """CPE 里的产品名和瞄准镜认出来的产品名是不是同一件东西。

    实测两种写法天天打架：库是 `weblogic_server` / `exchange_server` / `glpi`，
    瞄准镜给的是 `weblogic` / `exchange`。按字符串相等去比，真机就会被判成
    "库里没有这个产品"——错得还很像正常结论，最难发现。
    口径：去掉通用词后，两边词集合有交集即认；单边为空则不认。
    """
    left = _name_tokens(cpe_name)
    right = _name_tokens(product)
    if not left or not right:
        return False
    if left == right:
        return True
    # 谁比谁多出来的词，全是"派生项目"词缀就不认：nginx_ui ≠ nginx。
    if set(right) <= set(left) and (set(left) - set(right)) & _DERIVED_SUFFIX:
        return False
    if set(left) <= set(right) and (set(right) - set(left)) & _DERIVED_SUFFIX:
        return False
    return bool(set(left) & set(right))


def subject_mention(product: str, name: str) -> bool:
    """这条记录说的到底是不是这个产品（按原始写法看，不按切词看）。

    `jruby-openssl` / `openssl-feedstock` / `rust-openssl` 都"包含" openssl，
    但它们不是 openssl 本体。切词之后 openssl 是独立词，same_product 会放行，
    于是描述里别人的区间就把 openssl 4.0.4 判成受影响——误报。
    这里只认"前后没有被连字符黏住"的出现。下划线是 CPE 的正常分隔符
    （`gnu_bash` 就是 bash），不算黏连。
    """
    p = str(product or "").lower()
    n = str(name or "").lower()
    if not n:
        return False
    start = p.find(n)
    while start >= 0:
        before = p[start - 1] if start else ""
        after = p[start + len(n)] if start + len(n) < len(p) else ""
        if before != "-" and after != "-":
            return True
        start = p.find(n, start + 1)
    return False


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
        # 必须同产品：CPE 里的 nginx_ingress_controller 是另一件东西，
        # 用子串匹配就会把「< 2.3.3」套到 nginx 1.18.0 身上，凭空判成受影响。
        mine = [e for e in cpe_ranges
                if same_product(str(e.get("product") or ""), name)]
    judged = False
    open_ended = False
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
        if not entry.get("end") and not entry.get("exact"):
            # 只有下界（≥ 1.1.1）：往上无界，任何更高版本都会"落进去"。
            # 拿它判命中会把 openssl 4.0.4 这种根本不存在的版本判成受影响。
            open_ended = True
            continue
        if entry.get("end") and not corpus._looks_like_version(str(entry.get("end"))):
            # CPE 里偶尔把日期当上界（openssl-feedstock "< 2024-05-20"），不是版本
            open_ended = True
            continue
        inside = corpus.in_range(version, rng)
        if inside is True:
            return 1.0, f"官方区间 {corpus.describe_range(rng)} 内含 {version}"
        if inside is False:
            judged = True
    if open_ended and not judged:
        return 0.5, "官方区间只有下界（往上无界），判不了这个版本在不在里头"
    cpe_miss = judged
    if cpe_ranges and name and not mine:
        # 有官方区间，但没有一条属于这个产品：描述里的版本跟这个产品无关，
        # 不能拿它判命中，也不能判否定。
        return 0.5, "这条的官方区间属于别的产品，版本对不上号"

    rngs = corpus.parse_ranges(item.get("description") or "")
    known_products = [str(p).lower() for p in (item.get("affected_products") or [])]
    product_known = (
        any(name and subject_mention(p, name) for p in known_products) if name else True
    )
    if rngs and not product_known:
        # 描述里那点版本信息只属于被提到的某个组件，没证据说明就是这个产品
        return 0.5, "只有描述里的区间，产品对不上号（不据此记命中）"
    judged_desc = False
    for rng in rngs:
        inside = corpus.in_range(version, rng)
        if inside is True:
            # 官方 CPE 常常只写一段，另一段只在描述里；描述这条是真属于该产品的证据
            note = f"描述区间 {corpus.describe_range(rng)} 内含 {version}"
            if cpe_miss:
                note += "（官方区间没写这一段）"
            return 1.0, note
        if inside is False:
            judged_desc = True
    if cpe_miss or judged_desc:
        spans = "、".join(corpus.describe_range(r) for r in rngs) or "（描述里没有区间）"
        return 0.0, f"官方区间与描述区间（{spans}）都不含 {version}（版本这一格不记命中）"

    products = [str(p).lower() for p in (item.get("affected_products") or [])]
    for product in products:
        for token in tokens:
            if token and subject_mention(product, token):
                return 1.0, f"受影响产品里写着 {token}"
    text = " ".join(str(item.get(k) or "") for k in ("title", "description")).lower()
    for token in tokens:
        if token and re.search(
            r"(?<![\w.\-])" + re.escape(token) + r"(?![\w.\-])", text
        ):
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
        if same_product(str(entry.get("product") or ""), name):
            return True
    for raw in (item.get("affected_products") or []):
        text = str(raw).strip().lower()
        if not text:
            continue
        # affected_products 里是 "vendor product" 拼起来的，按词比
        if same_product(text.replace(" ", "_"), name):
            return True
    return False


def query(product: str, version: str = "", limit: int = 50,
          use_cache: bool = True, top_n: int = 5) -> Dict[str, Any]:
    """按产品（可带版本）查知识库，返回可直接给排序层用的摘要。

    结论只用「真属于这个产品」的记录来下；只在描述里提到的另外记账，
    免得把别人的漏洞算成这个产品的命中。
    """
    keyword = str(product or "").strip().lower()
    if not keyword:
        return {"success": False, "error": "product 不能为空"}

    key = (keyword, str(version or ""), int(limit), int(top_n))
    now = time.time()
    if use_cache:
        with _LOCK:
            hit = _CACHE.get(key)
            if hit and (now - hit[0]) < _CACHE_TTL:
                payload = dict(hit[1])
                payload["cached"] = True
                return payload

    started = time.time()
    # 直接走产品索引取候选，不再"按 CVSS 搜前 N 条再筛"：
    # 通用检索的分页上限是 200，热门产品的真值记录会被高分记录挤出窗口，
    # 结论就会变成"区间都不含这个版本"——是假阴性，而且很难看出来。
    strict = [d for d in candidates_for(keyword) if belongs_to(d, keyword)]
    loose: List[Dict[str, Any]] = []
    total_all = len(strict)
    if not strict:
        # 索引里没有，才退回全文检索：这时多半只是"提到过这个名字"的记录
        try:
            result = _manager().intel(action="search", keyword=keyword,
                                      limit=max(int(limit) * 4, 200), sort="cvss")
        except Exception as exc:  # noqa: BLE001
            return {"success": False, "product": keyword,
                    "error": f"{type(exc).__name__}: {exc}"}
        items = list(result.get("items") or [])
        loose = [it for it in items if not belongs_to(it, keyword)]
        total_all = int(result.get("total") or len(loose))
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
            # 同样是"命中"，证据强度差一档：官方 CPE 区间 > 描述里抠出来的区间。
            # 不区分的话，131 条 tomcat 全判 1.0，前五名等于随机。
            "evidence": 2 if why.startswith("官方区间") else 1 if why.startswith("描述区间") else 0,
            "kev": bool(item.get("known_exploited")
                        or str(item.get("source") or "").upper().startswith("CISA")),
            "exploit": bool(item.get("exploit_available")),
            # 人能自己翻的那部分：一句摘要、一个官方页、以及本地有没有整理过。
            # 排序只给顺序，不该替人把材料藏起来。
            "summary": str(item.get("description") or item.get("title") or "")[:280],
            "link": _cve_link(item),
            "source": str(item.get("source") or ""),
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
    # 排序口径：先「版本真落在区间里」，再证据强度（官方区间优于描述推断），
    # 再「已知在野利用/有利用代码」，最后才比 CVSS。
    # 只按 CVSS 排会把真正对得上版本的那条压到几十名外——实测 tomcat 8.5.19 上
    # CVE-2017-12617（区间 8.5.0–8.5.23 正含它）排不进前 60，全是 9.8 的空转记录在前面。
    scored.sort(key=lambda x: (-float(x["ver_match"]), -int(x["evidence"]), not x["kev"],
                               not x["exploit"], -float(x["cvss"])))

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
        "top": scored[:max(int(top_n), 1)],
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
