# security/scope —— 瞄准镜与漏洞情报之间的接管层

## 负责什么

把瞄准镜（`POST /api/tools/aim`）已经拿到的证据，和漏洞知识库（`security/feed_sync`）
的本地记录对上一次，产出两样东西：

1. **指纹核查**：这个目标上认出来的组件与版本，库里有多少条记录、版本对不对得上。
2. **排序候选行**：`vuln_hits / best_cvss / ver_match / exposure / hist_fp` 五个数，
   供板内智能排序使用。

## 不负责什么

- 不发任何探测、不读目标：输入只有 aim 已经拿到的证据。
- 不判断"有没有漏洞"，也不写利用、不复现。命中与否是确定性匹配的结果。
- 不参与排序本身：权重、档位、队列都在排序层，这一层只出输入。
- 不写知识库本体：只读检索，唯一的写盘是数据目录下的候选行文件。

## 入口

| 文件 | 作用 |
| --- | --- |
| `fingerprint.py` | 从 aim 的 checks 里取指纹（端口 banner、`Server:` 头、首页命中、Shiro cookie），认不出就不产出 |
| `kb.py` | 拿产品与版本查 `feed_sync`，版本对得上 1.0、库里只有产品名 0.5 并写明原因；带 60 秒缓存 |
| `verify.py` | 汇总核查结论；`exposure_from_aim()` 按检查结论密度折算暴露程度 |
| `feed.py` | 压成候选行、写 jsonl、按目标去重（同目标留证据更硬的那次，都相同才认新的） |
| `rank.py` | 排序：候选行 → 一条队列（五数加权 + 板子状态微调），只说先后，不执行 |

对外接口在 `network/http_service/routes/scope.py`：`GET /api/scope/sources`、
`POST /api/scope/verify`、`POST|GET /api/scope/candidates`、`GET /api/scope/queue`。

`GET /api/scope/queue` 把候选文件直接排成队列给页面用，参数 `limit/ar/ca/credits`；
不传板子参数就按纯五数排，回包里 `board: null` 表示板子没接入。

## 一条边界

知识库记录里的 `affected_products` 大多只有产品名、没有版本区间，所以版本对不上时
宁可给 0.5 并写清"库里这条没写版本区间"，也不按区间去猜 1.0——猜出来的命中会让人
白跑一趟验证。
