"""插件窗口的后端：把「装东西」这件事接到文件系统上。

前端 `interface/console/shell/app-shell.js` 里这套窗口早已写好（12 个调用），
但后端一条路由都没有，点任何一个按钮都是 501。这个文件按前端既有契约补齐，
不改前端一个字符。

三种东西放在同一个列表里，各自有各自的老家，不混：

1. **内置插件**：`libertas/plugins/<类别>/<名字>/plugin.py`，随包发布、只读，
   状态只有「已加载 / 加载出错」两种，不给删、不给改、不给发布。
2. **用户插件**：`<pack-data>/plugins/<名字>.py`，一个文件一个插件，必须提供
   `register(registry)`；`.py.disabled` 就是禁用。按「重载」才真正进注册表，
   本文件不偷偷执行任何代码。
3. **内容包**：`<pack-data>/content/<名字>.json`（只读使用，见
   `foundation/optional_content.py`）。它没有「禁用」这回事——删了就是没有。
   待安装区是 `<pack-data>/plugin-inbox/`：丢进一个 json，它出现在「插件市场」，
   点安装才进 content。

「发布 / 请求代码」这两条依赖广域网，现在没有远端，接口如实说明原因，
不假装成功。
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import sys
import time
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation import optional_content
from libertas.workspace import pack as pack_mod

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["plugins"])

_CATEGORY_LABEL = {
    "web": "Web",
    "network": "网络",
    "encoding": "编码",
    "analysis": "分析",
    "utility": "工具",
}

_NAME_RE = re.compile(r"^[A-Za-z0-9_\-\u4e00-\u9fa5][A-Za-z0-9_\-\u4e00-\u9fa5.]{0,63}$")

_USER_PLUGIN_TEMPLATE = '''"""__DESC__"""

# 一个插件就是一个文件，必须提供 register(registry)，里面注册工具：
#   registry.register_tool("工具名", 函数, params={...}, category="分类", desc="说明")
# 保存后在「插件」窗口点「🔄 重载」才会被加载；禁用靠文件名后缀 .disabled。


def hello(name="world"):
    return {"message": "hello " + str(name)}


def register(registry):
    registry.register_tool(
        "hello",
        hello,
        params={"name": "要打招呼的对象"},
        category="__CATEGORY__",
        desc="__DESC__",
    )
'''

_loaded_modules: Dict[str, Any] = {}
_load_errors: Dict[str, str] = {}


# ---------------------------------------------------------------- 路径


def _data_dir() -> Path:
    return pack_mod.data_dir()


def _plugins_dir() -> Path:
    return _data_dir() / "plugins"


def _inbox_dir() -> Path:
    return _data_dir() / "plugin-inbox"


def _content_dir() -> Path:
    return optional_content.directory()


def _builtin_root() -> Path:
    return Path(__file__).resolve().parents[3] / "plugins"


def _ensure(path: Path) -> Path:
    try:
        path.mkdir(parents=True, exist_ok=True)
    except Exception:
        pass
    return path


def _safe_name(raw: str) -> Optional[str]:
    name = (raw or "").strip()
    if not name or not _NAME_RE.match(name) or ".." in name:
        return None
    return name


def _docstring_first_line(text: str) -> str:
    match = re.search(r'^\s*(?:#![^\n]*\n)?\s*(?:"""|\'\'\')(.*?)(?:"""|\'\'\')', text, re.S)
    if not match:
        return ""
    body = " ".join(line.strip() for line in match.group(1).splitlines() if line.strip())
    return body[:120]


# ---------------------------------------------------------------- 内置插件


def _builtin_rows() -> List[Dict[str, Any]]:
    root = _builtin_root()
    rows: List[Dict[str, Any]] = []
    if not root.exists():
        return rows
    for category_dir in sorted(root.iterdir()):
        if not category_dir.is_dir() or category_dir.name.startswith("_"):
            continue
        if category_dir.name not in _CATEGORY_LABEL:
            continue
        for plugin_dir in sorted(category_dir.iterdir()):
            entry = plugin_dir / "plugin.py"
            if not entry.is_file():
                continue
            try:
                text = entry.read_text(encoding="utf-8", errors="replace")
            except Exception as exc:
                rows.append({"name": plugin_dir.name, "status": "error", "error": str(exc)})
                continue
            rows.append({
                "name": plugin_dir.name,
                "version": "",
                "category": _CATEGORY_LABEL[category_dir.name],
                "is_builtin": True,
                "kind": "builtin",
                "status": "loaded",
                "desc": _docstring_first_line(text),
                "author": "Libertas",
                "path": str(entry),
            })
    return rows


# ---------------------------------------------------------------- 用户插件


def _user_plugin_files() -> List[Tuple[str, Path, bool]]:
    """返回 (名字, 路径, 是否启用)。"""
    found: List[Tuple[str, Path, bool]] = []
    base = _plugins_dir()
    if not base.exists():
        return found
    for entry in sorted(base.iterdir()):
        if not entry.is_file():
            continue
        if entry.name.endswith(".py.disabled"):
            found.append((entry.name[: -len(".py.disabled")], entry, False))
        elif entry.name.endswith(".py"):
            found.append((entry.name[: -len(".py")], entry, True))
    return found


def _user_rows() -> List[Dict[str, Any]]:
    rows: List[Dict[str, Any]] = []
    for name, path, enabled in _user_plugin_files():
        row: Dict[str, Any] = {
            "name": name,
            "version": "",
            "category": "本地",
            "is_builtin": False,
            "kind": "user",
            "status": "disabled" if not enabled else "loaded",
            "desc": "",
            "author": "",
            "path": str(path),
        }
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
            row["desc"] = _docstring_first_line(text)
            row["bytes"] = len(text.encode("utf-8"))
        except Exception as exc:
            row["status"] = "error"
            row["error"] = str(exc)
            rows.append(row)
            continue
        if name in _load_errors:
            row["status"] = "error"
            row["error"] = _load_errors[name]
        elif enabled and name in _loaded_modules:
            row["desc"] = (row["desc"] + " · 已加载").strip(" ·")
        rows.append(row)
    return rows


def _load_user_plugin(name: str, path: Path) -> Tuple[bool, str]:
    """把一个用户插件读进来并让它 register 到全局注册表。"""
    try:
        source = path.read_text(encoding="utf-8")
    except Exception as exc:
        return False, f"读取失败: {exc}"
    module_name = "libertas_user_plugin_" + re.sub(r"[^0-9A-Za-z_]", "_", name)
    module = type(sys)(module_name)
    module.__file__ = str(path)
    try:
        code = compile(source, str(path), "exec")
        exec(code, module.__dict__)  # noqa: S102 - 这是插件系统的本意，路径受限于 plugins 目录
    except BaseException as exc:  # noqa: BLE001
        return False, f"加载失败: {exc}"
    register = getattr(module, "register", None)
    if not callable(register):
        return False, "缺少 register(registry)"
    try:
        from libertas import plugins as plugin_pkg

        registry = plugin_pkg.get_registry()
        register(registry)
    except Exception as exc:  # noqa: BLE001
        return False, f"注册失败: {exc}"
    _loaded_modules[name] = module
    _load_errors.pop(name, None)
    return True, ""


def _unload_user_plugin(name: str) -> None:
    _loaded_modules.pop(name, None)
    module_name = "libertas_user_plugin_" + re.sub(r"[^0-9A-Za-z_]", "_", name)
    sys.modules.pop(module_name, None)


# ---------------------------------------------------------------- 内容包


def _content_rows() -> List[Dict[str, Any]]:
    rows: List[Dict[str, Any]] = []
    for item in optional_content.listing():
        name = str(item.get("name") or "")
        size = int(item.get("bytes") or 0)
        manifest = optional_content.manifest_of(name) if name else {}
        desc_bits = ["内容包", "%d B" % size]
        if item.get("has_manifest"):
            source = str(manifest.get("source") or "").strip()
            if source:
                desc_bits.append("来源 " + source)
        rows.append({
            "name": name,
            "version": str(manifest.get("version") or ""),
            "category": "内容包",
            "is_builtin": False,
            "kind": "content",
            "status": "loaded",
            "desc": " · ".join(desc_bits),
            "author": str(manifest.get("author") or ""),
            "bytes": size,
            "sha256": str(item.get("sha256") or ""),
            "has_manifest": bool(item.get("has_manifest")),
        })
    return rows


def _inbox_items() -> List[Dict[str, Any]]:
    base = _inbox_dir()
    items: List[Dict[str, Any]] = []
    if not base.exists():
        return items
    now = time.time()
    for entry in sorted(base.iterdir()):
        if not entry.is_file() or not entry.name.endswith(".json"):
            continue
        try:
            raw = entry.read_bytes()
        except Exception:
            continue
        stem = entry.name[: -len(".json")]
        packed = False
        description = ""
        version = ""
        author = ""
        try:
            parsed = json.loads(raw.decode("utf-8"))
            if isinstance(parsed, dict):
                meta = parsed.get("manifest") if isinstance(parsed.get("manifest"), dict) else {}
                description = str(meta.get("description") or parsed.get("description") or "")
                version = str(meta.get("version") or parsed.get("version") or "")
                author = str(meta.get("author") or parsed.get("author") or "")
            packed = True
        except Exception:
            packed = False
        items.append({
            "id": stem,
            "filename": entry.name,
            "version": version,
            "description": description,
            "author": author,
            "downloads": 0,
            "time_str": time.strftime("%Y-%m-%d %H:%M", time.localtime(entry.stat().st_mtime)),
            "code_size": len(raw),
            "pending_install": packed,
            "age_hours": round((now - entry.stat().st_mtime) / 3600, 1),
        })
    return items


# ---------------------------------------------------------------- 通用


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _guard(request: Request) -> Optional[JSONResponse]:
    if _current_user(request) is None:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    return None


def _ok(payload: Dict[str, Any]) -> JSONResponse:
    body = {"success": True}
    body.update(payload)
    return JSONResponse(body)


def _fail(error: str, **extra: Any) -> JSONResponse:
    body = {"success": False, "error": error}
    body.update(extra)
    return JSONResponse(body)


def _content_effect() -> Dict[str, Any]:
    """在本进程里问一句「现在用得上吗」，别让用户自己猜生效没生效。"""
    effect: Dict[str, Any] = {}
    try:
        from libertas.security import payload_templates as payload_tpl
        from libertas.security import waf_table

        effect["waf_table"] = waf_table.available()
        effect["payload_templates"] = payload_tpl.available()
    except Exception as exc:  # noqa: BLE001
        effect["error"] = str(exc)
    return effect


# ---------------------------------------------------------------- 路由


@router.get("/plugins/list")
def plugins_list(request: Request):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    rows = _builtin_rows() + _user_rows() + _content_rows()
    return _ok({
        "plugins": rows,
        "count": len(rows),
        "dir": str(_ensure(_plugins_dir())),
        "content_dir": str(_ensure(_content_dir())),
        "inbox_dir": str(_ensure(_inbox_dir())),
        "loaded": sorted(_loaded_modules.keys()),
    })


@router.get("/plugins/market")
def plugins_market(request: Request):
    """待安装区：本机 plugin-inbox 里的包。

    真正的远端市场要等广域网接线，这里不编造条目。
    """
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    items = _inbox_items()
    return _ok({
        "plugins": items,
        "count": len(items),
        "source": "local-inbox",
        "note": "本地待安装区（<pack-data>/plugin-inbox）。远端市场依赖广域网接口，尚未接线。",
        "inbox_dir": str(_ensure(_inbox_dir())),
    })


@router.get("/plugins/read/{name}")
def plugins_read(request: Request, name: str):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    safe = _safe_name(name)
    if not safe:
        return _fail("插件名不合法")

    user_path = _plugins_dir() / (safe + ".py")
    disabled_path = _plugins_dir() / (safe + ".py.disabled")
    for candidate in (user_path, disabled_path):
        if candidate.is_file():
            return _ok({"name": safe, "code": candidate.read_text(encoding="utf-8", errors="replace"),
                        "kind": "user", "editable": True})

    builtin_root = _builtin_root()
    for category_dir in builtin_root.glob("*"):
        entry = category_dir / safe / "plugin.py"
        if entry.is_file():
            return _ok({"name": safe, "code": entry.read_text(encoding="utf-8", errors="replace"),
                        "kind": "builtin", "editable": False})

    if optional_content.path_of(safe).is_file():
        data = optional_content.load(safe)
        text = json.dumps(data, ensure_ascii=False, indent=2) if data is not None else ""
        return _ok({"name": safe, "code": text, "kind": "content", "editable": False,
                    "note": "内容包是数据，不在这里改；要换就重新导入一份"})

    return _fail("找不到这个插件或内容包", name=safe)


@router.post("/plugins/reload")
def plugins_reload(request: Request):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    loaded: List[str] = []
    errors: Dict[str, str] = {}
    for name, path, enabled in _user_plugin_files():
        if not enabled:
            _unload_user_plugin(name)
            continue
        ok, message = _load_user_plugin(name, path)
        if ok:
            loaded.append(name)
        else:
            errors[name] = message
            _load_errors[name] = message
    return _ok({"loaded": loaded, "errors": errors, "dir": str(_plugins_dir())})


@router.post("/plugins/create")
async def plugins_create(request: Request):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    name = _safe_name(str(payload.get("name") or ""))
    if not name:
        return _fail("插件名不合法（字母/数字/下划线/中文，别带路径）")
    target = _ensure(_plugins_dir()) / (name + ".py")
    if target.exists() or (_plugins_dir() / (name + ".py.disabled")).exists():
        return _fail("同名插件已存在")
    code = (_USER_PLUGIN_TEMPLATE
            .replace("__DESC__", str(payload.get("description") or ("%s 插件" % name)))
            .replace("__CATEGORY__", str(payload.get("category") or "通用")))
    try:
        target.write_text(code, encoding="utf-8", newline="\n")
    except Exception as exc:
        return _fail(f"写入失败: {exc}")
    return _ok({"name": name, "code": code, "path": str(target)})


@router.post("/plugins/save")
async def plugins_save(request: Request):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    name = _safe_name(str(payload.get("name") or ""))
    code = payload.get("code")
    if not name or not isinstance(code, str):
        return _fail("缺少插件名或代码")
    try:
        compile(code, "%s.py" % name, "exec")  # 先过语法，坏代码不落盘
    except SyntaxError as exc:
        return _fail(f"语法错误：第 {exc.lineno} 行 {exc.msg}")
    target = _ensure(_plugins_dir()) / (name + ".py")
    try:
        target.write_text(code, encoding="utf-8", newline="\n")
    except Exception as exc:
        return _fail(f"写入失败: {exc}")
    _unload_user_plugin(name)
    _load_errors.pop(name, None)
    return _ok({"name": name, "path": str(target), "note": "已保存；点「🔄 重载」后生效"})


@router.post("/plugins/toggle/{name}")
def plugins_toggle(request: Request, name: str):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    safe = _safe_name(name)
    if not safe:
        return _fail("插件名不合法")
    enabled_path = _plugins_dir() / (safe + ".py")
    disabled_path = _plugins_dir() / (safe + ".py.disabled")
    try:
        if enabled_path.is_file():
            enabled_path.rename(disabled_path)
            _unload_user_plugin(safe)
            return _ok({"name": safe, "enabled": False})
        if disabled_path.is_file():
            disabled_path.rename(enabled_path)
            return _ok({"name": safe, "enabled": True, "note": "已启用；点「🔄 重载」后进注册表"})
    except Exception as exc:
        return _fail(f"切换失败: {exc}")
    if optional_content.path_of(safe).is_file():
        return _fail("内容包没有启用/禁用：它随用随读，不用就删掉")
    return _fail("找不到这个插件")


@router.delete("/plugins/delete/{name}")
def plugins_delete(request: Request, name: str):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    safe = _safe_name(name)
    if not safe:
        return _fail("插件名不合法")
    for candidate in (_plugins_dir() / (safe + ".py"), _plugins_dir() / (safe + ".py.disabled")):
        if candidate.is_file():
            try:
                candidate.unlink()
            except Exception as exc:
                return _fail(f"删除失败: {exc}")
            _unload_user_plugin(safe)
            _load_errors.pop(safe, None)
            return _ok({"name": safe, "removed": "plugin"})
    target = optional_content.path_of(safe)
    if target.is_file():
        removed = []
        try:
            target.unlink()
            removed.append(target.name)
        except Exception as exc:
            return _fail(f"删除失败: {exc}")
        side = optional_content.directory() / (safe + ".manifest.json")
        if side.is_file():
            try:
                side.unlink()
                removed.append(side.name)
            except Exception:
                pass
        return _ok({"name": safe, "removed": "content", "files": removed,
                    "effect": _content_effect()})
    if list(_builtin_root().glob("*/%s/plugin.py" % safe)):
        return _fail("内置插件随包发布，不能删")
    return _fail("找不到这个插件")


@router.post("/plugins/install")
async def plugins_install(request: Request):
    """从待安装区把一个包装进内容目录：校验 JSON → 写 manifest。"""
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    ident = str(payload.get("id") or "").strip()
    safe = _safe_name(ident)
    if not safe:
        return _fail("包标识不合法")
    source = _inbox_dir() / (safe + ".json")
    if not source.is_file():
        return _fail("待安装区里没有这个包", id=safe)
    try:
        raw = source.read_bytes()
    except Exception as exc:
        return _fail(f"读取失败: {exc}")
    try:
        parsed = json.loads(raw.decode("utf-8"))
    except Exception as exc:
        return _fail(f"不是合法 JSON，拒绝安装：{exc}")
    target = _ensure(_content_dir()) / (safe + ".json")
    if target.is_file():
        return _fail("同名内容包已存在，先删掉旧的再装", id=safe)
    try:
        target.write_bytes(raw)
    except Exception as exc:
        return _fail(f"写入失败: {exc}")
    digest = hashlib.sha256(raw).hexdigest()
    manifest = {
        "name": safe,
        "sha256": digest,
        "bytes": len(raw),
        "source": "plugin-inbox/" + source.name,
        "installed_at": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "shape": "dict" if isinstance(parsed, dict) else "list",
    }
    try:
        (_content_dir() / (safe + ".manifest.json")).write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
    except Exception:
        pass
    try:
        source.unlink()
    except Exception:
        pass
    shape = manifest["shape"]
    detail = ""
    if isinstance(parsed, dict):
        detail = "键: " + ", ".join(list(parsed.keys())[:6])
    elif isinstance(parsed, list):
        detail = "条目 %d 个" % len(parsed)
    # 装完立刻在本进程里问一句「用得上吗」，别让用户自己去猜生效没生效
    effect = _content_effect()
    return _ok({
        "id": safe,
        "message": "已安装 %s（%d B，sha256 %s…，%s，%s）" % (
            safe, len(raw), digest[:12], shape, detail or "无内容"),
        "sha256": digest,
        "bytes": len(raw),
        "effect": effect,
    })


@router.post("/plugins/publish")
async def plugins_publish(request: Request):
    """发布：远端还没有（广域网未接线），先如实导出到本机待安装区。"""
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    raw_name = str(payload.get("filename") or "").strip()
    stem = raw_name
    for suffix in (".py.disabled", ".py"):
        if stem.endswith(suffix):
            stem = stem[: -len(suffix)]
            break
    safe = _safe_name(stem)
    if not safe:
        return _fail("插件名不合法")
    source = _plugins_dir() / (safe + ".py")
    if not source.is_file():
        source = _plugins_dir() / (safe + ".py.disabled")
    if not source.is_file():
        return _fail("只能发布本机用户插件（内置/内容包不走这条路）")
    try:
        code = source.read_text(encoding="utf-8", errors="replace")
    except Exception as exc:
        return _fail(f"读取失败: {exc}")
    bundle = {
        "manifest": {
            "name": safe,
            "version": str(payload.get("version") or "1.0.0"),
            "description": _docstring_first_line(code),
            "author": "",
            "published_at": time.strftime("%Y-%m-%dT%H:%M:%S"),
        },
        "code": code,
    }
    target = _ensure(_inbox_dir()) / (safe + ".json")
    try:
        target.write_text(json.dumps(bundle, ensure_ascii=False, indent=2), encoding="utf-8")
    except Exception as exc:
        return _fail(f"写入失败: {exc}")
    return _ok({
        "message": "已导出到本机待安装区（%s）。远端市场要等广域网接线，届时改成真发送。" % target.name,
        "path": str(target),
    })


@router.post("/plugins/request")
async def plugins_request(request: Request):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    return _fail("远端市场还没接线（/api/wan/* 全是 501）：现在只能安装本机 plugin-inbox 里的包")


@router.get("/plugins/dir")
def plugins_dir(request: Request):
    blocked = _guard(request)
    if blocked is not None:
        return blocked
    target = _ensure(_plugins_dir())
    opened = False
    if os.name == "nt":
        try:
            os.startfile(str(target))  # noqa: S606 - 本地桌面应用，按钮就是「打开目录」
            opened = True
        except Exception:
            opened = False
    return _ok({"dir": str(target), "opened": opened,
                "content_dir": str(_ensure(_content_dir())),
                "inbox_dir": str(_ensure(_inbox_dir()))})
