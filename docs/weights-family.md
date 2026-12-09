# 权重文件族的规范

这份文件管"一个模型的权重怎么落在磁盘上"。它不描述某个具体尺寸，说的是命名、后缀、谁写谁读、什么不许进哪一类。改模型尺寸不用改它；改器官组成才要改。

规则只有一条：**后缀表示它在模型里扮演的角色，不表示它是哪个模型。** 因此 1.45M 的文本件、465KB 的车、12M 的行为模型，用的是同一套后缀。

### 个体名：默认 fortuna，变体加别名

名字的第一截是"这是谁"，默认 `fortuna`；同一谱系里的不同档位用别名区分，写成 `fortuna-<别名>`，别名用短横线连，不带点。点永远只属于后缀。

```
fortuna.state               默认那一档
fortuna-tiny.state          同一谱系的小档
fortuna-tiny.state.act      它的动作头
fortuna-tiny.lang.state     它的语言器官主件
```

别名的取法不限制，`-tiny`、`-small`、`-12m` 都成立；一旦定了就不要换，换名字等于换个体，父代的旁注就接不上了。

## 一、一个个体 = 一份主件 + 若干旁注

```
forest.state          主件
forest.state.act      动作头
forest.state.rig      位置、行程、rewards
forest.state.v        价值头
forest.state.w        心情评分
forest.state.exps     整张专家表
```

旁注的名字接在**主件全名**后面，所以完整后缀是 `.state.act`、`.state.rig` 这类。`forest.state` 不是"forest 加后缀 state"，它是主件的全名。

反例：`x.act`。它看起来像同族，其实把 `.state` 丢了，读侧派生旁注名时会派到另一个文件上，静默读空。这个名字永远不会被生成出来。

## 二、名字只从一个地方生成

`src/kernel/common/memoria/mem_family.h` 是唯一入口：

```c
mem_main(out, cap, id);                                  /* <id>.state */
mem_side(out, cap, "<id>.state", MEM_SIDE_ACT);          /* <id>.state.act */
mem_is_main("<id>.state");                               /* 1 */
mem_side(out, cap, id, MEM_SIDE_ACT);                    /* 拒绝，返回 -1 */
```

`<id>` 是调用方给的名字，规则不认识任何具体名字。代码里没有一个字符串常量写着某个个体——换一台车、换一个尺寸、换一个人接，都只是把 `id` 换个实参。下文出现的 `m12`、`forest` 都只是当前在跑的实例，不是规则的一部分。

别人接进来只有三行：

```c
char main_name[512], side[512];

mem_main(main_name, sizeof main_name, "mything");       /* mything.state */
mem_side(side, sizeof side, main_name, MEM_SIDE_ACT);   /* mything.state.act */
```

目录里就得到 `mything.state` 与 `mything.state.act`；读侧按同一个函数派生，不需要知道 `mything` 是什么，也不需要事先在代码里登记。

落盘、加载、训练、归档、bench 的 `ACT_DUMP`，一律调它。不许在任何 `.c` 里再出现 `"%s.rig"` 这种手写拼接——那就是这条规则被绕开的入口。

`mem_side` 对不以 `.state` 结尾的主件直接拒绝生成，`driver` 在加载前会打印一句"不合族规范"，让错名当场现形，而不是把五份旁注悄悄跳过、当成一个新个体。

## 三、后缀与宽度

| 后缀 | 内容 | 文本/二进制 | 宽度 |
|---|---|---|---|
| `.state` | 主件，MCPK v5 | 二进制 | 见下 |
| `.state.act` | 动作头，油门与方向两行 | 纯文本定点 | `2×ACT_IN + 2`，车是 36 |
| `.state.v` | 价值头 | 纯文本定点 | `ACT_IN + 1`，车是 18 |
| `.state.w` | 心情评分 | 纯文本定点 | `6×8`，车是 48 |
| `.state.rig` | 位姿、行程、rewards | 纯文本 | 14 项 |
| `.state.exps` | 整张专家表 | 纯文本 | 首行条数，其后每条 `rec` 个数 |

宽度是**加载端的约定**，不是文件里自带的。动作头与价值头都是"全有或全无"：数不对就整份不认，不会按位置硬套。改 `ACT_IN` 就要同时改这里和 `act.h`，否则旧档会被判为不可读而从头学——这是有意的，比错位对接安全。

## 四、二进制只能进 `.state`

`.state` 是 MCPK v5，头 32 字节（magic/version/bytes/dim/steps/crc/sections/flags），其后是段表：`id + bytes`，段 1 是权重，段 2 是状态，段 3 是可塑性，段 4 是语言头（`m12mk` 拼的 54 MB），段 5 是学习参数（`LPRM`，120 字节）。CRC 覆盖头之后全部负载。段号全族唯一：学习参数排在语言头后面，不占段 4。

一条硬约束：**运行时的主件不超过 4 MiB，且每 5 秒整份重写一次。**

- 4 MiB 来自 `driver.c` 的 `state_load`，超了直接判为"没有合理的尺寸"并忽略，表现为车回到原点；
- 5 秒重写来自 `state_save` 的周期调用，主件越大，写盘越频繁。

所以 54 MB 的语言头不能进车的主件。它作为另一个器官，单独一份主件：

```
m12.state          465,260    小车（驾驶）；带段 5 后 465,388
m12.lang.state     54,190,132 语言头
m12.state.act      ...
```

## 五、多器官

`<id>.<器官>.state` 是完整后缀仍为 `.state` 的另一种拼法：

- `m12.state` 是"这个自己"的主件；
- `m12.lang.state` 是它语言那间器官的主件。

器官主件也可以有自己的旁注（`m12.lang.state.act` 等），只是现在语言头不需要。判断标准不是"能不能塞下"，而是"要不要每 5 秒整份重写、要不要在 4 MiB 以内"。

## 六、新增一个个体或器官的流程

1. 先定角色，再看要不要新后缀。绝大多数情况不需要——现有五个旁注覆盖了动作、价值、评分、位姿、专家表。
2. 主件名用 `mem_main()` 生成，不要手写。
3. 主件若是二进制，必须走 MCPK v5 与同一套 CRC；段 1 放权重。
4. 若超过 4 MiB 或不需要周期重写，就是另一个器官，另起 `<id>.<器官>.state`。
5. 旁注宽度按当前加载端的 `ACT_IN`、`MEM_NPC_COUNT × MEM_DRIVES` 算，不照抄旧文件。
6. 落一份 `.rig` 时想清楚：位置属于世界状态，不属于权重。新个体从原点起，不继承父代的位置。
7. 验收两边都跑：主件给 `mem_restore`，看 `sections` 与 `units`；器官主件解包后给对应的加载器，看 `bp_set` 与一次前向。

## 七、归档

父权重不删、不覆盖。改名或换代的中间产物进 `build/attic/`，`dist/weights/` 只保留在用的那一族。`/dist/` 已进 `.gitignore`，权重不进仓库。
