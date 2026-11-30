# Libertas API

Libertas 的公开面是 Python 模块 API。旧 Python 监控服务已删除，仓库不再提供 `/api/*` HTTP 入口。

## Python 入口

- `libertas.identity.user.UserManager`：注册、登录、会话、订阅。
- `libertas.identity.auth_manager.AuthManager`：验证码、许可证、子账号。
- `libertas.observability.notifications`：通知中心与邮件通道。
- `libertas.tools.tool_governance`：工具目录、权限与执行。

## HTTP 入口

已移除。原来的 `127.0.0.1:8781` 路由随 `archive/backend-python/monitor` 一起删除，不再作为当前接口。
