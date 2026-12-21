#!/usr/bin/env python3
"""MrHua 命令行入口：Windows 与 macOS 用同一条命令。

    python mrhua.py serve            # 起本地网关，默认 127.0.0.1:33652
    python mrhua.py serve --port 8800 --open
    python mrhua.py check            # 体检：解释器、依赖、数据目录、配置路径、端口

macOS 那边把 python 换成 python3 即可。这个文件只做三件事：把
``src/architecture`` 放进 import 路径、把参数翻译成服务能懂的参数、
在启动前把明显会失败的地方说清楚——真正的服务逻辑仍在
``libertas/network/http_service`` 里，不在这里复制一份。
"""

from __future__ import annotations

import argparse
import os
import socket
import sys
import webbrowser
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent
ARCH_ROOT = REPO_ROOT / "src" / "architecture"
DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 33652

REQUIRED_MODULES = ("fastapi", "uvicorn", "yaml")
OPTIONAL_MODULES = ("requests", "bs4", "playwright")


def _setup_stdio() -> None:
    """Windows 控制台默认不是 UTF-8，中文提示会炸；能改就改，改不了就算了。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass


def _setup_import_path() -> None:
    path = str(ARCH_ROOT)
    if path not in sys.path:
        sys.path.insert(0, path)


def _port_busy(host: str, port: int) -> bool:
    probe_host = "127.0.0.1" if host in ("0.0.0.0", "::", "") else host
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.5)
        return sock.connect_ex((probe_host, port)) == 0


def _missing(modules) -> list:
    import importlib.util

    missing = []
    for name in modules:
        try:
            if importlib.util.find_spec(name) is None:
                missing.append(name)
        except (ImportError, ValueError):
            missing.append(name)
    return missing


def _windows_only_paths(config_file: Path) -> list:
    """config.yaml 里写死的 ``D:/...`` 在 macOS 上会变成相对目录，先挑出来。"""
    hits = []
    try:
        lines = config_file.read_text(encoding="utf-8").splitlines()
    except Exception:
        return hits
    for number, line in enumerate(lines, 1):
        stripped = line.strip()
        if stripped.startswith("#") or ":" not in stripped:
            continue
        key, _, value = stripped.partition(":")
        value = value.strip().strip("'\"")
        if len(value) > 2 and value[1] == ":" and value[2] in "\\/" and value[0].isalpha():
            hits.append((number, key.strip(), value))
    return hits


def cmd_check(_args: argparse.Namespace) -> int:
    ok = True
    print("== 解释器 ==")
    print("  %s" % sys.executable)
    print("  Python %s (%s)" % (sys.version.split()[0], sys.platform))
    if sys.version_info < (3, 10):
        print("  ! 需要 Python 3.10 或更新")
        ok = False

    print("\n== 仓库 ==")
    print("  根目录 %s" % REPO_ROOT)
    if not (ARCH_ROOT / "libertas").is_dir():
        print("  ! 找不到 src/architecture/libertas，这个文件得放在仓库根目录")
        return 1
    print("  libertas %s" % (ARCH_ROOT / "libertas"))

    print("\n== 依赖 ==")
    missing = _missing(REQUIRED_MODULES)
    if missing:
        ok = False
        print("  ! 缺少：%s" % ", ".join(missing))
        print("    装法：%s -m pip install -r %s" % (Path(sys.executable).name,
                                                     REPO_ROOT / "requirements.txt"))
        print("    离线（同名平台）：pwsh -File ops/scripts/pack/bootstrap.ps1 -Wheelhouse <wheelhouse>")
    else:
        print("  必需依赖齐全：%s" % ", ".join(REQUIRED_MODULES))
    optional_missing = _missing(OPTIONAL_MODULES)
    if optional_missing:
        print("  可选没装：%s（网页抓正文、插件依赖装包等能力会降级）" % ", ".join(optional_missing))

    print("\n== 数据目录 ==")
    _setup_import_path()
    try:
        from libertas.foundation.config import get_data_dir

        data_dir = get_data_dir()
        print("  %s" % data_dir)
        print("  %s" % ("可写" if os.access(data_dir, os.W_OK) else "! 不可写，检查权限"))
        if not os.access(data_dir, os.W_OK):
            ok = False
    except Exception as exc:
        print("  ! 解析失败：%s" % exc)
        ok = False

    print("\n== 配置文件 ==")
    config_file = REPO_ROOT / "config.yaml"
    if config_file.is_file():
        print("  %s" % config_file)
    else:
        print("  没有 config.yaml，会用内置默认值启动（端口 33652、模型未配置）")
        print("  对话要能用，得有云端配置：把同目录的 config.yaml 带过来，")
        print("  或设环境变量 LIBERTAS_CLOUD_API_KEY，再在设置窗口填模型地址。")

    print("\n== 配置里的跨平台路径 ==")
    hits = _windows_only_paths(config_file)
    if not hits:
        print("  没有写死盘符的路径")
    elif os.name == "nt":
        print("  有 %d 条盘符路径，当前在 Windows 上，能用" % len(hits))
    else:
        ok = False
        print("  ! 有 %d 条盘符路径，在 macOS/Linux 上会被当成相对目录：" % len(hits))
        for number, key, value in hits[:8]:
            print("    config.yaml:%d  %s: %s" % (number, key, value))
        print("    改成不带盘符的形式（如 LibertasData/logs），它会自动落到数据目录下")

    print("\n== 端口 ==")
    host = _args_host(_args)
    port = _args_port(_args)
    if _port_busy(host, port):
        print("  ! %s:%d 已被占用；换端口用 --port" % (host, port))
        ok = False
    else:
        print("  %s:%d 空闲" % (host, port))

    print("\n%s" % ("体检通过，可以启动：" if ok else "上面带 ! 的先处理，再启动："))
    print("  %s mrhua.py serve" % Path(sys.executable).name)
    print("  页面 http://%s:%d/interface/web/mrhua/" % (host, port))
    return 0 if ok else 1


def _args_host(args: argparse.Namespace) -> str:
    return getattr(args, "host", None) or os.environ.get("MRHUA_HOST") or DEFAULT_HOST


def _args_port(args: argparse.Namespace) -> int:
    value = getattr(args, "port", None) or os.environ.get("MRHUA_PORT") or DEFAULT_PORT
    return int(value)


def cmd_serve(args: argparse.Namespace) -> int:
    host = _args_host(args)
    port = _args_port(args)
    data_dir = getattr(args, "data_dir", None) or os.environ.get("MRHUA_DATA_DIR")

    if data_dir:
        # 必须在 import libertas 之前落到环境里：配置在第一次读取时就定型了。
        os.environ["LIBERTAS_DATA_DIR"] = os.path.abspath(os.path.expanduser(data_dir))

    _setup_import_path()
    missing = _missing(REQUIRED_MODULES)
    if missing:
        print("缺少依赖：%s" % ", ".join(missing))
        print("先跑一遍体检看怎么装：%s mrhua.py check" % Path(sys.executable).name)
        return 2

    if _port_busy(host, port):
        print("%s:%d 已经被占用了。" % (host, port))
        print("要么先关掉占用它的进程，要么换个端口：%s mrhua.py serve --port %d"
              % (Path(sys.executable).name, port + 1))
        return 3

    from libertas.network.http_service.serve import main as serve_main

    if args.open:
        webbrowser.open("http://127.0.0.1:%d/interface/web/mrhua/" % port)

    argv = ["--host", host, "--port", str(port)]
    if args.reload:
        argv.append("--reload")
    return serve_main(argv)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="mrhua",
        description="MrHua 本地网关：Windows 与 macOS 同一条命令",
        epilog="不带子命令时默认执行 serve。",
    )
    sub = parser.add_subparsers(dest="command")

    serve = sub.add_parser("serve", help="启动本地网关")
    serve.add_argument("--host", default=None, help="监听地址，默认 127.0.0.1")
    serve.add_argument("--port", type=int, default=None, help="端口，默认 33652")
    serve.add_argument("--data-dir", default=None, help="数据目录（覆盖默认，等于设 LIBERTAS_DATA_DIR）")
    serve.add_argument("--open", action="store_true", help="启动后自动打开页面")
    serve.add_argument("--reload", action="store_true", help="改代码自动重载（开发用）")
    serve.set_defaults(func=cmd_serve)

    check = sub.add_parser("check", help="体检：解释器、依赖、数据目录、配置路径、端口")
    check.add_argument("--host", default=None)
    check.add_argument("--port", type=int, default=None)
    check.set_defaults(func=cmd_check)

    return parser


def main(argv=None) -> int:
    _setup_stdio()
    raw = list(sys.argv[1:] if argv is None else argv)
    # 裸跑就是 serve：省得记子命令名，但 -h 仍然给顶层帮助。
    if not raw:
        raw = ["serve"]
    elif raw[0] not in ("serve", "check", "-h", "--help"):
        raw = ["serve"] + raw
    parser = build_parser()
    args = parser.parse_args(raw)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
