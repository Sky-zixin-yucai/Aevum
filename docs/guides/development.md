# 开发入口

## 仓库结构

```text
src/kernel/
  fortuna            内核
  host/bridge        串口 -> WebSocket
  host/console/robot 引导、状态机、结构化错误、80×25
src/architecture/
  libertas           AI 运行时：身份、工具、通知、治理、安全
  memoria            C++ 训练/生成核心；include 为公共头文件
engine/              数学、PMX/VMD、VRM、Live2D、WebGL2
control/             控制平面：contract / registry / supervisor
control/relay-service        纯内存中继
interface/web        展示页与 3D 桌面
interface/desktop    Electron 壳与安装包
ops/                 部署、构建、脚本、工具
docs/                设计、架构、使用、排障
```

## 起完整本地栈

```powershell
ops\scripts\desktop.ps1
```

`-NoKernel` 跳过 QEMU；`-Electron` 起桌面壳；`-Stop` 停掉本脚本起的进程。

## Linux 云端启动

从零到能训练、能看板、能生成，一条链路如下。示例目录是 `/opt/Aevum`，按实际路径替换。

```bash
cd /opt/Aevum
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -U pip
# CPU 主机用 cpu 索引；有 CUDA 就换成 cu128 等匹配驱动的索引
python -m pip install torch --index-url https://download.pytorch.org/whl/cpu
MEMORIA_PYTHON=python bash ops/scripts/build-linux.sh
```

训练到 `build/linux`（该目录被 Git 排除）：

```bash
mkdir -p build/linux/checkpoint_aevum
./build/linux/memoria_train \
  --data data/tinyshakespeare_3000.txt \
  --device cpu \
  --epochs 2 --batch 16 --seq-len 16 --vocab 3000 --dim 64 \
  --save build/linux/checkpoint_aevum \
  --metrics build/linux/training_metrics.jsonl
```

有 CUDA 版 torch 时把 `--device cpu` 改成 `--device cuda`，并用 `cu128` 一类的索引安装 torch。启动服务：

```bash
export MEMORIA_ROOT=/opt/Aevum
export MEMORIA_BUILD_ROOT=/opt/Aevum/build/linux
export MEMORIA_DATA_ROOT=/opt/Aevum/data
export MEMORIA_TORCH_LIB="$(python -c 'import pathlib, torch; print(pathlib.Path(torch.__file__).resolve().parent / "lib")')"
export PYTHONPATH=/opt/Aevum/control/relay-service

nohup python -m relay --port 8790 > build/relay.log 2>&1 &
```

检查：

```bash
curl -fsS http://127.0.0.1:8790/v1/health
```

远程查看用 SSH 隧道，不要把 8790 直接暴露到公网：

```bash
ssh -L 8790:127.0.0.1:8790 user@your-server
```

公开站点和 `/v1/` 走 nginx 时，用 `control/relay-service/deploy/install.sh`，不要把 relay 和手工启动的重复起一份。

## 编译 Memoria

```powershell
ops\scripts\build.ps1
```

需要 VS2022 Build Tools、Windows SDK 与 LibTorch。路径全部可用 `MEMORIA_*` 环境变量覆盖。Linux 用：

```bash
bash ops/scripts/build-linux.sh
```

## 训练与生成

```powershell
ops\scripts\train.ps1 -Epochs 2 -Dim 48 -Batch 16 -Device cuda
ops\scripts\generate.ps1 -Checkpoint "build\checkpoint_demo" -Prompt "What " -Device cpu
```

训练产物写到 `build\training_metrics.jsonl` 与检查点目录；没有指标文件就不画曲线。

## 改页面

展示页在 `interface/web/index.html`，看板在 `desktop.html`；样式按 `styles/showcase` 与 `styles/desktop` 分开，灵体只有 `styles/presence.css` 一份。不要把一个组件的样式拆回 HTML 内联。

## 打包

开源目录默认不含 `node_modules`。如果本机没有 `interface\desktop\node_modules\electron\dist`，用外部 Electron 运行时，不往仓库里拷依赖：

```powershell
$env:MEMORIA_ELECTRON_DIST = "<path-to-electron-dist>"
cd interface\desktop
npm run dist:installer
```

`dist-app\win-unpacked` 是免安装目录；`Memoria-Control-Desk-Setup-*.exe` 是 Inno Setup 安装包。两者都不含 `node_modules` 与训练权重。低内存机器用 `dist:installer`；它绕开 electron-builder 解压 Electron 的内存峰值，用 `interface\desktop\installer.iss` 调 ISCC 编译，形式和 mrhua 的 Windows 安装包一致。

## 训练指标与路径

`training_metrics.jsonl`、检查点 exe 和语料不是写死的绝对路径，默认由运行位置推出来：

- 命令行运行：`memoria_train` / `memoria_gen` 默认把指标、检查点和生成 exe 写到 `<repo>\build`；可用 `MEMORIA_BUILD_ROOT` 覆盖。
- 打包运行：`main.js` 注入 `MEMORIA_ROOT=resources`，`BUILD_ROOT` 默认是 `resources\build`；安装器给 `{app}\resources\build` 授予用户写权限。因此安装后的默认指标路径是 `<安装目录>\resources\build\training_metrics.jsonl`。要读外部权重，显式设置 `MEMORIA_BUILD_ROOT`，或在安装目录 `resources` / exe 旁放 `model-root.txt`。
- 模型生成器 `memoria_gen_cpu.exe` 依赖 `torch_cpu.dll` 等 CPU 运行时，不是单文件程序。把运行时 DLL 放到 `<build-root>\runtime`，或显式设置 `MEMORIA_TORCH_LIB`。不要把 `D:\venv` 这类开发机路径写进代码。
- 训练脚本 `ops/scripts/train.ps1` 默认把指标写到同一个 `build\training_metrics.jsonl`，所以源码模式下看板与训练自动对齐。

其他覆盖项：`MEMORIA_DATA_ROOT` 换语料目录，`MEMORIA_WEB_ROOT` 换页面目录，`MEMORIA_ERROR_TABLE` 换错误码表。
