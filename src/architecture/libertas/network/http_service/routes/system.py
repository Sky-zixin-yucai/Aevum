"""系统、状态、设置、提示词配置与工具清单。"""

from __future__ import annotations

import os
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
    "theme": "purple",
    "font_size": 14,
    "animations": True,
    "window_shadow": True,
    "code_font_family": "Consolas, 'Cascadia Mono', monospace",
}

SETTINGS_SCHEMA: Dict[str, Dict[str, Any]] = {
    "appearance": {
        "label": "界面外观",
        "items": {
            "theme": {"label": "主题", "type": "select", "options": [
                {"value": "purple", "label": "紫（默认）"},
                {"value": "dark", "label": "深色"},
                {"value": "ocean", "label": "海蓝"},
                {"value": "forest", "label": "森绿"},
                {"value": "sunset", "label": "日落"},
            ]},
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

# 允许从设置界面写的密钥项：只认这几个名字，别的一律拒。
# 界面上就是原来那张「云端 API 密钥」卡片，不再另开一组。
SECRET_KEYS = ("cloud_api_key",)

PROMPT_DEFAULTS: Dict[str, Any] = {
    # 默认值必须和前端按钮的键一致（casual / balanced），否则窗口一打开
    # 「场景」和「服从等级」两排全是未选中，看起来像没生效。
    "persona": "hua",
    "scenario": "casual",
    "obedience": "balanced",
    "immersion": {"memory_recall": True, "emotional_resonance": True},
    "custom_instructions": [],
    "search_auth_level": 2,
    "cloud_privacy": True,
    # 人格设置里那两粒「显示思考 / 关闭思考」的圆点。前端读的字段名是
    # thinking_enabled，写的是 POST /api/prompt/thinking；以前后端两样都没有，
    # 所以点完 404、重载又跳回「显示思考」。
    "thinking_enabled": True,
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
    # 以前这里的 model_mode 写死「规则模式」，人格窗口顶上的标签就一直是规则模式，
    # 明明已经在调云端模型——用户看到的就是自相矛盾。按真实配置报。
    model_mode = "未知"
    try:
        from libertas.application import cloud_chat

        state = cloud_chat.key_state()
        if state.get("configured"):
            model_mode = "云端模型 " + str(state.get("model") or "")
        else:
            model_mode = "仅本地规则（未配置云端密钥）"
    except Exception:
        pass
    return {
        "status": "运行中" if snapshot.get("running") else "已停止",
        "memory_count": runtime.memory_count(),
        "dialogue_count": snapshot.get("dialogue_count", 0),
        "model_mode": model_mode,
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
            {"id": "wanshare", "name": "广域网"},
            {"id": "settings", "name": "设置"},
            {"id": "browser", "name": "内置浏览器"},
            {"id": "rulewriter", "name": "AI规则编写"},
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


def _mask_key(key: str) -> str:
    """密钥只在界面上留个影子：sk-abc...wxyz。"""
    key = (key or "").strip()
    if not key:
        return ""
    if len(key) <= 10:
        return "****"
    return key[:6] + "..." + key[-4:]


def _secret_state(runtime) -> Dict[str, Any]:
    """当前生效的云端密钥状态：来源是界面存的还是 config.yaml 的。"""
    from libertas.foundation.config import config as global_config

    saved = str((runtime.load_state("secrets", {}) or {}).get("cloud_api_key") or "").strip()
    if saved:
        return {"key": saved, "source": "settings", "masked": _mask_key(saved), "configured": True}
    cfg = str(global_config.get("cloud_api_key", "") or "").strip()
    if cfg and len(cfg) >= 10 and "xxxx" not in cfg.lower():
        return {"key": cfg, "source": "config", "masked": _mask_key(cfg), "configured": True}
    return {"key": "", "source": None, "masked": "", "configured": False}


@router.get("/settings")
async def get_settings(request: Request):
    runtime = _runtime(request)
    appearance = runtime.load_state("settings", APPEARANCE_DEFAULTS)
    settings: Dict[str, Any] = {key: appearance.get(key, APPEARANCE_DEFAULTS.get(key)) for key in APPEARANCE_KEYS}
    secret = _secret_state(runtime)
    # 运行时（进程内存）里真正生效的那把，只回影子，用来核对「保存后是否立刻生效」
    from libertas.foundation.config import config as global_config

    live = _mask_key(str(global_config.get("cloud_api_key", "") or ""))
    # 上一次云端调用到底发生了没有：时间 / HTTP / 耗时 / 字数，界面上直接显示，
    # 免得用户只能凭回复像不像模型来判断。
    try:
        from libertas.application import cloud_chat

        last_call = cloud_chat.last_call()
    except Exception:
        last_call = {}
    settings.update(
        {
            "model_runtime_mode": runtime.settings.model_runtime_mode,
            "cloud_endpoint": runtime.settings.cloud_endpoint,
            "cloud_model_name": runtime.settings.cloud_model_name,
            # 只回影子，不回明文；输入框留空表示「不动它」
            "cloud_api_key": secret["masked"],
            "cloud_api_key_source": secret["source"],
            "cloud_api_key_configured": secret["configured"],
            "cloud_api_key_live": live,
            "cloud_last_call": last_call,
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


@router.post("/settings/secret")
async def post_settings_secret(request: Request):
    """设置窗口写云端密钥：落本机 600 权限的 secrets.json，并立刻发布到运行期配置。

    不写 config.yaml —— 那份是用户自己的配置，我们不替他改。
    """
    runtime = _runtime(request)
    payload = await request.json()
    key = str(payload.get("key") or "").strip()
    if key not in SECRET_KEYS:
        return JSONResponse(
            {"success": False, "error": "这一项不允许从界面改写", "key": key},
            status_code=400,
        )
    value = str(payload.get("value") or "").strip()
    if value and len(value) < 10:
        return JSONResponse(
            {"success": False, "error": "密钥太短，看起来不是有效值", "key": key},
            status_code=400,
        )

    secrets = dict(runtime.load_state("secrets", {}) or {})
    if value:
        secrets[key] = value
    else:
        secrets.pop(key, None)
    runtime.save_state("secrets", secrets)

    path = runtime.ui_state_path("secrets")
    try:  # 明文密钥文件，POSIX 上收成 600；Windows 没有这个语义，忽略即可
        os.chmod(path, 0o600)
    except Exception:
        pass

    try:
        from libertas.foundation.config import config as global_config

        # runtime_only：内存里立刻生效，save() 写盘时会换回原值，绝不落到 config.yaml
        global_config.set("cloud_api_key", value, source="runtime_only")
    except Exception as exc:
        return JSONResponse(
            {"success": False, "error": "已存到本机，但发布到运行期失败：%s" % exc, "key": key},
            status_code=500,
        )

    return {
        "success": True,
        "key": key,
        "masked": _mask_key(value),
        "configured": bool(value),
        "source": "settings" if value else None,
        "path": str(path),
        "note": "已保存，本次运行立即生效（不需要重启）" if value else "已清除，运行时回到 config.yaml 那份",
    }


@router.post("/settings/reset")
async def reset_settings(request: Request):
    runtime = _runtime(request)
    runtime.save_state("settings", dict(APPEARANCE_DEFAULTS))
    return {"success": True, "settings": dict(APPEARANCE_DEFAULTS)}


def _prompt_view(runtime, data: Dict[str, Any]) -> Dict[str, Any]:
    instructions = data.get("custom_instructions") or []
    # 预览要显示「模型真正看到的东西」，不是 [人格] xxx 这两行壳子：
    # 以前这里只拼两行，用户看不出自己的设置有没有生效，也看不到身份档案。
    try:
        from libertas.application import cloud_chat

        identity = None
        try:
            identity = runtime.auth.get_active_sub_user()
        except Exception:
            identity = None
        preview = cloud_chat.load_persona_prompt(
            getattr(runtime.settings, "data_dir", ""), identity=identity
        )
        if identity:
            preview += "\n（上方已包含身份认证窗口里激活的档案）"
        preview += "\n（每轮对话还会在这段话后面追加最近 3 条相关记忆片段）"
    except Exception:
        lines = ["[人格] " + str(data.get("persona")), "[场景] " + str(data.get("scenario"))]
        if instructions:
            lines.append("[自定义指令]")
            lines.extend("  - " + str(item) for item in instructions)
        preview = "\n".join(lines)
    return {
        "success": True,
        "data": data,
        "presets": PROMPT_PRESETS,
        "preview": preview,
        # 原来这里写死 True，前端那个「云端隐私」开关不管怎么点，重载后都显示已开启。
        "cloud_privacy": bool(data.get("cloud_privacy", True)),
        # 同一个毛病：思考开关重载后要显示它真实的状态。
        "thinking_enabled": bool(data.get("thinking_enabled", True)),
        "runtime_mode": runtime.settings.model_runtime_mode,
    }


# 前端「场景模式」按钮用的键；以前一个都没校验，随便传什么都会存进去。
PROMPT_SCENARIOS = (
    "casual", "security_scan", "code_generation", "code_review", "analysis", "learning",
    "daily", "work", "study",
)
# 前端「服从等级」按钮传的是字符串键，后端只认 int，于是每次点都报“必须是整数”，
# 界面刷新后回到原状——这是人格设置里第二个点不动的按钮。
PROMPT_OBEDIENCE_KEYS = ("balanced", "obedient", "strict", "absolute")


@router.get("/prompt/config")
async def get_prompt_config(request: Request):
    runtime = _runtime(request)
    return _prompt_view(runtime, runtime.load_state("prompt", PROMPT_DEFAULTS))


@router.post("/prompt/persona")
async def post_prompt_persona(request: Request):
    """人格预设一键切换。

    前端点预设打的是这条路径，但后端一直没有它（404），所以四个预设按下去
    只会显示「❌ 失败」。这里补上：只认 PROMPT_PRESETS 里的键。
    """
    runtime = _runtime(request)
    payload = await request.json()
    preset = str(payload.get("preset") or "").strip()
    known = {item["key"]: item for item in PROMPT_PRESETS}
    if preset not in known:
        return JSONResponse(
            {"success": False, "error": f"未知的人格预设: {preset}"},
            status_code=400,
        )
    data = runtime.load_state("prompt", PROMPT_DEFAULTS)
    data["persona"] = preset
    runtime.save_state("prompt", data)
    view = _prompt_view(runtime, data)
    view["success"] = True
    view["name"] = known[preset]["name"]
    return view


@router.post("/prompt/config")
async def post_prompt_config(request: Request):
    runtime = _runtime(request)
    payload = await request.json()
    action = str(payload.get("action") or "")
    data = runtime.load_state("prompt", PROMPT_DEFAULTS)

    if action == "persona":
        data["persona"] = str(payload.get("value") or data.get("persona"))
    elif action == "scenario":
        value = str(payload.get("value") or "").strip()
        if value and value not in PROMPT_SCENARIOS:
            return JSONResponse(
                {"success": False, "error": f"未知的场景模式: {value}", "allowed": list(PROMPT_SCENARIOS)},
                status_code=400,
            )
        data["scenario"] = value or data.get("scenario")
    elif action == "obedience":
        raw = payload.get("value", data.get("obedience", 3))
        text = str(raw).strip()
        if text.lower() in PROMPT_OBEDIENCE_KEYS:
            data["obedience"] = text.lower()
        else:
            try:
                data["obedience"] = int(text)
            except (TypeError, ValueError):
                return JSONResponse(
                    {"success": False, "error": "服从等级要么是整数，要么是 " + "/".join(PROMPT_OBEDIENCE_KEYS)},
                    status_code=400,
                )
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
    elif action == "cloud_privacy":
        # 前端「云端隐私」开关打的就是这个动作，而这里以前没有分支，一律 501。
        data["cloud_privacy"] = bool(payload.get("value"))
    elif action == "thinking":
        data["thinking_enabled"] = bool(payload.get("enabled", payload.get("value", True)))
    else:
        return JSONResponse(
            {"success": False, "error": f"未支持的配置动作: {action}", "action": action},
            status_code=501,
        )

    runtime.save_state("prompt", data)
    return _prompt_view(runtime, data)


@router.post("/prompt/thinking")
async def post_prompt_thinking(request: Request):
    """人格设置里的「显示思考 / 关闭思考」。

    前端一直打的就是这个地址、这个字段名，而后端从来没有这条路由：
    点一下 404，重载后 loadPromptConfig 又把它读回「显示思考」，
    看起来就是「开关在，但没生效」。
    """
    runtime = _runtime(request)
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    data = runtime.load_state("prompt", PROMPT_DEFAULTS)
    enabled = payload.get("enabled", payload.get("value", True))
    data["thinking_enabled"] = not (enabled is False or str(enabled).lower() in ("false", "off", "0"))
    runtime.save_state("prompt", data)
    return {"success": True, "thinking_enabled": data["thinking_enabled"]}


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


# ── 开发者工具 · 系统自检 ─────────────────────────────────────────
# 「自检」只回答两件事：这台机器跑这个包缺什么、缺的怎么补。
# 依赖清单只留这份包真的会用到的那几个，不从 pyproject 全量搬运 ——
# 把一堆可选重包列成红叉，只会让人误以为不装就跑不起来。
_CHECK_PY = (
    ("fastapi", "FastAPI", "fastapi", "HTTP 服务框架（网关本体）", True),
    ("uvicorn", "Uvicorn", "uvicorn", "ASGI 服务器", True),
    ("pydantic", "Pydantic", "pydantic", "请求与配置模型", True),
    ("requests", "Requests", "requests", "HTTP 客户端（对外探测）", True),
    ("psutil", "psutil", "psutil", "进程与资源数据", True),
    ("jieba", "jieba", "jieba", "中文分词（记忆与检索）", True),
    ("httpx", "httpx", "httpx", "异步 HTTP（部分工具）", False),
    ("bs4", "BeautifulSoup", "beautifulsoup4", "HTML 解析（抓取类）", False),
    ("jwt", "PyJWT", "pyjwt", "JWT 解码", False),
    ("numpy", "NumPy", "numpy", "数值计算（分析类）", False),
    ("PIL", "Pillow", "pillow", "图片处理", False),
    ("networkx", "NetworkX", "networkx", "图算法（知识图谱）", False),
    ("pypinyin", "pypinyin", "pypinyin", "拼音检索", False),
    ("snownlp", "SnowNLP", "snownlp", "中文情感（可选分析）", False),
)

# 系统命令只查「有没有」，以及在不在 PATH 里；装不装是用户自己的事。
_CHECK_CMD = (
    ("git", "版本控制", "https://git-scm.com/downloads"),
    ("curl", "HTTP 调试", "系统自带；Windows 10+ 已内置 curl.exe"),
    ("node", "前端脚本调试", "https://nodejs.org/"),
    ("openssl", "证书与加密调试", "Git 自带 openssl；或装 OpenSSL"),
    ("ssh", "远程登录", "Windows 可选功能里的 OpenSSH 客户端"),
)


def _dep_version(pip_name: str) -> str:
    try:
        from importlib import metadata

        return metadata.version(pip_name)
    except Exception:  # noqa: BLE001 - 拿不到版本不影响「装没装」的判断
        return ""


def _find_with_pydeps(module: str, extra: str) -> bool:
    """在「系统环境 + 包的 pydeps」里找模块，找不到也把 sys.path 还原。"""
    import importlib.util
    import sys

    saved = list(sys.path)
    try:
        if extra and extra not in sys.path:
            sys.path.insert(0, extra)
        return importlib.util.find_spec(module) is not None
    except Exception:  # noqa: BLE001 - 坏掉的半装模块不该把自检整个带崩
        return False
    finally:
        sys.path[:] = saved


def _pydeps_dir() -> str:
    try:
        from libertas.tools.legacy_tools.tool_installer import pydeps as store

        return str(store.directory())
    except Exception:  # noqa: BLE001
        return ""


@router.get("/system/check")
async def system_check(request: Request):
    """开发者工具「🩺 自检」：Python 依赖、系统命令、包完整性，一次报清。"""
    import platform

    runtime = _runtime(request)
    if runtime.user_by_token(request.cookies.get("libertas_session", "")) is None:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)

    extra = _pydeps_dir()
    python_deps = []
    for module, name, pip_name, desc, required in _CHECK_PY:
        installed = _find_with_pydeps(module, extra)
        python_deps.append({
            "name": name,
            "pip_name": pip_name,
            "import_name": module,
            "desc": desc,
            "installed": installed,
            "version": _dep_version(pip_name) if installed else "",
            "required": required,
        })

    system_commands = []
    for cmd, desc, hint in _CHECK_CMD:
        path = shutil.which(cmd) or ""
        version = ""
        if path:
            try:
                import subprocess

                done = subprocess.run([path, "--version"], capture_output=True, timeout=5)
                raw = (done.stdout or done.stderr or b"").decode("utf-8", "replace").strip()
                version = raw.splitlines()[0][:80] if raw else "已安装"
            except Exception:  # noqa: BLE001
                version = "已安装"
        system_commands.append({
            "name": cmd,
            "desc": desc,
            "installed": bool(path),
            "path": path,
            "version": version,
            "install_hint": "" if path else hint,
        })

    missing_required = [d for d in python_deps if d["required"] and not d["installed"]]
    missing_optional = [d for d in python_deps if not d["required"] and not d["installed"]]
    missing_cmds = [c for c in system_commands if not c["installed"]]

    return {
        "success": True,
        "deps": {
            "python_version": platform.python_version(),
            "os": platform.system() + " " + platform.release(),
            "platform": platform.platform(),
            "python_deps": python_deps,
            "system_commands": system_commands,
            "missing_required": len(missing_required),
            "missing_optional": len(missing_optional),
            "missing_commands": len(missing_cmds),
            "all_required_ok": not missing_required,
            "pydeps_dir": extra,
        },
        "integrity": _pack_integrity(),
        "generated_at": int(time.time()),
    }


def _pack_integrity() -> Dict[str, Any]:
    """包完整性：只看「少了就跑不起来」的那几个文件，用包内相对路径报。"""
    required = (
        "pack.json",
        "src/architecture/libertas/network/http_service/app.py",
        "interface/web/mrhua/index.html",
        "interface/console/shell/app-shell.js",
    )
    try:
        from libertas.workspace import pack

        root = pack.root()
    except Exception:  # noqa: BLE001
        return {"intact": False, "missing_files": list(required), "root": ""}
    missing = [rel for rel in required if not (root / rel).is_file()]
    return {"intact": not missing, "missing_files": missing, "root": str(root)}


@router.post("/system/install_dep")
async def system_install_dep(request: Request):
    """补一个 Python 依赖：装进包自己的 pydeps，不碰系统 Python。

    只允许自检清单里的包 —— 这个接口不该变成「远程传什么就装什么」的通道。
    """
    runtime = _runtime(request)
    if runtime.user_by_token(request.cookies.get("libertas_session", "")) is None:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    try:
        payload = await request.json()
    except Exception:  # noqa: BLE001
        payload = {}
    pip_name = str(payload.get("pip_name") or "").strip()
    hit = next((row for row in _CHECK_PY if row[2].lower() == pip_name.lower()), None)
    if hit is None:
        return JSONResponse({"success": False, "error": "不在自检清单里，拒绝安装"}, status_code=400)
    module, _name, spec, _desc, _required = hit

    from libertas.tools.legacy_tools.tool_installer import pydeps as store

    done = store.install(spec)
    state = store.status(module)
    ok = bool(done.get("ok")) and bool(state.get("installed"))
    if ok:
        return {
            "success": True,
            "message": "%s 已装进 %s" % (spec, store.directory()),
            "version": state.get("version", ""),
        }
    raw = str(done.get("output", "")) or str(state.get("error", "")) or "未拿到输出"
    suggestion = "可以手动执行：pip install --target <pack-data>/pydeps %s" % spec
    if store.looks_blocked(raw):
        suggestion = ("本机安全软件拦下了这个包的文件。要用就把 %s 加进排除项，"
                      "或换台机器装；包本身不受影响。" % store.directory())
    return {"success": False, "error": raw, "suggestion": suggestion}
