/* services/render/sdk.esm.js —— ESM 入口
 *
 * 实现全在 sdk.js（UMD），这里只做具名导出。两份文件不能有第二份实现：
 * 渲染器行为只有一处真相，包装层只搬运。
 */
import "./sdk.js";

const api = globalThis.AevumRender;

if (!api || typeof api.mount !== "function") {
  throw new Error(
    "AevumRender 没挂到 globalThis：sdk.js 没执行成功，检查路径与同源策略"
  );
}

export default api;
export const version = api.version;
export const mount = api.mount;
export const Viewer = api.Viewer;
export const engineBase = api.engineBase;
export const setEngineBase = api.setEngineBase;
