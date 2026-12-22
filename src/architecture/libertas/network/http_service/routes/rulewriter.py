"""AI规则编写器：POST /api/rulewriter/generate、POST /api/rulewriter/save。

窗口在 `interface/web/mrhua/partials/windows/security/rulewriter.html`，前端早在
`app-shell.js` 里写好了调用，但后端一直没有这两个路由——点「✨ AI生成」必然 404。
这里把路补上，产出的仍然是 `security/rule_writer.py` 里定义的那几类检测侧规则
（WAF / YARA / Snort / Sigma / Nuclei / 检测脚本），不扩类别。

模型不可用时退回模板生成，并在 `message` 里说明原因，不假装是 AI 写的。
"""

from __future__ import annotations

import re
from typing import Any, Dict

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.application import cloud_chat
from libertas.security.rule_writer import RULE_TEMPLATES, RuleWriter

router = APIRouter(prefix="/api/rulewriter", tags=["rulewriter"])


def _writer() -> RuleWriter:
    return RuleWriter()


def _rule_type(raw: Any) -> str:
    """只认 RULE_TEMPLATES 里有的类型；别的一律当未知，返回空串。"""
    name = str(raw or "").strip().lower()
    return name if name in RULE_TEMPLATES else ""


def _strip_fence(text: str) -> str:
    """模型爱用 ``` 包一层；CodeMirror 里显示反引号很碍事，剥掉最外层。"""
    body = str(text or "").strip()
    match = re.match(r"^```[a-zA-Z0-9_+-]*\s*\n(.*?)\n```$", body, re.S)
    return match.group(1).strip() if match else body


async def _payload(request: Request) -> Dict[str, Any]:
    try:
        data = await request.json()
    except Exception:
        return {}
    return data if isinstance(data, dict) else {}


@router.post("/generate")
async def generate(request: Request):
    data = await _payload(request)
    rule_type = _rule_type(data.get("type"))
    description = str(data.get("description") or "").strip()
    if not rule_type:
        return JSONResponse(
            {"success": False, "error": "未知的规则类型：%s（可选：%s）"
             % (data.get("type"), "、".join(RULE_TEMPLATES))},
            status_code=400,
        )
    if not description:
        return JSONResponse({"success": False, "error": "请描述规则需求"}, status_code=400)

    writer = _writer()
    reply = cloud_chat.chat_once(
        writer.build_prompt(rule_type, description),
        system_prompt=writer.get_system_prompt(rule_type),
        timeout=120,
        want_thinking=False,
        allow_web=False,
    )
    if reply.get("ok"):
        content = _strip_fence(reply.get("text") or "")
        if content:
            return {
                "success": True,
                "source": "ai",
                "type": rule_type,
                "content": content,
                "model": reply.get("model") or "",
                "elapsed_ms": reply.get("elapsed_ms") or 0,
            }
        reason = "模型回了空内容"
    else:
        reason = str(reply.get("error") or "模型不可用")

    return {
        "success": True,
        "source": "template",
        "type": rule_type,
        "content": writer.generate_fallback(rule_type, description),
        "message": "已用模板生成，未调用模型：%s" % reason,
    }


@router.post("/save")
async def save(request: Request):
    data = await _payload(request)
    rule_type = _rule_type(data.get("type"))
    content = str(data.get("content") or "")
    description = str(data.get("description") or "").strip()
    if not rule_type:
        return JSONResponse({"success": False, "error": "未知的规则类型"}, status_code=400)
    if not content.strip():
        return JSONResponse({"success": False, "error": "没有可保存的内容"}, status_code=400)
    try:
        result = _writer().save_rule(rule_type, content, description)
    except Exception as exc:
        return JSONResponse({"success": False, "error": "保存失败：%s" % exc}, status_code=500)
    return result


@router.get("/types")
async def types():
    return {
        "success": True,
        "types": [
            {"id": key, "name": value["name"], "ext": value["ext"]}
            for key, value in RULE_TEMPLATES.items()
        ],
    }
