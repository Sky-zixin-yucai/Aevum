"""广域网（wanshare）窗口的后端接线。

引擎不在这里：`libertas.tools.legacy_tools.wan_share` 早就有完整实现（MQTT
公共中继、房间+口令、XOR 流加密、presence、文件传输），本文件只做三件事：

1. 把它包成一个进程内单例，数据落点收到包的 `<pack-data>/wan-files`，
   不往用户主目录写东西；
2. 把前端的 15 个调用翻成引擎方法调用，字段名按界面既有渲染对齐；
3. 该快的快（状态/房间/消息直接答），该慢的丢线程（连中继、探 broker），
   不让一次 12 秒的重连把整个 HTTP 服务卡住。

诚实的边界写在每个手法里：MQTT 的房间是主题，不是"服务端建的房间"——
所谓"创建"就是加入一个还没人用的主题，第一个进去的人先有 presence，
没有谁真的"拥有"它。中继连不上时如实回错，不假装已连接。
"""
from __future__ import annotations

import asyncio
import os
import socket
import struct
import time
import uuid
from datetime import datetime
from typing import Any, Dict, Optional

from fastapi import APIRouter, File, Request, UploadFile
from fastapi.responses import FileResponse, JSONResponse

router = APIRouter(prefix="/api/wan", tags=["wan"])

# 前端轮询里会读这个字段来决定"正在自动连接…"的提示，只影响文案。
_AUTO_STATE: Dict[str, str] = {"state": "idle"}

# 与引擎 join_additional_room 订阅的子主题一一对应，退订时要用同一份清单。
_ROOM_SUBTOPICS = (
    "msg", "presence", "file", "release", "release_req", "plugin", "plugin_data",
    "plugin_req", "sync", "whiteboard", "mirror/presence", "mirror/activity",
    "node_status", "node_cmd",
)


def _mqtt_unsubscribe(client, topics) -> bool:
    """最小 MQTT 客户端只会 SUBSCRIBE，退订得自己发一个 UNSUBSCRIBE 包。"""
    if client is None or not getattr(client, "sock", None):
        return False
    try:
        body = struct.pack(">H", client._next_packet_id())
        for topic in topics:
            body += client._encode_string(topic)
        client._send_packet(10, 0x02, body)  # 10 = UNSUBSCRIBE
        return True
    except Exception:
        return False


def _current_user(runtime, request: Request):
    return runtime.user_by_token(request.cookies.get("libertas_session", ""))


def _fail(error: str, status: int = 200) -> JSONResponse:
    return JSONResponse({"success": False, "error": error}, status_code=status)


def _install_file_bridge(share):
    """引擎把文件记在 file_transfers，界面按 messages 渲染，这里补一条消息。

    只在路由层做转接，不改旧引擎（它在版本库之外，改了也没人看得到差异）。
    """
    if getattr(share, "_mrhua_file_bridge", False):
        return share
    original = share._handle_file

    def _handle_file(msg):
        before = len(share.file_transfers)
        original(msg)
        with share._lock:
            for item in share.file_transfers[before:]:
                share.messages.append({
                    "type": "file",
                    "filename": item.get("filename", ""),
                    "size": item.get("size", 0),
                    "nickname": item.get("from_name", ""),
                    "peer_id": item.get("from_id", ""),
                    "timestamp": item.get("timestamp", ""),
                    "direction": "in",
                    "msg_id": uuid.uuid4().hex[:12],
                    "_room_id": msg.get("_room_id") or share.room_id,
                })

    share._handle_file = _handle_file
    share._mrhua_file_bridge = True
    return share


def _engine():
    """进程内唯一的广域网引擎（MQTT 客户端跑在自己的线程里）。"""
    from libertas.tools.legacy_tools.wan_share import get_wan_share
    from libertas.workspace import pack

    share = get_wan_share()
    # 收到的文件落在包自己的数据目录里：删包即删数据，不去污染用户主目录。
    wanted = str(pack.data_dir() / "wan-files")
    if getattr(share, "share_dir", "") != wanted:
        share.share_dir = wanted
        os.makedirs(wanted, exist_ok=True)
    return _install_file_bridge(share)


def _guard(request: Request):
    runtime = request.app.state.runtime
    user = _current_user(runtime, request)
    if user is None:
        return None
    return user


@router.get("/status")
async def wan_status(request: Request):
    user = _guard(request)
    if user is None:
        return _fail("未登录", 401)
    share = _engine()
    data = share.get_status()
    peers = []
    for peer in data.get("peers", []):
        peers.append({
            "peer_id": peer.get("peer_id", ""),
            "nickname": peer.get("nickname", ""),
            "display_name": peer.get("display_name") or peer.get("nickname", ""),
            "role": peer.get("role", "member"),
            "last_seen": peer.get("last_seen", 0),
        })
    # 引擎不认识应用登录态，自己显示名可能是空的；这时用本地账号名顶上，
    # 别让成员列表里出现"用户_aee89f"这种机器名。
    display_name = data.get("display_name") or getattr(user, "username", "") or data.get("nickname", "")
    return {
        "success": True,
        "connected": bool(data.get("connected")),
        "room_id": data.get("room_id", ""),
        "nickname": data.get("nickname", ""),
        "display_name": display_name,
        "username": data.get("username") or getattr(user, "username", ""),
        "peer_id": data.get("peer_id", ""),
        "broker": data.get("broker", ""),
        "tls": bool(data.get("tls")),
        "role": data.get("role", "guest"),
        "peers": peers,
        "auto_state": _AUTO_STATE["state"],
        "encryption": "口令派生密钥 + XOR 流 + Base64（中继只看得到密文）",
    }


@router.get("/rooms")
async def wan_rooms(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    share = _engine()
    if not share.is_connected():
        return {"success": True, "rooms": []}
    rooms = []
    for room in share.get_all_rooms_overview():
        rooms.append({
            "room_id": room.get("room_id", ""),
            "peer_count": int(room.get("peer_count") or 1),
            "last_message": room.get("last_message", ""),
            "last_from": room.get("last_from", ""),
            "last_time": room.get("last_time", ""),
            "is_system": bool(room.get("is_system")),
            "is_main": bool(room.get("is_main")),
            "room_uid": room.get("room_uid", ""),
        })
    return {"success": True, "rooms": rooms}


@router.get("/rooms/{room_id}/messages")
async def wan_messages(request: Request, room_id: str):
    if _guard(request) is None:
        return _fail("未登录", 401)
    share = _engine()
    msgs = []
    for msg in share.get_room_messages(room_id, limit=100):
        item = {
            "msg_id": msg.get("msg_id", ""),
            "peer_id": msg.get("peer_id", ""),
            "nickname": msg.get("nickname", ""),
            "text": msg.get("text", ""),
            "timestamp": msg.get("timestamp", ""),
            "direction": msg.get("direction", "in"),
        }
        if msg.get("target_peer_id"):
            item["target_peer_id"] = msg["target_peer_id"]
        if msg.get("type") == "file":
            item["type"] = "file"
            item["filename"] = msg.get("filename", "")
            item["size"] = int(msg.get("size") or 0)
        msgs.append(item)
    peers = [{
        "peer_id": p.get("peer_id", ""),
        "nickname": p.get("nickname", ""),
        "display_name": p.get("display_name") or p.get("nickname", ""),
        "role": p.get("role", "member"),
    } for p in share.get_room_peers(room_id)]
    return {"success": True, "room_id": room_id, "messages": msgs, "peers": peers}


async def _join(request: Request, creating: bool):
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    room_id = str(payload.get("room_id") or "").strip()
    password = str(payload.get("password") or "")
    if not room_id:
        return _fail("房间ID不能为空")
    share = _engine()
    if not share.is_connected():
        return _fail("还没连上中继，先点「连接」进入公共社区")

    def _work():
        return share.join_additional_room(room_id, password)

    result = await asyncio.to_thread(_work)
    if not result.get("success"):
        return _fail(str(result.get("error") or "加入失败"))
    # 引擎有两条加入路径、两套密钥算法：主房间用 _derive_key(口令)，附加房间用
    # sha256("房间:口令")。同一个房间有人当主房间进、有人当附加房间进，就互相读不懂。
    # 统一成 _derive_key，房间才真的通。
    try:
        from libertas.tools.legacy_tools.wan_share.crypto import _derive_key
        share.room_keys[room_id] = _derive_key(password)
    except Exception:
        pass
    out = {"success": True, "room_id": room_id, "total_rooms": result.get("total_rooms", 0)}
    if creating:
        # MQTT 的房间就是主题：先到的人先有声音，没有"房主"实体可创建。
        out["note"] = "已订阅这个房间；房间里目前只有你，别人用同一房间ID+口令即可加入"
    return out


@router.post("/rooms/join")
async def wan_rooms_join(request: Request):
    return await _join(request, creating=False)


@router.post("/rooms/create")
async def wan_rooms_create(request: Request):
    return await _join(request, creating=True)


@router.post("/rooms/leave")
async def wan_rooms_leave(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    room_id = str(payload.get("room_id") or "").strip()
    share = _engine()
    was_joined = room_id in getattr(share, "joined_rooms", {})
    result = share.leave_additional_room(room_id)
    if not result.get("success"):
        return _fail(str(result.get("error") or "离开失败"))
    # 引擎的"离开"只把房间从本地表里划掉，订阅还在——不真退订的话
    # 别人在那个房间说话，你这边照样收得到。"离开"得是离开。
    unsubscribed = _mqtt_unsubscribe(
        getattr(share, "client", None),
        ["mrhua/wan/%s/%s" % (room_id, sub) for sub in _ROOM_SUBTOPICS],
    ) if was_joined else False
    return {"success": True, "room_id": room_id, "unsubscribed": bool(unsubscribed)}


@router.post("/rooms/{room_id}/messages/delete")
async def wan_delete_message(request: Request, room_id: str):
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    msg_id = str(payload.get("msg_id") or "")
    if not msg_id:
        return _fail("缺少 msg_id")
    share = _engine()
    removed = share.delete_message(room_id, msg_id)
    if not removed:
        return _fail("没找到这条消息（本地只删，对方的记录不受影响）")
    return {"success": True, "msg_id": msg_id}


@router.post("/send")
async def wan_send(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    text = str(payload.get("text") or "").strip()
    room_id = str(payload.get("room_id") or "")
    target = str(payload.get("target_peer_id") or "")
    if not text:
        return _fail("空消息不发")
    share = _engine()
    if not share.is_connected():
        return _fail("未连接中继，消息发不出去")
    ok = share.send_message(text, room_id=room_id, target_peer_id=target)
    if not ok:
        return _fail("发送失败：中继已断开，或当前身份没有发言权限")
    return {"success": True}


@router.post("/send_file")
async def wan_send_file(request: Request, file: UploadFile = File(...)):
    if _guard(request) is None:
        return _fail("未登录", 401)
    share = _engine()
    if not share.is_connected():
        return _fail("未连接中继，文件发不出去")
    raw = await file.read()
    limit = int(getattr(share, "MAX_FILE_SIZE", 5 * 1024 * 1024))
    if len(raw) > limit:
        return _fail("文件过大，限制 %d MB" % (limit // 1024 // 1024))
    from libertas.workspace import pack

    staging = pack.data_dir() / "wan-files" / "_outgoing"
    staging.mkdir(parents=True, exist_ok=True)
    name = os.path.basename(file.filename or "file.bin")
    tmp = staging / name
    tmp.write_bytes(raw)
    try:
        result = await asyncio.to_thread(share.send_file, str(tmp))
    finally:
        try:
            tmp.unlink(missing_ok=True)
        except Exception:
            pass
    if not result.get("success"):
        return _fail(str(result.get("error") or "发送失败"))
    # 发出的文件也留一条消息，界面才有"📎 文件名"这一行
    with share._lock:
        share.messages.append({
            "type": "file",
            "filename": result.get("filename", name),
            "size": int(result.get("size") or len(raw)),
            "nickname": share.nickname,
            "peer_id": share.peer_id,
            "timestamp": datetime.now().strftime("%H:%M:%S"),
            "direction": "out",
            "msg_id": uuid.uuid4().hex[:12],
            "_room_id": share.room_id,
        })
    return {"success": True, "filename": result.get("filename", name), "size": result.get("size", len(raw))}


@router.get("/download/{filename}")
async def wan_download(request: Request, filename: str):
    if _guard(request) is None:
        return _fail("未登录", 401)
    share = _engine()
    safe = os.path.basename(filename)
    path = os.path.join(share.share_dir, safe)
    if not os.path.isfile(path):
        return _fail("本地没有这个文件（只有收到的文件才能在这里下载）")
    return FileResponse(path, filename=safe)


@router.post("/connect")
async def wan_connect(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    room_id = str(payload.get("room_id") or "my_era").strip()
    password = str(payload.get("password") or "")
    nickname = str(payload.get("nickname") or "")
    display_name = str(payload.get("display_name") or "")
    broker = str(payload.get("broker") or "").strip()
    use_tls = bool(payload.get("use_tls", True))
    share = _engine()

    def _work():
        return share.connect_room(room_id, password, nickname=nickname,
                                  broker=broker, use_tls=use_tls,
                                  display_name=display_name)

    try:
        result = await asyncio.wait_for(asyncio.to_thread(_work), timeout=45)
    except asyncio.TimeoutError:
        return _fail("连接超时（45s）：网络或防火墙挡了 MQTT 端口 8883/1883")
    if not result.get("success"):
        return _fail(str(result.get("error") or "连接失败"))
    note = "公共中继只转发密文；房间口令只在本机派生密钥，不上传"
    actual = result.get("broker", "")
    if broker and actual and actual != broker:
        note = "%s 连不上，已回退到 %s。%s" % (broker, actual, note)
    return {
        "success": True,
        "room_id": result.get("room", room_id),
        "peer_id": result.get("peer_id", ""),
        "broker": actual,
        "tls": bool(result.get("tls", use_tls)),
        "note": note,
    }


@router.post("/disconnect")
async def wan_disconnect(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    share = _engine()
    await asyncio.to_thread(share.disconnect)
    return {"success": True, "connected": False}


@router.post("/update_name")
async def wan_update_name(request: Request):
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    nickname = payload.get("nickname")
    display_name = payload.get("display_name")
    share = _engine()
    ok = share.update_display_name(nickname=nickname, display_name=display_name)
    if not ok:
        return _fail("改名失败")
    return {"success": True, "nickname": share.nickname, "display_name": share.display_name,
            "connected": share.is_connected()}


@router.post("/auto_join")
async def wan_auto_join(request: Request):
    """登录后自动进公共社区 my_era：立刻回话，连接在后台线程里走。

    为什么要异步：连中继最多试 12 秒（多个备用 broker），卡在请求里
    会把整页首个轮询按住，界面看着像"没反应"。
    """
    user = _guard(request)
    if user is None:
        return _fail("未登录", 401)
    payload = await request.json()
    nickname = str(payload.get("nickname") or "") or getattr(user, "username", "")
    display_name = str(payload.get("display_name") or "") or nickname
    share = _engine()
    if share.is_connected():
        _AUTO_STATE["state"] = "idle"
        return {"success": True, "already_connected": True, "room": share.room_id,
                "auto_state": "idle"}
    if _AUTO_STATE["state"] == "connecting":
        return {"success": True, "auto_joined": False, "auto_state": "connecting"}

    _AUTO_STATE["state"] = "connecting"

    def _work():
        try:
            share.auto_join_default_room(nickname=nickname, display_name=display_name)
        finally:
            _AUTO_STATE["state"] = "idle"

    asyncio.get_running_loop().run_in_executor(None, _work)
    return {"success": True, "auto_joined": False, "auto_state": "connecting",
            "note": "后台连接公共社区 my_era，连上后状态会变"}


@router.post("/broker_ping")
async def wan_broker_ping(request: Request):
    """探一个 MQTT 中继能不能连：只做 TCP 握手计时，不建会话、不发消息。"""
    if _guard(request) is None:
        return _fail("未登录", 401)
    payload = await request.json()
    host = str(payload.get("host") or "").strip()
    port = int(payload.get("port") or 8883)
    if not host:
        return _fail("缺少 host")

    def _probe() -> Optional[int]:
        started = time.monotonic()
        try:
            with socket.create_connection((host, port), timeout=4):
                return int((time.monotonic() - started) * 1000)
        except Exception:
            return None

    latency = await asyncio.to_thread(_probe)
    if latency is None:
        return {"success": False, "error": "%s:%d 连不上（4s 超时）" % (host, port)}
    return {"success": True, "host": host, "port": port, "latency_ms": latency}
