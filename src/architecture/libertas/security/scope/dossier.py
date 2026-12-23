"""本地整理件：把一次核查的候选摊成一个能翻的 Markdown 文件。

为什么要有这个：页面上一行"tomcat 8.5.19，库有 288 条"是不够的，人想知道
到底是哪几条、凭什么排在前头、原文怎么说。链接能点开官方页，但官方页不会
按这台机器的版本给你排好；本地这份会。文件落在数据目录，不碰知识库本体。

文件名只由产品和版本来，重复核同一个目标就覆盖——不堆垃圾文件。
"""

from __future__ import annotations

import os
import re
import time
from typing import Any, Dict, List, Optional

from libertas.foundation.config import get_data_dir


def intel_dir() -> str:
    path = os.path.join(get_data_dir(), "intel")
    os.makedirs(path, exist_ok=True)
    return path


def _safe(text: str) -> str:
    keep = re.sub(r"[^0-9A-Za-z._\-]+", "-", str(text or "").strip())
    return keep.strip("-.")[:60] or "unknown"


def dossier_path(product: str, version: str = "") -> str:
    name = _safe(product) + ("-" + _safe(version) if version else "") + ".md"
    return os.path.join(intel_dir(), name)


def write(product: str, version: str, rows: List[Dict[str, Any]],
          meta: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
    """写一份整理件，返回 {path, name, count}。"""
    meta = meta or {}
    path = dossier_path(product, version)
    stamp = time.strftime("%Y-%m-%d %H:%M:%S")
    lines: List[str] = []
    lines.append(f"# {product} {version}".rstrip())
    lines.append("")
    lines.append(f"- 生成时间：{stamp}")
    if meta.get("note"):
        lines.append(f"- 版本判定：{meta['note']}")
    lines.append(f"- 候选条数：{len(rows)}")
    lines.append("- 排序口径：版本落在区间里 → 证据等级（官方区间优先）→ 已知在野利用 → 区间贴合度"
                 " → 高危（CVSS≥7）优先 → 同档内早发布在前")
    lines.append("")
    lines.append("| # | 编号 | CVSS | 严重度 | 版本 | KEV | 发布 |")
    lines.append("|---|---|---|---|---|---|---|")
    for i, row in enumerate(rows, start=1):
        ver = {1.0: "对上", 0.5: "半格", 0.0: "不含"}.get(float(row.get("ver_match") or 0), "?")
        lines.append(
            f"| {i} | {row.get('vuln_id') or '-'} | {row.get('cvss') or '-'} | "
            f"{row.get('severity') or '-'} | {ver} | {'是' if row.get('kev') else ''} | "
            f"{row.get('published') or '-'} |"
        )
    lines.append("")
    for i, row in enumerate(rows, start=1):
        lines.append(f"## {i}. {row.get('vuln_id') or '-'}")
        lines.append("")
        if row.get("title"):
            lines.append(f"**{row['title']}**")
            lines.append("")
        detail = [
            f"CVSS {row.get('cvss') or '-'}",
            f"严重度 {row.get('severity') or '-'}",
            f"版本判定 {row.get('ver_note') or '-'}",
        ]
        if row.get("kev"):
            detail.append("已知在野利用")
        if row.get("exploit"):
            detail.append("有公开利用")
        lines.append("　｜　".join(detail))
        lines.append("")
        if row.get("summary"):
            lines.append(row["summary"])
            lines.append("")
        if row.get("link"):
            lines.append(f"官方页：{row['link']}")
            lines.append("")
    text = "\n".join(lines)
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(text)
    return {"path": path, "name": os.path.basename(path), "count": len(rows)}


def read(product: str, version: str = "") -> Dict[str, Any]:
    """读回整理件。只认我们自己生成的那个文件名，不接受任意路径。"""
    path = dossier_path(product, version)
    if not os.path.isfile(path):
        return {"success": False, "error": "还没有这份整理件，先核一次", "path": path}
    with open(path, "r", encoding="utf-8") as fh:
        return {"success": True, "path": path, "name": os.path.basename(path), "text": fh.read()}
