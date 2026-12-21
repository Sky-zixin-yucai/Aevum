"""一次性工具：把依赖扫描的结果落成两份清单。

    python ops/scripts/pack/gen_requirements.py            # 只打印
    python ops/scripts/pack/gen_requirements.py --write    # 写盘

分两份是因为「随包分发的必需依赖」和「开发者工具按需补的扩展依赖」不是一回事：
扫描时 try/except ImportError 里的导入（optional=True）就是后者。
"""
from __future__ import annotations

import argparse
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__)))))
sys.path.insert(0, os.path.join(ROOT, "src", "architecture"))

from libertas.release.version_release.manager import VersionReleaseManager  # noqa: E402

# 体积大 / 只有源码包（要对面的机器现场编译）/ 只在特定功能里用到的，单独列。
# 它们不进 wheelhouse 默认清单，由开发者工具按需装到自己的环境里。
HEAVY = {
    "torch", "transformers", "bitsandbytes", "llama_cpp_python",
    "tensorflow", "onnxruntime", "opencv-python", "scikit-learn",
}

# 扫描看不见、但运行时必须有的。python-multipart 是 FastAPI 处理 Form/UploadFile
# 时的硬依赖，代码里只有 @router.post(... File(...))，没有 import multipart。
# 少了它，服务在注册路由阶段就直接崩——干净环境实测过。
REQUIRED_EXTRA = {"python-multipart"}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--depth", default="standard")
    args = ap.parse_args()

    mgr = VersionReleaseManager(project_root=os.path.join(ROOT, "src", "architecture"))
    deps = mgr.detect_dependencies(depth=args.depth)
    entries = deps["hidden_imports"] + deps["collect_all"]

    core, optional, heavy, unknown = [], [], [], []
    for e in sorted(entries, key=lambda x: x["package"].lower()):
        pkg, ver = e["package"], e.get("version") or ""
        if not e.get("installed"):
            unknown.append(pkg)
            continue
        line = f"{pkg}=={ver}"
        if pkg.lower() in HEAVY:
            heavy.append(line)
        elif e.get("optional"):
            optional.append(line)
        else:
            core.append(line)

    installed_map = mgr._get_installed_packages()
    known = {x.split("==")[0].lower() for x in core + optional + heavy}
    for pkg in sorted(REQUIRED_EXTRA):
        if pkg.lower() in known:
            continue
        ver = installed_map.get(pkg.lower(), "")
        if ver:
            core.append(f"{pkg}=={ver}")
        else:
            unknown.append(pkg)
    core.sort(key=str.lower)

    print(f"# 核心 {len(core)} 个 / 扩展 {len(optional)} 个 / 重件 {len(heavy)} 个 / 未装 {len(unknown)} 个")
    for name, lines in (("requirements-lock.txt", core),
                        ("requirements-optional.txt", optional),
                        ("requirements-heavy.txt", heavy)):
        print(f"\n## {name}")
        print("\n".join(lines))
        if args.write:
            path = os.path.join(ROOT, name)
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(f"# 由 ops/scripts/pack/gen_requirements.py 扫描生成，别手改。\n")
                f.write(f"# 扫描深度 {args.depth}；版本取本机实装版本。\n")
                f.write("\n".join(lines) + "\n")
            print(f"已写入 {path}")
    if unknown:
        print("\n未安装（扫描到代码里 import 了、本机没装）: " + ", ".join(unknown))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
