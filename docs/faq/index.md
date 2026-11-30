# 常见问题

## 根路径为什么是展示页？

静态站点把 `interface/web` 作为根目录，`/` 指向 `index.html`；3D 桌面只保留 `desktop.html` 一个显式入口。旧 `desktop_server.py` 的根路由已随 Python 后端删除。

## 部署检查为什么报“根页是展示页”失败？

旧脚本用 `class="masthead"` 判断，展示页已改为 `hero` 结构。现在统一检查 `data-page="showcase"`。服务器同步代码后重跑即可。

## 订阅提醒为什么没有邮件？

旧 Python 后端的 `mail.json`、`loop.db` 和提醒循环已随 `archive/backend-python/monitor` 删除，当前仓库不再发送订阅提醒。
