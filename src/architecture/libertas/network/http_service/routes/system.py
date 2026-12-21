"""系统、状态、设置、提示词配置与工具清单。"""

from __future__ import annotations

import shutil
import time
from typing import Any, Dict

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

router = APIRouter(prefix="/api", tags=["system"])

# 外观项存在 ui/settings.json；运行期路径由 config.yaml 决定，只读展示。
APPEARANCE_KEYS = (
    "theme",
    "font_size",
    "animations",
    "window_shadow",
    "code_font_family",
)

APPEARANCE_DEFAULTS: Dict[str, Any] = {
    "theme": "light",
    "font_size": 14,
    "animations": True,
    "window_shadow": True,
    "code_font_family": "Consolas, 'Cascadia Mono', monospace",
}

SETTINGS_SCHEMA: Dict[str, Dict[str, Any]] = {
    "appearance": {
        "label": "界面外观",
        "items": {
            "theme": {"label": "主题", "type": "select", "options": ["light", "dark"]},
            "font_size": {"label": "字号(px)", "type": "text", "placeholder": "14"},
            "animations": {"label": "动画效果", "type": "boolean"},
            "window_shadow": {"label": "窗口阴影", "type": "boolean"},
            "code_font_family": {"label": "代码字体", "type": "text"},
        },
    },
    "runtime": {
        "label": "运行时（来自 config.yaml，只读）",
        "items": {
            "model_runtime_mode": {"label": "模型模式", "type": "text"},
            "cloud_endpoint": {"label": "云端端点", "type": "text"},
            "cloud_model_name": {"label": "云端模型", "type": "text"},
            "log_dir": {"label": "日志目录", "type": "text"},
            "memory_private_dir": {"label": "私有记忆目录", "type": "text"},
            "memory_global_dir": {"label": "全局记忆目录", "type": "text"},
            "user_base_dir": {"label": "用户目录", "type": "text"},
        },
    },
}

PROMPT_DEFAULTS: Dict[str, Any] = {
    "persona": "hua",
    "scenario": "daily",
    "obedience": 3,
    "immersion": {"emotion": True, "memory": True},
    "custom_instructions": [],
    "search_auth_level": 2,
}

PROMPT_PRESETS = [
    {"key": "hua", "name": "花先生", "description": "温和、直接、先听完再答"},
    {"key": "engineer", "name": "工程师", "description": "给方案、给步骤、少寒暄"},
    {"key": "critic", "name": "审阅者", "description": "先找漏洞，再给结论"},
    {"key": "quiet", "name": "静默助手", "description": "只答所问，不加解释"},
]


def _runtime(request: Request):
    return request.app.state.runtime


@router.get("/status")
async def status(request: Request):
    runtime = _runtime(request)
    snapshot = runtime.system.status()
    settings = runtime.settings
    return {
        "status": "运行中" if snapshot.get("running") else "已停止",
        "memory_count": runtime.memory_count(),
        "dialogue_count": snapshot.get("dialogue_count", 0),
        "model_mode": "规则模式",
        "model_runtime_mode": settings.model_runtime_mode,
        "fault_tolerant": True,
        "system_stability": "稳定",
        "started_at": snapshot.get("started_at", ""),
        "modules": runtime.module_status(),
        "errors": snapshot.get("errors", []),
    }


@router.get("/system/status")
async def system_status(request: Request):
    return await status(request)


@router.get("/capabilities")
async def capabilities(request: Request):
    """只报真的接上的窗口；没接的窗口让前端继续走静态兜底清单。

    scan（工具箱）与 memory（记忆）都是真接上的：前者读唯一注册表并能经
    /api/tools/execute 落地执行，后者读本地 JSON（扫描记忆 / 记忆河流）。
    status（状态）读 /api/status；monitor（系统监控）读 psutil 真数据；
    notes（便签）落数据目录里的 notes.json；terminal（终端·运行记录）与
    devtools（开发者工具）都在前端自己完成计算，后端只需要 /api/media/local
    把结果里带的本机图片/视频喂给浏览器；search（搜索）读扫描记忆与记忆河流
    的落盘 JSON；http（HTTP请求）由网关代发，避开浏览器跨域；
    tasks（任务中心）、notifications（通知中心）、alerts（事件告警）共用
    records 那份记录：任务改状态写一条记录，通知与告警读的是同一条。
    plugins（插件）由 /api/plugins/* 支撑：内置插件只读、用户插件可编辑、
    内容包装在数据目录的 content/ 下；市场只读本地待安装区，远端等广域网接线。
    """
    return {
        "tools": [
            {"id": "identity", "name": "身份认证"},
            {"id": "chat", "name": "对话"},
            {"id": "status", "name": "状态"},
            {"id": "scan", "name": "工具箱"},
            {"id": "memory", "name": "记忆"},
            {"id": "monitor", "name": "系统监控"},
            {"id": "notes", "name": "便签"},
            {"id": "terminal", "name": "终端"},
            {"id": "devtools", "name": "开发者工具"},
            {"id": "search", "name": "搜索"},
            {"id": "http", "name": "HTTP请求"},
            {"id": "codeeditor", "name": "代码编辑器"},
            {"id": "tasks", "name": "任务中心"},
            {"id": "notifications", "name": "通知中心"},
            {"id": "alerts", "name": "事件告警"},
            {"id": "toolinstaller", "name": "安全工具安装"},
            {"id": "sandbox", "name": "沙箱执行"},
            {"id": "snapshots", "name": "快照与回滚"},
            {"id": "pack", "name": "包身份"},
            {"id": "versionmgr", "name": "版本发布"},
            {"id": "plugins", "name": "插件"},
        ],
        "server": "libertas.http_service",
        "generated_at": int(time.time()),
    }


@router.get("/current_user")
async def current_user(request: Request):
    runtime = _runtime(request)
    user = runtime.user_by_token(request.cookies.get("libertas_session", ""))
    if user is None:
        return {"logged_in": False, "username": ""}
    return {"logged_in": True, "username": user.username, "user_id": user.user_id}


@router.get("/settings")
async def get_settings(request: Request):
    runtime = _runtime(request)
    appearance = runtime.load_state("settings", APPEARANCE_DEFAULTS)
    settings: Dict[str, Any] = {key: appearance.get(key, APPEARANCE_DEFAULTS.get(key)) for key in APPEARANCE_KEYS}
    settings.update(
        {
            "model_runtime_mode": runtime.settings.model_runtime_mode,
            "cloud_endpoint": runtime.settings.cloud_endpoint,
            "cloud_model_name": runtime.settings.cloud_model_name,
            "log_dir": runtime.settings.log_dir,
            "memory_private_dir": runtime.settings.memory_dir,
            "memory_global_dir": runtime.settings.memory_global_dir,
            "user_base_dir": runtime.settings.user_dir,
        }
    )
    return {"success": True, "settings": settings, "schema": SETTINGS_SCHEMA}


@router.post("/settings")
async def post_settings(request: Request):
    runtime = _runtime(request)
    payload = await request.json()
    key = str(payload.get("key") or "")
    if key not in APPEARANCE_KEYS:
        return JSONResponse(
            {
                "success": False,
                "error": "该项由 config.yaml 决定，改配置文件后重启服务生效",
                "key": key,
            },
            status_code=400,
        )
    appearance = runtime.load_state("settings", APPEARANCE_DEFAULTS)
    appearance[key] = payload.get("value")
    runtime.save_state("settings", appearance)
    return {"success": True, "key": key, "value": appearance[key]}


@router.post("/settings/reset")
async def reset_settings(request: Request):
    runtime = _runtime(request)
    runtime.save_state("settings", dict(APPEARANCE_DEFAULTS))
    return {"success": True, "settings": dict(APPEARANCE_DEFAULTS)}


def _prompt_view(runtime, data: Dict[str, Any]) -> Dict[str, Any]:
    instructions = data.get("custom_instructions") or []
    lines = ["[人格] " + str(data.get("persona")), "[场景] " + str(data.get("scenario"))]
    if instructions:
        lines.append("[自定义指令]")
        lines.extend("  - " + str(item) for item in instructions)
    return {
        "success": True,
        "data": data,
        "presets": PROMPT_PRESETS,
        "preview": "\n".join(lines),
        "cloud_privacy": True,
        "runtime_mode": runtime.settings.model_runtime_mode,
    }


@router.get("/prompt/config")
async def get_prompt_config(request: Request):
    runtime = _runtime(request)
    return _prompt_view(runtime, runtime.load_state("prompt", PROMPT_DEFAULTS))


@router.post("/prompt/config")
async def post_prompt_config(request: Request):
    runtime = _runtime(request)
    payload = await request.json()
    action = str(payload.get("action") or "")
    data = runtime.load_state("prompt", PROMPT_DEFAULTS)

    if action == "persona":
        data["persona"] = str(payload.get("value") or data.get("persona"))
    elif action == "scenario":
        data["scenario"] = str(payload.get("value") or data.get("scenario"))
    elif action == "obedience":
        try:
            data["obedience"] = int(payload.get("value", data.get("obedience", 3)))
        except (TypeError, ValueError):
            return {"success": False, "error": "服从等级必须是整数"}
    elif action == "instruction":
        instructions = list(data.get("custom_instructions") or [])
        value = str(payload.get("value") or "").strip()
        if value:
            instructions.append(value)
        data["custom_instructions"] = instructions
    elif action == "remove_instruction":
        instructions = list(data.get("custom_instructions") or [])
        try:
            index = int(payload.get("value"))
        except (TypeError, ValueError):
            return {"success": False, "error": "指令序号不合法"}
        if 0 <= index < len(instructions):
            instructions.pop(index)
        data["custom_instructions"] = instructions
    elif action == "immersion":
        immersion = dict(data.get("immersion") or {})
        immersion[str(payload.get("key") or "")] = bool(payload.get("enabled"))
        data["immersion"] = immersion
    elif action == "search_auth":
        try:
            data["search_auth_level"] = int(payload.get("value", data.get("search_auth_level", 2)))
        except (TypeError, ValueError):
            return {"success": False, "error": "搜索权限等级必须是整数"}
    else:
        return JSONResponse(
            {"success": False, "error": f"未支持的配置动作: {action}", "action": action},
            status_code=501,
        )

    runtime.save_state("prompt", data)
    return _prompt_view(runtime, data)


def _public_tool(tool):
    """把 ToolDefinition 收敛成前端认得的形状。

    原来这里直接把 ToolDefinition 原样丢给 JSONResponse，FastAPI 编码器撞上
    实例里的 threading.RLock 直接 500（工具表为空时反而“正常”，所以一直没暴露）。
    available 用命令首个可执行文件在不在 PATH 上判断，前端用它标「未安装」。
    """
    if isinstance(tool, dict):
        return tool

    def _get(name, default=""):
        return getattr(tool, name, default) or default

    params = []
    for p in (_get("parameters", []) or []):
        params.append({
            "name": getattr(p, "name", ""),
            "type": getattr(p, "param_type", "string"),
            "required": bool(getattr(p, "required", False)),
            "description": getattr(p, "description", ""),
            "default": getattr(p, "default", None),
        })

    command = _get("command", "")
    binary = command.split()[0].strip('"') if command else _get("name", "")
    try:
        available = bool(binary) and shutil.which(binary) is not None
    except Exception:
        available = False

    tags = list(_get("tags", []) or [])
    # 来源只有两种：external = config.yaml 里登记的外部二进制；
    # curated = 人工整理、带参数与命令模板的封装工具。工具箱据此区分。
    source = "external" if "external" in tags else "curated"

    return {
        "name": _get("name"),
        "description": _get("description"),
        "category": _get("category", "其他"),
        "risk_level": _get("risk_level", ""),
        "command": command,
        "binary_path": getattr(tool, "binary_path", "") or "",
        "output_parser": _get("output_parser", "text"),
        "requires_confirmation": bool(_get("requires_confirmation", False)),
        "enabled": bool(_get("enabled", True)),
        "available": available,
        "source": source,
        "params": params,
        "parameters": params,
        "tags": tags,
    }


def _registry_tools(runtime) -> list:
    """从唯一注册表取工具；取不到就返回空列表，不另建表。"""
    library = getattr(runtime.components, "tools", None)
    if library is None:
        return []
    for name in ("list_tools", "get_tools", "list"):
        getter = getattr(library, name, None)
        if callable(getter):
            try:
                raw = getter() or []
            except Exception:
                continue
            return list(raw)
    return []


@router.get("/tools")
async def list_tools(request: Request):
    runtime = _runtime(request)
    tools = [_public_tool(t) for t in _registry_tools(runtime)]
    return {"tools": tools, "count": len(tools)}


@router.get("/native/tools")
async def native_tools(request: Request):
    """封装工具（人工整理、带参数）——与 /api/tools 同一张注册表，只是筛出 curated。

    前端要的形状是 {name, description, category, params:{参数名:说明}, required:[必填名]}。
    """
    runtime = _runtime(request)
    out = []
    for tool in _registry_tools(runtime):
        pub = _public_tool(tool)
        if pub["source"] != "curated":
            continue
        out.append({
            "name": pub["name"],
            "description": pub["description"],
            "category": pub["category"],
            "params": {p["name"]: p["description"] for p in pub["params"]},
            "required": [p["name"] for p in pub["params"] if p["required"]],
            "command": pub["command"],
            "available": pub["available"],
        })
    return {"success": True, "tools": out, "count": len(out)}


@router.post("/errors/report")
async def report_error(request: Request):
    """前端错误面板的落点：记一行日志，不落库。"""
    runtime = _runtime(request)
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    message = str(payload.get("message") or payload.get("error") or "")[:500]
    from libertas.foundation.terminal import terminal

    if message:
        terminal.warn(f"[前端] {message}", "mrhua")
    return {"success": True}
