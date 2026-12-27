# -*- coding: utf-8 -*-
"""预算制 agent 循环：模型 → 调度语句 → 本机执行 → 原文回灌 → 再问。

为什么要有这一层：一次调用拿不到结果，执行失败、目标不通、输出太长都没有
出口，人只能自己看着半截再补一句。这里给每轮四道闸——

  步数      最多 6 次模型调用
  总时长    整轮 90 秒，到点必须收尾
  单次调用  一次模型调用最多 40 秒，剩余预算不足时按剩余算
  连续失败  同一条路连续 2 步失败就不再重试

任一触发都走「收尾」：拿现有结果再问一次，让模型说清做到哪、卡在哪、下一步
该怎么办。不把半截结果直接丢给人。

历史的形态仍然只有一种：只追加，不改写。工具结果要砍只能整块砍，单条裁剪
会在 assistant/tool 之间制造分叉，之后每轮都按全价重算。
"""

from __future__ import annotations

import json
import re
import time
from typing import Any, Callable, Dict, List, Optional

# 六个能力：名字、参数、一个例子。缺例子模型会把 paths 写成裸域名。
TOOL_CARD = """本机能执行的能力只有下面六个，全部只读：

  dns <域名>          解析地址        例：dns example.com
  sniff <主机:端口>    探服务指纹      例：sniff 1.2.3.4:443（端口不能省）
  headers <网址>      拉响应头        例：headers https://example.com（要带协议）
  cert <域名>         校验证书        例：cert example.com
  ports <主机>        查常见端口      例：ports example.com
  paths <网址>        探敏感路径      例：paths https://example.com（要带协议）

需要本机执行时，回复里单独一行写「能力 目标」，一行一条，不要编号、不要加
引号、不要在那一行里写解释。执行结果会原样回到你这里，你再据此继续。
没有要执行的就正常回答，不要为了显得勤快而编一条调度。"""

CAPABILITY_NAMES = ("dns", "sniff", "headers", "cert", "ports", "paths")

# 只有接了生成链路的那条路（净室）才追加这一段。主对话不要，否则模型会调一个
# 那边执行不了的工具，白跑一轮。
MEDIA_CARD = """还能生成视频或图片（慢，几十秒到几分钟，一次只提交一条，别重复提交）：

  generate_media kind=video prompt="画面描述"   例：generate_media kind=video prompt="一只橘猫在雪地里奔跑，慢镜头，冬日暖光，浅景深"
  generate_media kind=image prompt="画面描述"   例：generate_media kind=image prompt="水墨风格远山，大片留白，竖幅"

prompt 写成完整一句话：主体与动作、环境与场景、光线与色调、镜头与运镜、风格。
提交后本机在后台跑，结果会带着文件位置回到你这里；在那之前不要重复提交同一条。"""

MEDIA_TOOL = "generate_media"

# 模型偶尔会带上序号、markdown 符号或反引号，解析时容忍这些，但不放宽能力名。
_LINE_STRIP = re.compile(r"^[\s`*\-•>\d\.、\)]*")
# 也容忍函数式写法：generate_media(prompt="…") → generate_media prompt="…"
_FUNC_FORM = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*\((.*)\)\s*$")
_RESULT_LIMIT = 8000


def parse_calls(text: str, names=None) -> List[str]:
    """从一段回复里挑出调度行。认不出能力名的行一律不算。"""
    allowed = tuple(names or CAPABILITY_NAMES)
    calls: List[str] = []
    for raw in str(text or "").splitlines():
        line = _LINE_STRIP.sub("", raw).strip().rstrip("。；;，,")
        if not line:
            continue
        func = _FUNC_FORM.match(line)
        if func and func.group(1).lower() in allowed:
            line = func.group(1).lower() + " " + func.group(2).strip()
        head = line.split(None, 1)[0].lower()
        if head in allowed:
            calls.append(line)
    return calls[:8]


def _clip(text: str, limit: int = _RESULT_LIMIT) -> str:
    """超长输出保留头尾：头里有判定依据，尾里有退出状态。"""
    text = str(text or "")
    if len(text) <= limit:
        return text
    head = int(limit * 0.75)
    tail = limit - head
    return text[:head] + "\n…（中间 %d 字省略）…\n" % (len(text) - limit) + text[-tail:]


def format_steps(steps: List[Dict[str, Any]]) -> str:
    """把一次执行的每条结果拼成原文块。成功失败都写，失败原因必须是原文。"""
    blocks: List[str] = []
    for step in steps or []:
        line = str(step.get("line") or "").strip()
        ok = bool(step.get("ok"))
        head = "[成功] " + line if ok else "[失败] " + line
        body: List[str] = [head]
        summary = str(step.get("summary") or "").strip()
        if summary:
            body.append("摘要：" + summary)
        error = str(step.get("error") or "").strip()
        if error:
            body.append("错误：" + error)
        out = str(step.get("stdout") or "")
        err = str(step.get("stderr") or "")
        if out.strip():
            body.append("输出：\n" + _clip(out))
        if err.strip():
            body.append("stderr：\n" + _clip(err, 2000))
        hits = step.get("hits") or []
        if hits:
            body.append("命中：" + json.dumps(hits, ensure_ascii=False)[:2000])
        ms = step.get("duration_ms")
        if isinstance(ms, int):
            body.append("耗时：%d ms" % ms)
        blocks.append("\n".join(body))
    return "\n\n".join(blocks)


def run_agent(
    messages: List[Dict[str, str]],
    chat_fn: Callable[..., Dict[str, Any]],
    execute_fn: Callable[[List[str]], Dict[str, Any]],
    *,
    max_steps: int = 6,
    total_seconds: float = 90.0,
    per_call_timeout: float = 40.0,
    max_fail_streak: int = 2,
    capability_names=None,
) -> Dict[str, Any]:
    """跑一轮。返回 {ok, text, thinking, raw, usage, steps, stop_reason, elapsed_ms}。

    messages 会被就地追加（assistant 原文与 tool 结果），调用方拿它当新历史。
    """
    started = time.time()
    steps_used = 0
    fail_streak = 0
    executed: List[Dict[str, Any]] = []
    usage_sum = {"prompt": 0, "hit": 0, "miss": 0}
    last: Dict[str, Any] = {}
    stop_reason = "done"

    while steps_used < max_steps:
        left = total_seconds - (time.time() - started)
        if left <= 5:
            stop_reason = "time"
            break
        steps_used += 1
        timeout = max(5.0, min(per_call_timeout, left))
        result = chat_fn(messages, timeout=timeout)
        if not result.get("ok"):
            return {
                "ok": False,
                "text": "",
                "error": str(result.get("error") or "模型调用失败"),
                "kind": str(result.get("kind") or ""),
                "steps": executed,
                "stop_reason": "model_error",
                "elapsed_ms": int((time.time() - started) * 1000),
            }
        last = result
        for key, field in (("prompt", "prompt_tokens"), ("hit", "prompt_cache_hit_tokens"),
                           ("miss", "prompt_cache_miss_tokens")):
            usage_sum[key] += int((result.get("usage") or {}).get(field) or 0)

        raw = str(result.get("raw") or result.get("text") or "")
        calls = parse_calls(raw, capability_names)
        if not calls:
            stop_reason = "done"
            break

        # 模型的这一段原样进历史，工具结果紧跟其后：顺序与实际发生的顺序一致。
        messages.append({"role": "assistant", "content": raw})

        try:
            outcome = execute_fn(calls)
        except Exception as exc:  # 执行层崩了也不能吞，要把原因写回给模型
            outcome = {"steps": [{"line": c, "ok": False,
                                  "error": "%s: %s" % (type(exc).__name__, exc)} for c in calls]}
        batch = outcome.get("steps") or []
        executed.extend(batch)

        block = format_steps(batch)
        # 不能用 role:"tool"：那一支要求 assistant 先返回结构化 tool_calls 并带上
        # tool_call_id，而我们的调度是文本行，不是 tool_calls。用 user 回灌最稳，
        # 语义也说得通——「刚执行完，结果原文在这」。
        messages.append({
            "role": "user",
            "content": "（本机刚执行完，下面是结果原文，据此继续）\n\n" + block,
        })

        if batch and not any(step.get("ok") for step in batch):
            fail_streak += 1
        else:
            fail_streak = 0
        if fail_streak >= max_fail_streak:
            stop_reason = "fail_streak"
            break
    else:
        # while 数满了也没 break：模型一直在要执行，按步数闸收住再收尾。
        stop_reason = "max_steps"

    if stop_reason != "done":
        # 收尾：不让半截结果落到人手里，让模型用现有材料说清状况。
        tail_note = {
            "time": "时间预算用完了，不要再发起新的执行。",
            "fail_streak": "同一条路连续失败，不要再用同样的目标重试。",
            "max_steps": "步数用完了，不要再发起新的执行。",
        }.get(stop_reason, "到此为止。")
        messages.append({
            "role": "user",
            "content": "（系统）%s 用已拿到的结果直接收尾：说清做到了哪一步、"
                       "卡在哪里、下一步该怎么办。不要再输出调度行。" % tail_note,
        })
        left = total_seconds - (time.time() - started)
        if left > 5:
            closing = chat_fn(messages, timeout=max(5.0, min(per_call_timeout, left)))
            if closing.get("ok"):
                last = closing
                for key, field in (("prompt", "prompt_tokens"), ("hit", "prompt_cache_hit_tokens"),
                                   ("miss", "prompt_cache_miss_tokens")):
                    usage_sum[key] += int((closing.get("usage") or {}).get(field) or 0)

    text = str(last.get("text") or "").strip()
    return {
        "ok": bool(text),
        "text": text,
        "thinking": str(last.get("thinking") or "").strip(),
        "raw": str(last.get("raw") or text),
        "usage": {"prompt_tokens": usage_sum["prompt"],
                  "prompt_cache_hit_tokens": usage_sum["hit"],
                  "prompt_cache_miss_tokens": usage_sum["miss"]},
        "steps": executed,
        "stop_reason": stop_reason,
        "elapsed_ms": int((time.time() - started) * 1000),
    }
