"""把「瞄准镜的一次结果」核成「一组带知识库依据的指纹结论」。

这是联动的那一层，只做三件事：
1. 从 aim 结果里提指纹（确定性，认不出就不说话）；
2. 每条指纹去知识库问一句：这个产品有多少条、版本对不对得上；
3. 汇总成一份能直接交给排序层的候选行（feed.to_candidate）。

不写库、不发请求、不判断"有没有漏洞"——命中与否由确定性匹配说了算。
"""

from __future__ import annotations

from typing import Any, Dict, List, Optional

from . import fingerprint as fp_mod
from . import kb


def verify_one(product: str, version: str = "", evidence: str = "",
               source: str = "manual", limit: int = 50) -> Dict[str, Any]:
    """核一条指纹。返回指纹本身 + 知识库结论。"""
    fp = fp_mod.manual(product, version, evidence) if source == "manual" else fp_mod.Fingerprint(
        fp_mod.normalize_product(product) or product, version, source, evidence)
    if fp is None:
        return {"success": False, "error": "产品名认不出来"}
    result = kb.query(fp.product, fp.version, limit=limit)
    payload = fp.to_dict()
    payload["kb"] = _kb_block(result)
    payload["success"] = True
    return payload


def _kb_block(result: Dict[str, Any]) -> Dict[str, Any]:
    """把 kb.query 的结果收成卡片要用的那一小块。

    条数分两种：belongs 是真属于这个产品的，mentions_only 只是提到它。
    两处调用都要这一份，复制粘贴迟早走岔，所以抽出来。
    """
    return {
        "success": bool(result.get("success")),
        "in_kb": bool(result.get("in_kb")),
        "total": int(result.get("total") or 0),
        "belongs": int(result.get("belongs") or 0),
        "mentions_only": int(result.get("mentions_only") or 0),
        "best_cvss": float(result.get("best_cvss") or 0),
        "ver_match": float(result.get("ver_match") or 0),
        "ver_note": result.get("ver_note") or result.get("error") or "",
        "top": result.get("top") or [],
        "cached": bool(result.get("cached")),
    }


def verify_aim(aim_result: Dict[str, Any], top_n: int = 40) -> Dict[str, Any]:
    """核一份 aim 结果里的全部指纹。

    top_n 一次给到 40：页面要让人自己翻，只递前 3 条等于替人做了剪裁。
    同时给每个组件落一份本地整理件（Markdown），页面可以直接打开看原文。
    """
    prints = fp_mod.extract(aim_result or {})
    checked: List[Dict[str, Any]] = []
    for fp in prints:
        result = kb.query(fp.product, fp.version, top_n=top_n)
        item = fp.to_dict()
        item["kb"] = _kb_block(result)
        rows = item["kb"].get("top") or []
        try:
            from . import dossier

            item["dossier"] = dossier.write(
                fp.product, fp.version, rows,
                {"note": item["kb"].get("ver_note") or ""},
            )
        except Exception as exc:  # noqa: BLE001
            item["dossier"] = {"error": f"{type(exc).__name__}: {exc}"}
        checked.append(item)

    in_kb = [c for c in checked if c["kb"]["in_kb"]]
    best = max([c["kb"]["best_cvss"] for c in checked], default=0.0)
    return {
        "success": True,
        "fingerprints": checked,
        "summary": {
            "fingerprints": len(checked),
            "in_kb": len(in_kb),
            "best_cvss": round(float(best), 1),
            "with_version": sum(1 for c in checked if c.get("version")),
        },
    }


def exposure_from_aim(aim_result: Dict[str, Any]) -> float:
    """暴露程度：拿检查结论里的问题密度折算，0–1。

    只有"有人能连到这个面"才谈得上暴露，所以按 high/medium 条数计：
    一条 high 就是 0.35，两条就过半，再多封顶。这个数是给人排序用的近似，
    不是风险评分，别当结论引。
    """
    counts = (aim_result or {}).get("counts") or {}
    if not counts:
        findings = (aim_result or {}).get("findings") or []
        counts = {level: sum(1 for f in findings if f.get("level") == level)
                  for level in ("high", "medium", "low")}
    score = (float(counts.get("high") or 0) * 0.35
             + float(counts.get("medium") or 0) * 0.20
             + float(counts.get("low") or 0) * 0.05)
    return round(min(1.0, score), 2)


def annotate_aim(aim_result: Dict[str, Any]) -> Dict[str, Any]:
    """给 aim 的结果补上 scope 块：指纹核查 + 一条候选行 + 源清单。

    任何一步出错都不许把瞄准本身弄挂：指纹核不上就只报指纹，源清单读不到就空着。
    """
    out: Dict[str, Any] = {"success": True, "fingerprints": [], "summary": {}, "candidate": None}
    try:
        verified = verify_aim(aim_result)
        out.update(verified)
    except Exception as exc:  # noqa: BLE001
        out["error"] = f"指纹核查失败: {type(exc).__name__}: {exc}"
    try:
        from . import feed

        out["candidate"] = feed.candidate_from_aim(aim_result, out.get("fingerprints") or [])
    except Exception as exc:  # noqa: BLE001
        out["candidate_error"] = f"{type(exc).__name__}: {exc}"
    try:
        out["sources"] = kb.sources()
    except Exception as exc:  # noqa: BLE001
        out["sources"] = {"success": False, "error": str(exc)}
    return out
