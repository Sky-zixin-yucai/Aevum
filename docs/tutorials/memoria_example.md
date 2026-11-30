# Memoria 示例

Memoria 是 C++ 训练/生成内核。先按 `docs/guides/development.md` 构建 `build/linux/memoria_train` 与 `memoria_gen_cpu`，再用小语料跑一轮冒烟训练。

生成由命令行直接运行 `memoria_gen_cpu`；旧监控服务已删除，不再通过 `--model-exe`、`--model-data` 拉起。不要把训练权重提交到仓库；没有构建产物时应返回明确的错误，而不是伪造结果。
