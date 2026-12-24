"""FastAPI 应用：静态页面 + 已接线的 /api。

静态根是仓库根，因为页面用 ``/interface/...``、``/engine/...`` 这种绝对路径
取脚本；只挂载 interface 与 engine 两个目录，不把整个仓库暴露出去。
"""

from __future__ import annotations

from contextlib import asynccontextmanager
from typing import Optional

from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse, RedirectResponse
from fastapi.staticfiles import StaticFiles

from libertas.foundation.terminal import terminal

from .routes import auth, browse, chat, chat_quiet, desk, feeds, feedback, files, inbox, loop, media, memory, netprobe, packinfo, plugins, probe, records, release, rulewriter, sandbox, scope, snapshots, system, tasks, toolinstaller, tools, wan, websearch
from .runtime import ServiceRuntime, find_repo_root

ENTRY_PATH = "/interface/web/mrhua/"


def create_app(runtime: Optional[ServiceRuntime] = None) -> FastAPI:
    @asynccontextmanager
    async def lifespan(app: FastAPI):
        instance = runtime or ServiceRuntime()
        app.state.runtime = instance
        terminal.success(f"MrHua 页面入口 http://127.0.0.1:{app.state.port}{ENTRY_PATH}", "http_service")
        try:
            yield
        finally:
            try:
                instance.system.stop()
            except Exception as exc:
                terminal.warn(f"停止 Libertas 失败: {exc}", "http_service")

    app = FastAPI(
        title="Libertas · MrHua 本地网关",
        version="1.0.0",
        lifespan=lifespan,
        docs_url="/api/docs",
        openapi_url="/api/openapi.json",
    )
    app.state.port = 33652
    app.state.shutdown_hook = None

    repo_root = find_repo_root()
    app.mount("/interface", StaticFiles(directory=str(repo_root / "interface"), html=True), name="interface")
    # follow_symlink 必须开：engine/assets 在本机是指向忽略目录的联接（junction），
    # 里面是体积大、不入库的真实模型。Starlette 默认不跟随符号链接，于是
    # /engine/assets/* 全都是 404，world.html 第一帧就卡在 LOAD FAILED / GLB HTTP 404。
    app.mount("/engine", StaticFiles(directory=str(repo_root / "engine"), html=True, follow_symlink=True), name="engine")

    @app.middleware("http")
    async def same_origin_headers(request: Request, call_next):
        if request.method == "OPTIONS":
            response = JSONResponse({"success": True})
        else:
            response = await call_next(request)
        origin = request.headers.get("origin")
        if origin:
            response.headers["Access-Control-Allow-Origin"] = origin
            response.headers["Access-Control-Allow-Credentials"] = "true"
            response.headers["Access-Control-Allow-Headers"] = "Content-Type"
            response.headers["Access-Control-Allow-Methods"] = "GET,POST,PUT,DELETE,PATCH,OPTIONS"
            response.headers["Vary"] = "Origin"
        # 静态资源强制回源校验：StaticFiles 只给 Last-Modified/ETag，浏览器会按
        # 启发式缓存，改完脚本刷新页面还是跑旧代码。本地网关宁可每次 304。
        if request.url.path.startswith(("/interface/", "/engine/")):
            response.headers["Cache-Control"] = "no-cache, must-revalidate"
        return response

    @app.get("/", include_in_schema=False)
    async def root():
        return RedirectResponse(ENTRY_PATH)

    @app.get("/mrhua", include_in_schema=False)
    @app.get("/mrhua/", include_in_schema=False)
    async def legacy_entry():
        """README 里的旧入口 /mrhua/ 保留成跳转，避免书签失效。"""
        return RedirectResponse(ENTRY_PATH)

    app.include_router(system.router)
    app.include_router(auth.router)
    app.include_router(chat.router)
    app.include_router(chat_quiet.router)
    app.include_router(rulewriter.router)
    app.include_router(loop.router)
    app.include_router(tools.router)
    app.include_router(memory.router)
    app.include_router(memory.alias_router)
    app.include_router(desk.router)
    app.include_router(media.router)
    app.include_router(records.router)
    app.include_router(tasks.router)
    app.include_router(inbox.router)
    app.include_router(files.router)
    app.include_router(netprobe.router)
    app.include_router(toolinstaller.router)
    app.include_router(sandbox.router)
    app.include_router(snapshots.router)
    app.include_router(packinfo.router)
    app.include_router(release.router)
    app.include_router(plugins.router)
    app.include_router(wan.router)
    app.include_router(browse.router)
    # 知识库窗口的「漏洞情报」页签：情报源开关/同步、关键词检索、按编号直查、收藏
    app.include_router(feeds.router)
    # 瞄准镜的接管层：指纹核查、信息流源清单、排序候选行
    app.include_router(scope.router)
    # 对话窗 /联网、浏览器窗搜索框：把本机现成的搜索工具开出去（原来落到 501 兜底）
    app.include_router(websearch.router)
    # 对话窗好评差评、反馈窗口、/反馈：留档到 feedback.jsonl（原来也是 501）
    app.include_router(feedback.router)
    # 只读读取层：扩展路径清单+内容识别、单步带凭据请求（越权用）、证据回看
    app.include_router(probe.router)

    @app.post("/api/system/shutdown")
    async def shutdown(request: Request):
        hook = getattr(request.app.state, "shutdown_hook", None)
        if hook is None:
            return JSONResponse(
                {"success": False, "error": "当前不是由 serve.py 启动，无法自停"},
                status_code=501,
            )
        hook()
        return {"success": True, "message": "服务正在停止"}

    @app.api_route(
        "/api/{path:path}",
        methods=["GET", "POST", "PUT", "DELETE", "PATCH", "OPTIONS"],
        include_in_schema=False,
    )
    async def not_wired(path: str):
        """没接线的端点统一回 501，窗口只会看到一条明确错误，不会整页崩。"""
        return JSONResponse(
            {
                "success": False,
                "code": "NOT_WIRED",
                "error": "这个接口还没有接到 Libertas",
                "endpoint": "/api/" + path,
            },
            status_code=501,
        )

    return app
