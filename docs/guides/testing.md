# 测试

`tests/` 下有单元、集成、性能、安全目录；依赖以 `requirements-dev.txt` 为准，当前覆盖率不作为结论。

可复算的静态审计：

```powershell
D:\venv\Scripts\python.exe ops\tools\analyze.py
```

核心与控制平面的编译回归：

```powershell
python -m compileall -q control src\architecture\libertas src\kernel\host\bridge src\kernel\host\console
```

导入回归：

```powershell
$env:PYTHONPATH = "src\kernel;src\architecture"
python -c "import libertas, fortuna, memoria; from control.registry import DEFAULT_CORES"
```

旧业务后端和归档副本已删除。需要查旧行为时从 Git 历史取，不再有可运行的归档目录。
