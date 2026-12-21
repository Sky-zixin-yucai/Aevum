# http_service：MrHua 本地网关

给 `interface/web/mrhua` 页面提供本地 HTTP 出口，并把请求翻到 Libertas 的应用层。
本目录只做“传输与翻译”，不放业务：身份在 `libertas/identity`，对话在
`libertas/application/conversation.py`，工具在 `libertas/tools`。

## 启动

```powershell
python mrhua.py serve          # 仓库根，Windows 与 macOS 同一条命令
python mrhua.py check          # 起不来时先跑这个：解释器、依赖、数据目录、配置路径、端口
```

`mrhua.py` 只是把 `src/architecture` 放进 import 路径再调本包，参数
`--host` / `--port` / `--data-dir` / `--open` / `--reload` 见 `python mrhua.py serve -h`。
等价的底层写法（需要在 `src/architecture` 下执行）：

```powershell
D:\venv\Scripts\python.exe -m libertas.network.http_service
```

默认监听 `config.yaml` 的 `server.host` / `server.port`（`0.0.0.0:33652`），可用 `--host` / `--port` 覆盖。

页面入口：`http://127.0.0.1:33652/interface/web/mrhua/`
接口文档：`http://127.0.0.1:33652/api/docs`

静态根是**仓库根**：页面用 `/interface/...`、`/engine/...` 绝对路径取脚本，
所以只挂载 `interface/` 与 `engine/` 两个目录，不对外暴露整个仓库。

## 已接线的接口

| 端点 | 落点 |
| --- | --- |
| `GET /api/status`、`/api/system/status` | `ApplicationState.snapshot()` + 记忆统计 |
| `GET /api/current_user` | 会话 cookie `libertas_session` → `UserManager.validate_session` |
| `GET /api/auth/status` | `AuthManager.get_info()` + 会话状态 |
| `POST /api/auth/send_code` | `AuthManager.send_verification_code`（本机回显验证码） |
| `POST /api/auth/register` | 校验验证码 → `AuthManager.generate_license` → `UserManager.register` |
| `POST /api/auth/login`、`/logout` | `UserManager.login` / `logout` |
| `POST /api/auth/local_code`、`/local_login` | 进程内本机验证码（5 分钟） |
| `POST /api/auth/activate` | `AuthManager.activate` |
| `POST /api/auth/recover`、`/reset` | `AuthManager.recover_account` / `reset_account` |
| `GET/POST/DELETE/PUT /api/auth/subusers*` | `AuthManager` 子用户与身份档案 |
| `POST /api/chat/stream_token` | `LibertasSystem.handle()`，SSE 吐 `chunk` / `done` |
| `GET /api/capabilities` | 只报真正接上的窗口：`identity`、`chat`、`status` |
| `GET/POST /api/settings`、`/api/settings/reset` | 外观项落 `data_dir/ui/settings.json`；运行时项只读 |
| `GET/POST /api/prompt/config` | 人格/场景/自定义指令落 `data_dir/ui/prompt.json` |
| `GET /api/tools`、`/api/native/tools` | `ToolLibrary`（当前为空列表） |
| `POST /api/loop/subscribe`、`GET /api/loop/confirm`、`/unsubscribe`、`POST /api/loop/visit` | `UserManager` 的回路订阅表（`data_dir/loop/loop.db`） |
| `POST /api/errors/report` | 写一条 warn 日志 |

**未接线的一律 501**：`/api/{path}` 兜底返回
`{"success": false, "code": "NOT_WIRED", ...}`，窗口只会显示一条明确错误，
不会整页崩。`/api` 之外的路径交给静态文件。

## 刻意没做的事

- 不接云端模型：对话走 `ConversationService` 的本地规则回复，`model_mode`
  报的就是“规则模式”。
- 不伪造端点：前端 391 个 `/api/*` 只接了上表这些，其余保持 501，等逐窗接。
- 不在 `interface/` 里写业务：`interface/README.md` 规定那里只显示。

## 自验

```powershell
D:\venv\Scripts\python.exe D:\Aevum\.excluded\test_http_service.py
```

该脚本用临时数据目录跑注册 → 登录 → 激活 → 对话 → 子用户 → 订阅 → 设置
全流程，不写 `D:\LibertasData`。
