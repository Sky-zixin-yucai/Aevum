# 内核镜像升级

内核每次升版本，都从上一版镜像往上走，不从零成版。流程收在
`tools/kernel-image/mk-fortuna.ps1` 里，跑一次就把继承报告带出来。

## 产什么

```
dist/fortuna-<版本>-<架构>.elf          镜像本体
dist/fortuna-<版本>-<架构>.sha256       校验
dist/fortuna-<版本>-<架构>.inherit.txt  这一版从哪一版继承、差在哪
```

## 怎么跑

```powershell
.\tools\kernel-image\mk-fortuna.ps1 -Version 0.2.2          # 从上一版升上来
.\tools\kernel-image\mk-fortuna.ps1 -Version 0.2.2 -Run     # 编完丢进 QEMU 跑一遍
.\tools\kernel-image\mk-fortuna.ps1 -Version 0.2.2 -From dist\fortuna-0.2.0-rv32.elf
```

## 基线怎么定

不给 `-From` 时，取 `dist` 里版本号最大、且不是本次版本的那一份当基线。
没有基线（第一次成版、或者 `dist` 空着）就照实写"没有继承"，不假装。

基线自带 `.sha256` 时先对一次。对不上说明镜像被人重编覆盖过、校验文件是旧的，
报告里直接标出来，不悄悄略过。

## 报告怎么读

```
fortuna-0.2.2-rv32
基线  fortuna-0.2.1-rv32.elf  sha256 与记录一致
段    新增 无 / 删除 无
符号  1051 → 1051    新增 0    丢失 0
结论  继承：…，升上来没丢符号
```

- **段**：新增或消失的 ELF 段，通常是链接脚本或 U-mode 代码区变动。
- **符号**：`nm --defined-only` 的差集。丢失不为 0 时报告会要求先确认是不是有意删。
- **结论**：一句话给"有没有继承"，给谁看都不用再翻日志。

## 报告给谁

每次内核升版本，报告原样贴给用户，一句话说清这一版是继承了哪一版、丢了什么。

## 权重快照

权重不在镜像里，落在 `dist\weights\`：

```
dist\weights\forest.state        在用的一份，每 5 秒覆盖
dist\weights\forest.state.rig    车在哪、朝哪、目标到哪一步
dist\weights\forest-<时间>.state 手工留的存档
```

启动时把路径交给 driver，换二进制也指着同一个文件：

```powershell
node tools\drive\server.js 8091 --driver --state dist\weights\forest.state
```

driver 起来会打印一行 `state: restored ... v5 -> v5, 0 migration(s)`，
版本不同就走迁移，迁移失败才重置。`/dist/` 已进 `.gitignore`，权重不进仓库。

