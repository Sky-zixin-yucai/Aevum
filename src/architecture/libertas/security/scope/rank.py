#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""排序：把候选行排成一条队列。只说先后，不做执行。

输入是 `scope` 层已经压好的候选行（每个目标一行，五个数 + 证据），
输出是一条排好的队列：哪一条先看、为什么它排在这里。

排序只用五个数，权重是明的、可以对着算：

    分数 = 1.20·(最高CVSS/10) + 0.35·min(命中条数,4)/4
         + 0.45·版本对上程度 + 0.25·暴露程度 − 0.30·历史误报

板子的状态只用来**微调**这个分数，调多少有上限（×0.70–1.20），
因为板子该决定"先看哪个"，不该决定"有没有洞"：

- 谨慎（ca）高时，证据不足的项（版本只核到产品）往后压；
  人越小心，越不该先去追一个没版本依据的高分。
- 唤醒（ar）高时整体略微前推，只是让队列的呼吸跟着它走。
- 结算次数（c）**不参与**：它衡量"奖励有没有落到权重上"，不是"该先看谁"。
  让它参与，排序会变成自我强化——越看过的越靠前， nuove 永远排不到前面。

没有板子状态时不假装有：只按五个数排，并在输出里写明"板子未接入"。

用法：
    python rank.py                              # 排数据目录下的候选文件
    python rank.py --path 某处/candidates.jsonl
    python rank.py --board '{"ar":62,"ca":28,"c":41}'   # 带板子状态
    python rank.py --json                       # 给下游吃
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from typing import Any, Dict, Iterable, List, Optional

FIELDS = ("vuln_hits", "best_cvss", "ver_match", "exposure", "hist_fp")

# 权重：改这里就能改口径，不要散在函数里
W_CVSS = 1.20
W_HITS = 0.35
W_VER = 0.45
W_EXP = 0.25
W_HIST = -0.30

# 档位：到了哪一档，人就知道该不该现在看
TIERS = ((1.45, "先看"), (1.00, "值得看"), (0.55, "有空看"))


def default_path() -> str:
    """候选文件在数据目录下。数据目录由 Libert as 的配置决定，不写死盘符。"""
    env = os.environ.get("LIBERTAS_DATA_DIR", "").strip()
    if env:
        base = env
    else:
        try:
            from libertas.foundation.config import get_data_dir

            base = get_data_dir()
        except Exception:
            base = os.path.join(os.path.expanduser("~"), "LibertasData")
    return os.path.join(base, "scope", "candidates.jsonl")


def load_rows(path: str) -> List[Dict[str, Any]]:
    """读候选行，同一目标以最后一次为准（瞄两次不该在队列里占两个位）。"""
    if not os.path.exists(path):
        return []
    latest: Dict[str, Dict[str, Any]] = {}
    order: List[str] = []
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            try:
                row = json.loads(line)
            except Exception:
                continue
            key = str(row.get("id") or row.get("asset") or "")
            if not key:
                continue
            if key not in latest:
                order.append(key)
            latest[key] = row
    return [latest[k] for k in order]


def normalize_gain(board: Optional[Dict[str, Any]]) -> Optional[Dict[str, float]]:
    """板子的数换成 0–1。板子按百分比报 ar/ca（0–100），这里统一。"""
    if not board:
        return None

    def pick(*names: str, default: float = 0.0) -> float:
        for name in names:
            if name in board and board[name] is not None:
                try:
                    return float(board[name])
                except Exception:
                    continue
        return default

    arousal = pick("ar", "arousal", "ar%")
    caution = pick("ca", "caution", "ca%")
    credits = pick("c", "credits")
    if arousal > 1.0:
        arousal /= 100.0
    if caution > 1.0:
        caution /= 100.0
    return {
        "arousal": max(0.0, min(1.0, arousal)),
        "caution": max(0.0, min(1.0, caution)),
        "credits": credits,
        "mood": str(board.get("m") or board.get("mood") or ""),
    }


def score_row(row: Dict[str, Any], gain: Optional[Dict[str, float]] = None) -> Dict[str, Any]:
    """一条候选行 → 分数、档位、以及它凭什么排在这里。"""
    cvss = float(row.get("best_cvss") or 0.0)
    hits = int(row.get("vuln_hits") or 0)
    ver = float(row.get("ver_match") or 0.0)
    exp = float(row.get("exposure") or 0.0)
    hist = float(row.get("hist_fp") or 0.0)

    part_cvss = W_CVSS * max(0.0, min(1.0, cvss / 10.0))
    part_hits = W_HITS * (min(hits, 4) / 4.0)
    part_ver = W_VER * max(0.0, min(1.0, ver))
    part_exp = W_EXP * max(0.0, min(1.0, exp))
    part_hist = W_HIST * max(0.0, min(1.0, hist))
    base = part_cvss + part_hits + part_ver + part_exp + part_hist

    adjust = 1.0
    why: List[str] = []
    if gain is not None:
        # 谨慎高 → 证据不足的往后压；最多压 20%
        push = 0.20 * gain["caution"] * (1.0 - max(0.0, min(1.0, ver)))
        # 唤醒高 → 整体略微前推；最多 12%
        lift = 0.12 * (gain["arousal"] - 0.5)
        adjust = max(0.70, min(1.20, 1.0 + lift - push))
        if push > 0.02:
            why.append(f"谨慎 {gain['caution']:.2f} 把证据不足的压了 {push*100:.0f}%")
        if abs(lift) > 0.02:
            why.append(f"唤醒 {gain['arousal']:.2f} 动了 {lift*100:+.0f}%")

    final = round(base * adjust, 3)
    tier = "先放着"
    for threshold, label in TIERS:
        if final >= threshold:
            tier = label
            break

    if part_cvss >= 0.6:
        why.insert(0, f"最高 CVSS {cvss:g}")
    if hits:
        why.insert(1 if len(why) else 0, f"库里有 {hits} 条记录")
    if ver >= 1.0:
        why.insert(0, "版本对得上")
    elif ver > 0:
        why.append("版本只核到产品")
    if hist > 0:
        why.append(f"历史误报 {hist:.2f} 扣分")

    return {
        "id": row.get("id") or row.get("asset") or "",
        "asset": row.get("asset") or row.get("id") or "",
        "score": final,
        "tier": tier,
        "base": round(base, 3),
        "adjust": round(adjust, 3),
        "parts": {
            "cvss": round(part_cvss, 3),
            "hits": round(part_hits, 3),
            "ver": round(part_ver, 3),
            "exposure": round(part_exp, 3),
            "hist": round(part_hist, 3),
        },
        "fields": {k: row.get(k) for k in FIELDS},
        "why": why,
    }


def rank(rows: Iterable[Dict[str, Any]], gain: Optional[Dict[str, float]] = None) -> List[Dict[str, Any]]:
    """排好序返回。分数相同就按 id 稳定排，避免每次跑出来顺序抖动。"""
    entries = [score_row(row, gain) for row in rows]
    entries.sort(key=lambda e: (-e["score"], str(e["id"])))
    for i, entry in enumerate(entries, 1):
        entry["rank"] = i
    return entries


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="把候选行排成一条队列（只说先后）")
    parser.add_argument("--path", default=None, help="候选文件；默认数据目录下 scope/candidates.jsonl")
    parser.add_argument("--board", default=None, help='板子状态 JSON，如 {"ar":62,"ca":28,"c":41}')
    parser.add_argument("--board-file", default=None, help="板子状态放在文件里时用")
    parser.add_argument("--json", action="store_true", help="输出 JSON")
    parser.add_argument("--limit", type=int, default=0, help="只看前 N 条")
    args = parser.parse_args(argv)

    path = args.path or default_path()
    rows = load_rows(path)
    if not rows:
        print(f"没有候选行：{path}（先在瞄准卡上点「写入排序候选」）", file=sys.stderr)
        return 2

    board: Optional[Dict[str, Any]] = None
    if args.board:
        try:
            board = json.loads(args.board)
        except Exception as exc:
            print(f"--board 不是合法 JSON：{exc}", file=sys.stderr)
            return 3
    elif args.board_file:
        with open(args.board_file, "r", encoding="utf-8") as handle:
            board = json.load(handle)

    gain = normalize_gain(board)
    queue = rank(rows, gain)
    if args.limit:
        queue = queue[: args.limit]

    if args.json:
        print(json.dumps({
            "path": path,
            "rows": len(rows),
            "board": gain,
            "queue": queue,
        }, ensure_ascii=False, indent=1))
        return 0

    print(f"候选 {len(rows)} 条　来源 {path}")
    if gain is None:
        print("板子未接入：只按五个数排，先后可能与带板子时不同。")
    else:
        print(f"板子：唤醒 {gain['arousal']:.2f}　谨慎 {gain['caution']:.2f}　"
              f"结算 {gain['credits']:.0f} 次" + (f"　心情 {gain['mood']}" if gain["mood"] else "")
              + "（结算次数只报不用）")
    print("")
    for entry in queue:
        print(f"{entry['rank']}. [{entry['tier']}] {entry['score']:.3f}　{entry['asset']}")
        if entry["why"]:
            print("   " + "；".join(entry["why"]))
        if entry["adjust"] != 1.0:
            print(f"   五个数合计 {entry['base']:.3f} → 板子调 {entry['adjust']:.2f} → {entry['score']:.3f}")
    print("")
    print("队列只排先后，不执行；要查哪一条、查哪一步由人点。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
