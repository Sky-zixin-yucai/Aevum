"""身份认证：注册、登录、本机验证码、激活、子用户。

页面契约（interface/console/shell/app-shell.js）：
  POST /api/auth/send_code   {email, phone, purpose}      -> {success, code, expires_in}
  POST /api/auth/register    {email, phone, password, verification_code}
                                                          -> {success, message, username, license_key, activation_code}
  POST /api/auth/login       {username, password}         -> {success, username}
  POST /api/auth/local_code  {username}                   -> {success, code}
  POST /api/auth/local_login {username, code}             -> {success, username}
  GET  /api/auth/status                                   -> {success, has_account, authenticated, activated, info}
"""

from __future__ import annotations

from typing import Any, Dict, Optional

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from ..runtime import SESSION_COOKIE
from . import records as record_store

router = APIRouter(prefix="/api/auth", tags=["auth"])


def _runtime(request: Request):
    return request.app.state.runtime


def _current_user(request: Request):
    runtime = _runtime(request)
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _attach_session(response, token: str) -> None:
    response.set_cookie(
        SESSION_COOKIE,
        token,
        max_age=86400,
        httponly=True,
        samesite="lax",
        path="/",
    )


async def _json(request: Request) -> Dict[str, Any]:
    try:
        payload = await request.json()
    except Exception:
        return {}
    return payload if isinstance(payload, dict) else {}


@router.get("/status")
async def auth_status(request: Request):
    runtime = _runtime(request)
    user = _current_user(request)
    info = runtime.auth.get_info()
    return {
        "success": True,
        "has_account": bool(runtime.auth.has_main_account()),
        "authenticated": user is not None,
        "activated": bool(info.get("activated")),
        "info": {
            "identity_id": info.get("identity_id", ""),
            "username": user.username if user else info.get("username", ""),
            "email": info.get("email", ""),
            "phone": info.get("phone", ""),
            "tier": info.get("tier", "free"),
            "ability_value": info.get("ability_value", 0),
            "contribution_score": info.get("contribution_score", 0),
            "tasks_completed": info.get("tasks_completed", 0),
            "created_at": info.get("created_at", ""),
            "license_key": info.get("license_key", ""),
            "activation_code": info.get("activation_code", ""),
            "features": info.get("features", []),
        },
    }


@router.post("/send_code")
async def send_code(request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    result = runtime.auth.send_verification_code(
        email=str(payload.get("email") or "").strip(),
        phone=str(payload.get("phone") or "").strip(),
        purpose=str(payload.get("purpose") or "register"),
    )
    if not result.get("success"):
        return JSONResponse({"success": False, "error": result.get("message", "发送失败")}, status_code=400)
    return {
        "success": True,
        "code": result.get("code", ""),
        "expires_in": result.get("expires_in", 600),
        "message": result.get("message", ""),
    }


@router.post("/register")
async def register(request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    email = str(payload.get("email") or "").strip()
    phone = str(payload.get("phone") or "").strip()
    password = str(payload.get("password") or "")
    verification_code = str(payload.get("verification_code") or "").strip()

    if not email and not phone:
        return JSONResponse({"success": False, "error": "请填写邮箱或手机号"}, status_code=400)
    if len(password) < 6:
        return JSONResponse({"success": False, "error": "密码至少 6 个字符"}, status_code=400)

    verified = runtime.auth.verify_code(email, phone, verification_code, "register")
    if not verified.get("success"):
        return JSONResponse(
            {"success": False, "error": verified.get("message", "验证码校验失败")}, status_code=400
        )

    license_info = runtime.auth.generate_license(email=email, phone=phone)
    username = license_info["username"]
    user, message = runtime.users.register(username, password, email=email, phone=phone)
    if user is None:
        # 用户库写入失败就把刚发的许可证撤回，避免出现“有证无账号”的空档
        runtime.auth._licenses.pop(license_info["license_key"], None)
        runtime.auth._save()
        return JSONResponse({"success": False, "error": message}, status_code=400)

    license_record = runtime.auth._licenses.get(license_info["license_key"], {})
    license_record["password_hash"] = f"pbkdf2${getattr(user, 'salt', '')}${getattr(user, 'password_hash', '')}"
    runtime.auth._save()

    return {
        "success": True,
        "message": "主账户已创建，请保存许可证与激活码",
        "username": username,
        "license_key": license_info["license_key"],
        "activation_code": license_info["activation_code"],
        "identity_id": license_info["identity_id"],
    }


@router.post("/login")
async def login(request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    username = str(payload.get("username") or "").strip()
    password = str(payload.get("password") or "")
    ip = request.client.host if request.client else ""
    session, message = runtime.users.login(
        username,
        password,
        ip=ip,
        user_agent=request.headers.get("user-agent", ""),
    )
    if session is None:
        # 失败也留痕：这是「暴力破解」告警唯一的数据源，界面上不写这条，
        # 那条规则就永远是「已保存但不会响」。
        record_store.append_record(
            source="身份认证", kind="auth_failed", title=f"登录失败：{username or '(空用户名)'}",
            status="error", command="POST /api/auth/login", target=ip,
            tags=["auth", "login_failed"], raw=message,
        )
        return JSONResponse({"success": False, "error": message}, status_code=401)
    response = JSONResponse({"success": True, "username": username})
    _attach_session(response, session.token)
    return response


@router.post("/local_code")
async def local_code(request: Request):
    """本机验证码：码只在本机生成并直接回显，不经过邮件/短信。"""
    runtime = _runtime(request)
    payload = await _json(request)
    username = str(payload.get("username") or "").strip()
    if not username:
        return JSONResponse({"success": False, "error": "请先填写用户名"}, status_code=400)
    if runtime.users.get_user(username) is None:
        return JSONResponse({"success": False, "error": "本机没有该用户"}, status_code=404)
    code = runtime.issue_local_code(username)
    return {"success": True, "code": code, "expires_in": 300}


@router.post("/local_login")
async def local_login(request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    username = str(payload.get("username") or "").strip()
    code = str(payload.get("code") or "").strip()
    user = runtime.users.get_user(username)
    if user is None:
        return JSONResponse({"success": False, "error": "本机没有该用户"}, status_code=404)
    if not runtime.check_local_code(username, code):
        return JSONResponse({"success": False, "error": "验证码错误或已过期"}, status_code=401)
    session = runtime.issue_session(
        user,
        ip=request.client.host if request.client else "",
        user_agent=request.headers.get("user-agent", ""),
    )
    response = JSONResponse({"success": True, "username": user.username})
    _attach_session(response, session.token)
    return response


@router.post("/logout")
async def logout(request: Request):
    runtime = _runtime(request)
    token = request.cookies.get(SESSION_COOKIE, "")
    if token:
        try:
            runtime.users.logout(token)
        except Exception:
            pass
    response = JSONResponse({"success": True})
    response.delete_cookie(SESSION_COOKIE, path="/")
    return response


@router.post("/activate")
async def activate(request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    result = runtime.auth.activate(
        license_key=str(payload.get("license_key") or "").strip(),
        activation_code=str(payload.get("activation_code") or "").strip(),
    )
    status_code = 200 if result.get("success") else 400
    return JSONResponse(result, status_code=status_code)


@router.post("/recover")
async def recover(request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    result = runtime.auth.recover_account(
        email=str(payload.get("email") or "").strip(),
        phone=str(payload.get("phone") or "").strip(),
    )
    if not result.get("success"):
        return JSONResponse({"success": False, "error": result.get("message", "找回失败")}, status_code=400)
    return {"success": True, "code": result.get("code", ""), "message": result.get("message", "")}


@router.post("/reset")
async def reset(request: Request):
    """重置 = 删除账户（0.1.5 语义）；要求邮箱+手机号+当前密码。"""
    runtime = _runtime(request)
    payload = await _json(request)
    email = str(payload.get("email") or "").strip()
    phone = str(payload.get("phone") or "").strip()
    password = str(payload.get("password") or "")

    def _verify(value: str) -> bool:
        user = runtime.users.get_user(email) if email else None
        if user is None:
            for candidate in runtime.users.list_users():
                if getattr(candidate, "email", "") == email:
                    user = candidate
                    break
        if user is None:
            return False
        return bool(user.verify_password(value))

    result = runtime.auth.reset_account(email=email, phone=phone, password=password, verify_password_cb=_verify)
    status_code = 200 if result.get("success") else 400
    return JSONResponse(result, status_code=status_code)


@router.get("/subusers")
async def list_subusers(request: Request):
    runtime = _runtime(request)
    sub_users = runtime.auth.list_sub_users()
    active = runtime.auth.get_active_sub_user()
    return {
        "success": True,
        "sub_users": sub_users,
        "active": {"id": active.get("id"), "name": active.get("name")} if active else None,
    }


@router.post("/subusers")
async def add_subuser(request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    name = str(payload.get("name") or "").strip()
    if not name:
        return JSONResponse({"success": False, "error": "名称不能为空"}, status_code=400)
    user = _current_user(request)
    result = runtime.auth.add_sub_user(name, owner_user_id=user.user_id if user else "")
    return result


@router.post("/subusers/deactivate")
async def deactivate_subuser(request: Request):
    runtime = _runtime(request)
    runtime.auth.set_active_sub_user("")
    return {"success": True}


@router.delete("/subusers/{sid}")
async def delete_subuser(sid: str, request: Request):
    runtime = _runtime(request)
    removed = runtime.auth.delete_sub_user(sid)
    return JSONResponse({"success": bool(removed)}, status_code=200 if removed else 404)


@router.post("/subusers/{sid}/activate")
async def activate_subuser(sid: str, request: Request):
    runtime = _runtime(request)
    ok = runtime.auth.set_active_sub_user(sid)
    return JSONResponse({"success": bool(ok)}, status_code=200 if ok else 404)


@router.put("/subusers/{sid}/identity")
async def update_subuser_identity(sid: str, request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    identity = payload.get("identity")
    if not isinstance(identity, dict):
        return JSONResponse({"success": False, "error": "identity 必须是对象"}, status_code=400)
    ok = runtime.auth.update_sub_user_identity(sid, identity)
    return JSONResponse({"success": bool(ok)}, status_code=200 if ok else 404)
