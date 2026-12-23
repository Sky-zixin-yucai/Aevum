"""瞄准镜的接管层接口：/api/scope/*。

三件事，正好对上这条链路的三个环节：
    /api/scope/sources     信息流的源接口——这次判断背后有哪些库、同步到哪
    /api/scope/verify      指纹核查——给产品或一份 aim 结果，回答"库里怎么说"
    /api/scope/candidates  候选行——把一次瞄准压成排序层要的那一行，落 jsonl

只读为主；唯一会写盘的是 candidates，写的是本项目数据目录下的候选文件，
不碰知识库本体，也不碰任何目标。
"""

from __future__ import annotations

import os
from typing import Any, Dict, List

from fastapi import APIRouter, Query, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config import get_data_dir
from libertas.security import scope

router = APIRouter(prefix="/api/scope", tags=["scope"])


def _bad(message: str, status: int = 400, **extra: Any):
    payload: Dict[str, Any] = {"success": False, "error": message}
    payload.update(extra)
    return JSONResponse(payload, status_code=status)


def candidate_path() -> str:
    return os.path.join(get_data_dir(), "scope", "candidates.jsonl")


@router.get("/sources")
def scope_sources():
    """信息流的源清单：知识库的源注册表 + 本地库现状。"""
    return scope.kb.sources()


@router.get("/dossier")
def scope_dossier(product: str = Query(""), version: str = Query("")):
    """读回某个组件的本地整理件（我们生成的 Markdown）。

    只按产品/版本拼文件名读，不接受任意路径——这条路由是给页面点开看的，
    不是文件浏览器。
    """
    name = str(product or "").strip()
    if not name:
        return _bad("需要 product")
    from libertas.security.scope import dossier

    return dossier.read(name, str(version or ""))


@router.post("/verify")
async def scope_verify(request: Request):
    """核一条指纹：{product, version}；或整份 aim：{aim: {...}}。"""
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    aim = payload.get("aim")
    if isinstance(aim, dict):
        return scope.verify_aim(aim)
    product = str(payload.get("product") or "").strip()
    if not product:
        return _bad("需要 product，或直接给 aim 结果")
    return scope.verify_one(
        product,
        str(payload.get("version") or ""),
        str(payload.get("evidence") or ""),
    )


@router.post("/candidates")
async def scope_candidates(request: Request):
    """把一次瞄准写成候选行（排序层的输入）。"""
    try:
        payload = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")
    payload = payload or {}
    aim = payload.get("aim") if isinstance(payload.get("aim"), dict) else payload
    if not isinstance(aim, dict) or not (aim.get("target") or aim.get("asset")):
        return _bad("需要 aim 结果（至少要有 target）")

    rows: List[Dict[str, Any]] = []
    try:
        verified = scope.verify_aim(aim)
        row = scope.feed.candidate_from_aim(aim, verified.get("fingerprints") or [])
        rows.append(row)
    except Exception as exc:  # noqa: BLE001
        return _bad(f"生成候选行失败: {type(exc).__name__}: {exc}", 500)

    path = candidate_path()
    written = scope.feed.append_jsonl(path, rows)
    if not written.get("success"):
        return _bad(written.get("error") or "写候选文件失败", 500)
    return {
        "success": True,
        "path": written["path"],
        "written": written["written"],
        "row": rows[0],
    }


@router.get("/queue")
def scope_queue(limit: int = Query(5, ge=1, le=50),
                ar: Optional[float] = Query(None), ca: Optional[float] = Query(None),
                credits: Optional[float] = Query(None)):
    """已排好的队列：读候选文件，按权重排先后。

    只排先后，不执行；板子状态从查询参数来（页面有就带上，没有就按纯五数排）。
    板子的结算次数只报不用，理由写在 rank.py 里。
    """
    path = candidate_path()
    rows = scope.rank.load_rows(path)
    if not rows:
        return {"success": True, "path": path, "rows": 0, "queue": [], "board": None}
    board = None
    if ar is not None or ca is not None or credits is not None:
        board = {"ar": ar, "ca": ca, "c": credits}
    gain = scope.rank.normalize_gain(board)
    queue = scope.rank.rank(rows, gain)
    return {
        "success": True,
        "path": path,
        "rows": len(rows),
        "board": gain,
        "queue": queue[:limit],
    }


@router.get("/candidates")
def scope_candidates_list(limit: int = Query(50, ge=1, le=500)):
    """回读候选文件（按 id 去重，同一目标取最新一次），排序预览用。"""
    path = candidate_path()
    if not os.path.exists(path):
        return {"success": True, "path": path, "total": 0, "rows": []}
    rows: List[Dict[str, Any]] = []
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            try:
                import json

                rows.append(json.loads(line))
            except Exception:
                continue
    deduped = scope.feed.dedupe(rows)
    return {
        "success": True,
        "path": path,
        "total": len(deduped),
        "rows": deduped[-limit:],
    }


@router.get("/corpus")
def scope_corpus(limit: int = Query(10, ge=0, le=200), product: Optional[str] = Query(None)):
    """指纹语料：把库里记录整理成「产品 + 版本区间 + 出处」的指纹卡。

    只读本地库，不联网。limit=0 只要汇总，页面上那一行「能判几张」就靠它。
    """
    cards = scope.corpus.build()
    if product:
        needle = str(product).lower()
        cards = [c for c in cards
                 if any(needle in (p.get("product") or "").lower() or needle in (p.get("vendor") or "").lower()
                        for p in c.get("products") or [])]
    payload = scope.corpus.summary(cards)
    payload["rows"] = cards[:limit] if limit else []
    payload["requested"] = limit
    return payload


@router.post("/corpus/rebuild")
def scope_corpus_rebuild():
    """把指纹卡落到数据目录：语料 jsonl + 烧录用的紧凑表（附带体积）。"""
    cards = scope.corpus.build()
    out = scope.corpus.write_outputs(cards)
    out["summary"] = scope.corpus.summary(cards)
    return out
