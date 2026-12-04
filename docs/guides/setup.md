# 本地安装

Windows 本地：

```powershell
cd D:\Aevum
D:\venv\Scripts\python.exe -m pip install -r requirements.txt
$env:PYTHONPATH = "D:\Aevum\src\kernel;D:\Aevum\src\architecture"
```

只起静态页：

```powershell
cd interface\web
python -m http.server 8799
```

打开 `http://127.0.0.1:8799/index.html` 是展示页，`http://127.0.0.1:8799/desktop.html` 是 3D 桌面。

起中继：

```powershell
cd control\relay-service
python -m relay --port 8790
```

旧 Python 监控与模型后端已删除，不再提供 `8781` 本地入口。需要模型数据时直接运行 Memoria 的命令行产物，不要把已删后端挂回主线。

数据目录由 `LIBERTAS_DATA_DIR` 决定；本地常用 `D:\LibertasData\AevumData`。旧订阅配置 `mail.json`、`loop.key`、`loop.pepper` 属于已删除的旧后端，当前主线不再生成。
