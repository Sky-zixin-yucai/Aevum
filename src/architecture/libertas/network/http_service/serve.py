"""启动入口：python -m libertas.network.http_service

默认地址取 config.yaml 的 ``server.host`` / ``server.port``（0.0.0.0:33652），
命令行可以用 --host / --port 覆盖。
"""

from __future__ import annotations

import argparse
import sys
from typing import List, Optional

from libertas.foundation.config import config

from .app import create_app
from .runtime import find_repo_root


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(prog="libertas.http_service", description="MrHua 本地网关")
    parser.add_argument("--host", default=config.get("server.host", "127.0.0.1"))
    parser.add_argument("--port", type=int, default=int(config.get("server.port", 33652)))
    parser.add_argument("--reload", action="store_true", help="开发用，改动自动重载")
    args = parser.parse_args(argv)

    import uvicorn

    app = create_app()
    app.state.port = args.port
    holder = {}

    def _request_shutdown() -> None:
        server = holder.get("server")
        if server is not None:
            server.should_exit = True

    app.state.shutdown_hook = _request_shutdown

    repo_root = find_repo_root()
    print(f"[http_service] 仓库根 {repo_root}")
    print(f"[http_service] 页面   http://127.0.0.1:{args.port}/interface/web/mrhua/")
    print(f"[http_service] 文档   http://127.0.0.1:{args.port}/api/docs")

    if args.reload:
        uvicorn.run(
            "libertas.network.http_service.app:create_app",
            factory=True,
            host=args.host,
            port=args.port,
            reload=True,
            log_level="info",
        )
        return 0

    server = uvicorn.Server(
        uvicorn.Config(app, host=args.host, port=args.port, log_level="info", access_log=False)
    )
    holder["server"] = server
    server.run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
