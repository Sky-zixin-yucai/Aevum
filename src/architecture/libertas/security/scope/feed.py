"""信息流的源接口：瞄准镜出的东西，整理成排序层能吃的行。

排序层（板子/board_guard）只要五个数，不关心它们是怎么来的：
    vuln_hits  best_cvss  ver_match  exposure  hist_fp

所以这里就干一件事——把「一次瞄准 + 它的指纹核查结论」压成这一行，
外加人看得懂的 evidence。同一个目标多次瞄准只按最新一次算，不做累加，
否则同一个高 CVSS 会在队列里被加几次权重，排出来的顺序是假的。

行写成 jsonl，一行一个目标，排序层按文件读即可；源清单一起给出来，
让人知道这一行背后是几个源、同步到哪一步。
"""

from __future__ import annotations

import json
import os
import time
from typing import Any, Dict, List, Optional

FIELDS = ("vuln_hits", "best_cvss", "ver_match", "exposure", "hist_fp")


def candidate_from_aim(aim_result: Dict[str, Any],
                       fingerprints: Optional[List[Dict[str, Any]]] = None) -> Dict[str, Any]:
    """一次瞄准 = 一条候选行。指纹里所有命中按产品去重后合并。"""
    from . import verify as verify_mod

    aim_result = aim_result or {}
    prints = fingerprints if fingerprints is not None else (verify_mod.verify_aim(aim_result).get("fingerprints") or [])
    target = str(aim_result.get("target") or aim_result.get("asset") or "").strip()

    seen_cve = set()
    hits = 0
    best_cvss = 0.0
    best_ver = 0.0
    top: List[Dict[str, Any]] = []
    for item in prints:
        kb_block = item.get("kb") or {}
        if not kb_block.get("in_kb"):
            continue
        for row in kb_block.get("top") or []:
            vid = str(row.get("vuln_id") or "")
            if not vid or vid in seen_cve:
                continue
            seen_cve.add(vid)
            top.append({
                "vuln_id": vid,
                "cvss": float(row.get("cvss") or 0),
                "severity": row.get("severity") or "",
                "product": item.get("product"),
                "version": item.get("version") or "",
                "ver_match": float(row.get("ver_match") or 0),
            })
        # 命中条数按「产品级 total」算：一个产品被库里记了 30 条，也是指向同一个组件版本
        hits += int(kb_block.get("total") or 0)
        best_cvss = max(best_cvss, float(kb_block.get("best_cvss") or 0))
        best_ver = max(best_ver, float(kb_block.get("ver_match") or 0))

    top.sort(key=lambda x: (-x["cvss"], -x["ver_match"]))
    row: Dict[str, Any] = {
        "id": target or f"aim-{int(time.time())}",
        "asset": target,
        "vuln_hits": hits,
        "best_cvss": round(best_cvss, 1),
        "ver_match": round(best_ver, 2),
        "exposure": verify_mod.exposure_from_aim(aim_result),
        # hist_fp 要等「人处理过这个目标几次、几次是误报」的账本，现在还没有账本，
        # 老老实实给 0，不给假的小数。
        "hist_fp": 0.0,
        "evidence": {
            "fingerprints": [
                {"product": p.get("product"), "version": p.get("version"),
                 "source": p.get("source"), "in_kb": (p.get("kb") or {}).get("in_kb")}
                for p in prints
            ],
            "top": top[:5],
            "counts": aim_result.get("counts") or {},
            "checked_at": int(time.time()),
            "from": "aim",
        },
    }
    return row


def to_jsonl(rows: List[Dict[str, Any]]) -> str:
    return "\n".join(json.dumps(r, ensure_ascii=False) for r in rows)


def append_jsonl(path: str, rows: List[Dict[str, Any]]) -> Dict[str, Any]:
    """追加写候选行。同一个 id 以最新一次为准（读的时候按 id 去重，写入不回头改文件）。"""
    if not rows:
        return {"success": False, "error": "没有可写的行"}
    directory = os.path.dirname(os.path.abspath(path))
    os.makedirs(directory, exist_ok=True)
    with open(path, "a", encoding="utf-8") as handle:
        for row in rows:
            handle.write(json.dumps(row, ensure_ascii=False) + "\n")
    return {"success": True, "path": os.path.abspath(path), "written": len(rows)}


def dedupe(rows: List[Dict[str, Any]]) -> List[Dict[str, Any]]:
    """按 id 去重，后出现的覆盖先出现的——同一目标瞄准两次就用新的那次。"""
    latest: Dict[str, Dict[str, Any]] = {}
    order: List[str] = []
    for row in rows:
        key = str(row.get("id") or row.get("asset") or "")
        if not key:
            continue
        if key not in latest:
            order.append(key)
        latest[key] = row
    return [latest[k] for k in order]
