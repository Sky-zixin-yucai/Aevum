r"""把当前包打成一个可分发的 ZIP。

    python ops/scripts/pack/build_pack.py                 # 打到 dist/pack-<版本>.zip
    python ops/scripts/pack/build_pack.py --no-wheelhouse  # 只打源码，不带离线依赖
    python ops/scripts/pack/build_pack.py --dry-run        # 只报数，不写盘

三条原则，都跟这个项目的分发模型有关：

1. **包就是目录**。ZIP 是按需导出的一份快照，不是第二个真相。所以内容来源就一条：
   `git ls-files`——仓库跟踪什么，包里就有什么。未跟踪的临时文件（`*.bak*`、
   `.excluded/`、`pack-data/`）天然进不来，不用维护一大堆排除规则。
2. **包里自带源码，也自带能跑起来的东西**。wheelhouse 一起塞进 `vendor/wheelhouse/`，
   目标机 `bootstrap.ps1` 断网也能装。
3. **数据不跟着走**。文档里的 `pack.json` 会被改写成 `{"mode": "inner"}`，
   别人解压后数据落在 `<包根>/pack-data`，不会覆盖回这台机器的 `D:\LibertasData`。

输出两样东西：ZIP 本体，和 ZIP 里的 `MANIFEST.json`（每个文件的 sha256 + 体积，
外加 pack_id / 版本 / 源提交）。清单是现算的，仓库里不躺一份会过期的副本。
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import time
import zipfile
from typing import Dict, List, Tuple

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__)))))

# 已经是压缩格式的，再 deflate 一遍只烧 CPU，体积几乎不变
STORED_EXT = {".whl", ".zip", ".gz", ".png", ".jpg", ".jpeg", ".webp",
              ".mp3", ".mp4", ".vrm", ".glb", ".onnx", ".pt", ".safetensors"}

DATA_DIR_NAME = "pack-data"


def say(msg: str) -> None:
    print(msg, flush=True)


def progress(pct: int, step: str) -> None:
    print(f"::PROGRESS {pct} {step}", flush=True)


def load_pack_json() -> Dict:
    path = os.path.join(ROOT, "pack.json")
    if not os.path.isfile(path):
        raise SystemExit(f"仓库根没有 pack.json：{path}")
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def resolve_wheelhouse(pack: Dict) -> str:
    """跟 build-wheelhouse.ps1 / 运行时一致：pack 声明 > 环境变量 > 包内。"""
    data = pack.get("data") or {}
    if data.get("mode") == "external" and data.get("dir"):
        return os.path.join(data["dir"], "Pack", "wheelhouse")
    env = os.environ.get("LIBERTAS_DATA_DIR")
    if env:
        return os.path.join(env, "Pack", "wheelhouse")
    return os.path.join(ROOT, DATA_DIR_NAME, "wheelhouse")


def tracked_files() -> List[str]:
    """仓库跟踪的文件（相对包根的 posix 路径）。"""
    out = subprocess.run(["git", "ls-files", "-z"], cwd=ROOT,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if out.returncode != 0:
        raise SystemExit("git ls-files 失败：\n" + out.stderr.decode("utf-8", "replace"))
    raw = out.stdout.decode("utf-8", "replace")
    return [p.replace("\\", "/") for p in raw.split("\x00") if p]


def hash_file(path: str) -> Tuple[str, int]:
    h = hashlib.sha256()
    size = 0
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
            size += len(chunk)
    return h.hexdigest(), size


def head_commit() -> str:
    """血缘取当前 HEAD，不取 pack.json 里可能已经过期的那个。"""
    try:
        out = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT,
                             stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        if out.returncode == 0:
            return out.stdout.decode("utf-8", "replace").strip()
    except Exception:
        pass
    return ""


def build_dist_manifest(pack: Dict, zip_name: str, version: str) -> Tuple[Dict, str, int]:
    """包文档：数据落包内，版本以本次构建为准，附上这次的构建信息。"""
    doc = json.loads(json.dumps(pack))  # 深拷贝
    doc["version"] = version            # 文件名、MANIFEST、包身份三者必须是同一个版本
    commit = head_commit() or str(pack.get("source_commit") or "")
    if commit:
        doc["source_commit"] = commit
    old_data = doc.get("data") or {}
    doc["data"] = {
        "mode": "inner",
        "dir": "",
        "why": f"分发出去的包，数据落在 <包根>/{DATA_DIR_NAME}，跟着包走，不碰原机器的数据目录。"
               + (f"（源包数据在 {old_data.get('dir')}）" if old_data.get("dir") else ""),
    }
    doc["built"] = {
        "at": time.strftime("%Y-%m-%d %H:%M:%S"),
        "from_root": ROOT,
        "zip": zip_name,
        "source_commit": commit,
    }
    text = json.dumps(doc, ensure_ascii=False, indent=2) + "\n"
    return doc, text, len(text.encode("utf-8"))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "dist"), help="输出目录")
    ap.add_argument("--version", default="", help="覆盖包版本（默认用 pack.json 里的）")
    ap.add_argument("--no-wheelhouse", action="store_true", help="不带离线依赖")
    ap.add_argument("--dry-run", action="store_true", help="只统计，不写 ZIP")
    args = ap.parse_args()

    t0 = time.time()
    pack = load_pack_json()
    pack_id = str(pack.get("id") or "mrhua-pack")
    version = args.version.strip() or str(pack.get("version") or "0.0.0")
    zip_name = f"pack-{version}.zip"
    zip_path = os.path.join(args.out, zip_name)

    progress(3, "读取仓库跟踪清单")
    files = tracked_files()
    if not files:
        raise SystemExit("git ls-files 没返回任何文件，确认在仓库根运行")
    say(f"跟踪文件 {len(files)} 个")

    progress(8, "读取 wheelhouse")
    wheels: List[str] = []
    wheel_dir = resolve_wheelhouse(pack)
    if not args.no_wheelhouse and os.path.isdir(wheel_dir):
        wheels = sorted(f for f in os.listdir(wheel_dir)
                        if os.path.isfile(os.path.join(wheel_dir, f)))
    wheel_bytes = sum(os.path.getsize(os.path.join(wheel_dir, f)) for f in wheels)
    say(f"wheelhouse：{len(wheels)} 个文件 / {round(wheel_bytes / 1048576, 1)} MB"
        + (f"（{wheel_dir}）" if wheels else "（没有，跳过）"))

    progress(12, "写包文档与清单")
    pack_doc, pack_text, pack_len = build_dist_manifest(pack, zip_name, version)

    if args.dry_run:
        total = sum(os.path.getsize(os.path.join(ROOT, f)) for f in files) + wheel_bytes + pack_len
        say(f"[dry-run] 预计 {len(files) + len(wheels) + 1} 个文件 / "
            f"{round(total / 1048576, 1)} MB → {zip_path}")
        print("::RESULT " + json.dumps({"success": True, "dry_run": True,
                                        "files": len(files) + len(wheels) + 1,
                                        "bytes": total}), flush=True)
        return 0

    os.makedirs(args.out, exist_ok=True)
    manifest: Dict[str, Dict] = {}
    written = 0
    skipped: List[str] = []

    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for i, rel in enumerate(files):
            src = os.path.join(ROOT, rel.replace("/", os.sep))
            if rel == "pack.json":
                continue  # 下面用改写后的文档覆盖
            if not os.path.isfile(src):
                skipped.append(rel)
                continue
            ext = os.path.splitext(rel)[1].lower()
            mode = zipfile.ZIP_STORED if ext in STORED_EXT else zipfile.ZIP_DEFLATED
            zf.write(src, rel, compress_type=mode)
            digest, size = hash_file(src)
            manifest[rel] = {"sha256": digest, "size": size}
            written += 1
            if i % 200 == 0:
                progress(12 + int(i / max(len(files), 1) * 55), f"写入源码 {i}/{len(files)}")

        progress(70, "写入包文档")
        zf.writestr("pack.json", pack_text, compress_type=zipfile.ZIP_DEFLATED)
        manifest["pack.json"] = {"sha256": hashlib.sha256(pack_text.encode("utf-8")).hexdigest(),
                                 "size": pack_len}

        if wheels:
            progress(74, f"写入 wheelhouse {len(wheels)} 个文件")
            for j, name in enumerate(wheels):
                src = os.path.join(wheel_dir, name)
                arc = f"vendor/wheelhouse/{name}"
                zf.write(src, arc, compress_type=zipfile.ZIP_STORED)
                digest, size = hash_file(src)
                manifest[arc] = {"sha256": digest, "size": size}
                written += 1
                if j % 10 == 0:
                    progress(74 + int(j / max(len(wheels), 1) * 14), f"写入依赖 {j}/{len(wheels)}")

        progress(90, "写清单")
        total_bytes = sum(v["size"] for v in manifest.values())
        doc = {
            "pack_id": pack_id,
            "version": version,
            "source_commit": str(pack_doc.get("source_commit") or ""),
            "built_at": time.strftime("%Y-%m-%d %H:%M:%S"),
            "file_count": len(manifest),
            "total_bytes": total_bytes,
            "with_wheelhouse": bool(wheels),
            "files": manifest,
        }
        zf.writestr("MANIFEST.json", json.dumps(doc, ensure_ascii=False, indent=1) + "\n",
                    compress_type=zipfile.ZIP_DEFLATED)

    zip_size = os.path.getsize(zip_path)
    progress(100, "完成")
    say(f"已写出 {zip_path}")
    say(f"{written + 1} 个文件 → {round(total_bytes / 1048576, 1)} MB 原始 / "
        f"{round(zip_size / 1048576, 1)} MB 压缩 / {round(time.time() - t0, 1)} 秒")
    if skipped:
        say(f"清单里有 {len(skipped)} 个文件在工作区不存在，已跳过：{skipped[:5]}")
    print("::RESULT " + json.dumps({
        "success": True, "zip": zip_path, "zip_name": zip_name,
        "version": version, "pack_id": pack_id,
        "file_count": written + 1, "total_bytes": total_bytes,
        "zip_bytes": zip_size, "with_wheelhouse": bool(wheels),
        "skipped": len(skipped), "seconds": round(time.time() - t0, 1),
    }, ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
