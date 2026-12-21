# 发布流程

从 P0 起，这个项目的分发单位叫**包（pack）**，不是安装器。

## 一句话模型

**应用目录本身就是包**：`pack.json` 一落盘，这个目录就自带身份（`id` / `version` /
`source_commit`），数据目录、启动方式、默认端口都写在里面。包被编辑、被运行、被快照，
都是它自己。上游仓库只提供血缘（`source_commit`），不提供运行时。

所以“分发”= 把当前包打成一份 ZIP 快照；收到的人解压即得他自己那份包，
可以随手改、随手回滚，愿意再回流。

## 打一份包

```powershell
D:\venv\Scripts\python.exe -X utf8 ops\scripts\pack\build_pack.py
# → dist\pack-<版本>.zip
```

- 内容来源只有一条：`git ls-files`。仓库跟踪什么，包里就有什么。
  `*.bak`、`.excluded/`、`pack-data/`、`dist/` 这些未跟踪的东西天然进不来，
  不用维护一长串排除规则。
- 离线依赖一起进 `vendor/wheelhouse/`（默认开，`--no-wheelhouse` 可关）。
- 包内 `pack.json` 会被改写成 `data.mode = "inner"`：别人解压后数据落在
  `<包根>/pack-data`，不会覆盖回原机器的 `D:\LibertasData`。
- 包内 `MANIFEST.json` 现算，记每个文件的 sha256 + 体积，外加 `pack_id` / 版本 /
  源提交。仓库里不躺一份会过期的副本。
- 已经是压缩格式的（`.whl` / `.png` / `.zip` …）按 STORED 存，不白烧 CPU。

界面入口：`Ctrl+K` → 🚀 版本发布 → 「发布新版本」→ 填版本号 → 「🔨 仅构建（测试）」。
它走 `POST /api/release/build`，后端把脚本丢进子进程跑，逐行翻译
`::PROGRESS` / `::RESULT` 给 `GET /api/release/build-progress`；「取消」打
`/api/release/cancel-build`。这条链跟旧的 PyInstaller 构建链
（`version_release/build.py` 那一套）互不相干，产物也不一样。

## 别人的机器上第一次跑

```powershell
ops\scripts\pack\bootstrap.ps1      # 断网也能装：只用 vendor\wheelhouse
python -X utf8 -m libertas.network.http_service --port 33652   # 在 src\architecture 下
```

依赖清单由 `ops/scripts/pack/gen_requirements.py` 从真实 import 扫出来，分三份：
`requirements-lock.txt`（核心）、`requirements-optional.txt`、`requirements-heavy.txt`。
少了 `python-multipart` 会在注册路由阶段就崩，所以它在核心清单里是硬要求。

## 提交前

1. 跑 `git ls-files` 之外的东西不要指望进包；想进包就先提交。
2. 确认 `pack.json` 里的 `data.dir` 还指着你想打包的那份数据。
3. 确认没有把 `mail.json`、`loop.key`、`loop.pepper` 或本机绝对路径带进提交。
4. 模型权重不进包、不进仓库，走 Release 附件。
