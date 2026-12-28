# render —— 渲染引擎的对外接口

这是库，不是演示站。对外只有三个文件：`sdk.js`（实现，UMD）、`sdk.esm.js`（ESM
具名导出）和本文（契约）。渲染发生在调用方的浏览器里，本层没有服务端进程。

引擎那侧是 WebGL2 的一堆 IIFE（十四个脚本的加载顺序、`scene` 对象要实现
`getViewProjection` / `camera` / `onFrame` / `slotWorld`），那些是内部约定，SDK 收在
内部，不出现在契约里。

## 引入

| 方式 | 写法 | 取到的东西 |
|---|---|---|
| 浏览器 script | `<script src=".../services/render/sdk.js">` | `globalThis.AevumRender` |
| ESM / 打包器 | `import { mount, Viewer, setEngineBase } from ".../services/render/sdk.esm.js"` | 具名导出 + `default` |
| CommonJS | `const { mount } = require(".../services/render/sdk.js")` | 同上 |
| npm | 依赖 `@aevum/render`，`exports` 已按 `import` / `require` 分流 | 同上 |

`package.json` 里 `main` → `sdk.js`、`module` → `sdk.esm.js`、`sideEffects` 只放
`sdk.js`（它要往 `globalThis` 挂一次），打包器据此不会把入口摇掉。

`engineBase` 在 script 方式下能从 `sdk.js` 自身 URL 推出来；ESM / CJS / 打包器里没有
`document.currentScript`，必须显式给一次：

```js
setEngineBase("https://<host>/engine/");   // 或每次 mount 传 opts.engineBase
```

## 入口

`mount(container, options)` → `Promise<Viewer>`

`container` 为 DOM 元素，SDK 在其中创建一个 `<canvas>`，用 `ResizeObserver` 跟随尺寸。
`options`：

| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `kind` | string | `"vrm"` | 模型格式。目前只接受 `"vrm"`，其它值 `reject` |
| `model` | string | — | 必填，模型 URL |
| `height` | number | `1.75` | 米。模型缩到此高度、脚落 `y = 0`、水平居中 |
| `camera` | object | 见下 | `{position:[x,y,z], target:[x,y,z], fov, near, far}` |
| `lighting` | object | 见下 | `{direction, color, ambient, rim, rimStrength, specular}` |
| `background` | array | `[0,0,0,0]` | RGBA，`0..1` |
| `engineBase` | string | 自动 | 引擎目录 |
| `speed` / `runSpeed` | number | `1.8` / `3.2` | 米每秒 |
| `runDistance` | number | `5` | 超过此距离的 `moveTo` 自动改跑 |
| `yaw` | number | `0` | 初始朝向，弧度 |

相机默认 `position [2.2, 1.55, 3.4]`、`target [0, 0.85, 0]`、`fov 45°`、`near 0.05`、
`far 100`。光照默认 `direction [0.35, 0.85, 0.42]`、`color [0.78, 0.74, 0.66]`、
`ambient [0.22, 0.24, 0.3]`、`rim [0.55, 0.78, 1]`、`rimStrength 0.2`、`specular 0.08`。

## Viewer

| 签名 | 返回 | 说明 |
|---|---|---|
| `setCamera({position, target, fov, near, far})` | `Viewer` | 只改传了的字段。`fov` 给弧度，大于 3 按角度折算 |
| `setLighting({direction, color, ambient, rim, rimStrength, specular})` | `Viewer` | 同上 |
| `moveTo([x, z], {run})` | `Promise<void>` | 走到地面上的点，到点 `resolve`。坐标钳在 ±18 |
| `getPosition()` | `[x, z]` | 当前落点 |
| `playAnimation(name)` | `Viewer` | 认 `idle` / `walk` / `run`；不认的名字打 `console.warn` 并保持原动作 |
| `snapshot()` | `Promise<string>` | 当前帧的 PNG dataURL |
| `resize()` | `Viewer` | 手动重排；`ResizeObserver` 已在管 |
| `destroy()` | `void` | 停帧循环、断观察者、移除 canvas |
| `on(name, fn)` / `off(name, fn)` | `Viewer` | 见下 |

事件：

| 名称 | 载荷 | 时机 |
|---|---|---|
| `ready` | `view` | 模型解析完、首帧渲染完。`mount` 的 promise 早于此，所以"已出画面"要挂这个 |
| `frame` | `{t, dt, state}` | 每帧。`state.motion` 当前动作，`state.position` 为 `[x, z]` |
| `error` | `Error` | 模型载入或首帧失败 |

`state` 字段：`status`（`idle` / `loading` / `ready` / `error` / `destroyed`）、
`title`（模型自报名字）、`motion`、`position`、`error`。

## 错误

| 情形 | 表现 |
|---|---|
| `kind` 不认识 | `mount` 的 promise `reject`，消息列出已接的 kind |
| 缺 `model` | promise `reject` |
| 模型 404 / 解析失败 | `error` 事件 + promise `reject` |
| 引擎脚本加载失败 | promise `reject`，消息带失败脚本名 |
| WebGL2 不可用 | promise `reject` |

## 实测

Windows / 内置 Chromium / 视口 1411×1267 / 芙宁娜 VRM 38 MB，走 ESM 入口
（`import { mount, version, setEngineBase, Viewer }`）：

| 检查项 | 结果 |
|---|---|
| 模块加载 | `module: OK`，`version 0.1.0`，`Viewer`、`setEngineBase` 均为函数 |
| `engineBase()` 兜底 | `/engine/` |
| `mount` | `OK · fufu酱 · scale 1.0080`，7 秒内出画面 |
| `moveTo([1.2, -0.8])` | 位置到 `1.20`，画面同步平移 |
| `snapshot()` | `OK 116 KB` PNG dataURL |

## 一个必须知道的坑

`VRMRenderer` 内部算视图投影写的是 `M4.mult(view, projection)`，不是常见的
`projection * view`。SDK 照它的顺序写才对得上它的 shader；按 GL 常见顺序写，画面
全空，而且**不报任何错**。

## 未接

| 项 | 原因 |
|---|---|
| PMX | `WebGLRenderer.loadPMX(parsed, textureUrls)` 要外部贴图 URL 列表，没封进 `Viewer` |
| Live2D | 要 Cubism Core 与 motion 解析器，加载顺序与上面两套都不同 |
| 动作库 `all_animations.glb` | walk / run 片段 + retarget 没接，现在只有程序化姿态 |
| 落地阴影 | 引擎是每角色一个透明 canvas，没有 shadow map |

`kind` 只认 `vrm`，其它值在 `mount` 时报错，不静默降级。
