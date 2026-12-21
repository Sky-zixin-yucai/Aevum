"""MrHua 本地 HTTP 网关。

把 Libertas 应用层暴露成本地 HTTP 服务，并把 ``interface/web/mrhua`` 页面与
它依赖的 ``interface/console``、``engine/legacy/orb`` 一起伺服出去。
"""

from .app import create_app
from .runtime import ServiceRuntime, find_repo_root

__all__ = ["create_app", "ServiceRuntime", "find_repo_root"]
