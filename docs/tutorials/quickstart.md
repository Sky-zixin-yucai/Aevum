# 快速开始

## Fortuna 单测

在 Windows 上用 WSL 跑宿主测试：

```powershell
wsl -d kali-linux -- bash -lc 'cd /mnt/d/Aevum/src/kernel/fortuna && make test && make clean'
```

输出应为 `fortuna process tests: OK`。

## 中继

```powershell
cd control\relay-service
python -m relay --port 8790
```

健康检查：`http://127.0.0.1:8790/v1/health`

## 页面

直接打开 `interface/web/index.html`，或用 nginx 托管 `interface/web`。旧 Python 后端和 `8781` 入口已删除，页面不再通过本地监控服务取数据。

内核串口需要 QEMU 与 `src/kernel/host/bridge`；三段可以独立启动，见 `ops/scripts/desktop.ps1`。
