/**
 * MrHua 3D灵体渲染引擎 - 模块化入口
 * 从 orb-renderer-main.js 拆分而来；后续按功能目录继续拆分。
 *
 * 目录约定：
 * - orb-math/      数学与常量
 * - orb-model/     模型解析与骨骼
 * - orb-animation/ 动画、VMD、程序化动作
 * - orb-render/    渲染核心与系统
 * - orb-utils/     工具函数
 * - orb-core/      入口、诊断、导出
 *
 * @module orb-index
 */

'use strict';

(function () {
  // 本文件位于 engine/legacy/orb/orb-core/，模块分布在**上一级** orb/ 里。
  // 目录名由 core 改成 orb-core 后，写死 /core/ 匹配不上，BASE 会退化成整条 src，
  // 拼出 orb-index.jsorb-math/orb-math.js 这种坏地址。按脚本自身 URL 推导后，
  // 必须再剥掉末尾的 orb-core/，否则会拼成 orb-core/orb-math/...（同样 404）。
  const BASE = (function () {
    const script = document.currentScript || Array.prototype.slice
      .call(document.getElementsByTagName('script'))
      .filter(function (s) { return /orb-index\.js(?:\?|$)/.test(s.src); })[0];
    if (script && script.src) {
      const dir = script.src.replace(/[^/]*$/, '');       // .../orb/orb-core/
      return /\/orb-core\/$/.test(dir)
        ? dir.replace(/orb-core\/$/, '')                   // .../orb/
        : dir;
    }
    return '/engine/legacy/orb/';
  })();

  // 严格按依赖顺序排列。
  const FILES = [
    // 第一层：基础数学（无依赖）
    'orb-math/orb-math.js',
    'orb-math/orb-advanced-math.js',

    // 第二层：模型格式解析器（依赖数学库）
    'orb-model/orb-pmx-parser.js',
    'orb-model/orb-pmd-parser.js',
    'orb-model/orb-tga-decoder.js',

    // 第三层：骨骼与动画系统（依赖解析器输出的数据结构）
    'orb-model/orb-bone-system.js',
    'orb-animation/orb-vmd-parser.js',
    'orb-animation/orb-vmd-player.js',
    'orb-model/orb-morph.js',
    'orb-animation/modules/spline-state.js',
    'orb-animation/modules/cloth-hair-decal.js',
    'orb-animation/modules/dual-quaternion-text.js',
    'orb-animation/modules/imgui-instancing-rendergraph.js',
    'orb-animation/modules/pathtracer-volume-fluid.js',
    'orb-animation/modules/ragdoll-softbody-atlas-lod.js',
    'orb-animation/modules/scene-procedural-geometry.js',
    'orb-animation/modules/ik-shader-curve.js',
    'orb-animation/modules/impostor-occlusion-virtualtexture.js',
    'orb-animation/modules/gpu-particles-morph-profiler.js',
    'orb-animation/modules/asset-import-compression-queue.js',
    'orb-animation/modules/input-behavior-navmesh-runtime.js',

    // 第四层：渲染核心（依赖数学库和骨骼系统）
    'orb-render/orb-renderer-core.js',
    'orb-render/orb-shaders.js',
    'orb-render/orb-model-renderer.js',
    'orb-render/orb-wireframe.js',
    'orb-core/orb-diagnose.js',

    // 第五层：交互与控制（依赖渲染核心）
    'orb-render/orb-orbit-camera.js',
    'orb-render/orb-raycast.js',
    'orb-animation/orb-procedural-animator.js',
    'orb-model/orb-model-loader.js',

    // 第六层：常量、系统与高级能力（依赖前面所有模块）
    'orb-math/constants/lighting-camera.js',
    'orb-math/constants/postprocess-core.js',
    'orb-math/constants/debug-scene.js',
    'orb-math/constants/resources-physics-ik.js',
    'orb-math/constants/particles-geometry-animation.js',
    'orb-math/constants/math-noise-texture.js',
    'orb-math/constants/lod-stats-runtime.js',
    'orb-math/constants/material-shader-targets.js',
    'orb-math/constants/morph-retarget-pipeline.js',
    'orb-math/constants/world-probes-color.js',
    'orb-math/constants/postfx-color-basic.js',
    'orb-math/constants/postfx-spatial.js',
    'orb-math/constants/postfx-tone-curves.js',
    'orb-math/constants/postfx-grade.js',
    'orb-math/constants/postfx-filters-pipeline.js',
    'orb-render/systems/animation-runtime.js',
    'orb-render/systems/deferred-lighting.js',
    'orb-render/systems/quality-performance.js',
    'orb-render/systems/ecs-eventbus.js',
    'orb-render/systems/navigation-ai.js',
    'orb-render/systems/dialogue-save-localization.js',

    // 第七层：工具函数（无依赖，但放在最后避免命名冲突）
    'orb-utils/modules/hash-crypto-network.js',
    'orb-utils/modules/random-input-cache.js',
    'orb-utils/modules/string-array-color-time-object.js',
    'orb-utils/modules/performance-environment.js',
    'orb-utils/modules/dom-storage-file-image.js',
    'orb-utils/modules/keyboard-easing-tween.js',
    'orb-utils/modules/math-clipboard-notification-browser.js',

    // 第八层：导出（必须最后加载）
    'orb-core/orb-export.js'
  ];

  // 按依赖层级分组（同一层无依赖，可并行加载；层间必须按顺序）
  const LAYERS = [
    ['orb-math/orb-math.js', 'orb-math/orb-advanced-math.js'],
    ['orb-model/orb-pmx-parser.js', 'orb-model/orb-pmd-parser.js', 'orb-model/orb-tga-decoder.js'],
    [
      'orb-model/orb-bone-system.js',
      'orb-animation/orb-vmd-parser.js',
      'orb-animation/orb-vmd-player.js',
      'orb-model/orb-morph.js',
      'orb-animation/modules/spline-state.js',
      'orb-animation/modules/cloth-hair-decal.js',
      'orb-animation/modules/dual-quaternion-text.js',
      'orb-animation/modules/imgui-instancing-rendergraph.js',
      'orb-animation/modules/pathtracer-volume-fluid.js',
      'orb-animation/modules/ragdoll-softbody-atlas-lod.js',
      'orb-animation/modules/scene-procedural-geometry.js',
      'orb-animation/modules/ik-shader-curve.js',
      'orb-animation/modules/impostor-occlusion-virtualtexture.js',
      'orb-animation/modules/gpu-particles-morph-profiler.js',
      'orb-animation/modules/asset-import-compression-queue.js',
      'orb-animation/modules/input-behavior-navmesh-runtime.js'
    ],
    ['orb-render/orb-renderer-core.js', 'orb-render/orb-shaders.js', 'orb-render/orb-model-renderer.js', 'orb-render/orb-wireframe.js', 'orb-core/orb-diagnose.js'],
    ['orb-render/orb-orbit-camera.js', 'orb-render/orb-raycast.js', 'orb-animation/orb-procedural-animator.js', 'orb-model/orb-model-loader.js'],
    [
      'orb-math/constants/lighting-camera.js',
      'orb-math/constants/postprocess-core.js',
      'orb-math/constants/debug-scene.js',
      'orb-math/constants/resources-physics-ik.js',
      'orb-math/constants/particles-geometry-animation.js',
      'orb-math/constants/math-noise-texture.js',
      'orb-math/constants/lod-stats-runtime.js',
      'orb-math/constants/material-shader-targets.js',
      'orb-math/constants/morph-retarget-pipeline.js',
      'orb-math/constants/world-probes-color.js',
      'orb-math/constants/postfx-color-basic.js',
      'orb-math/constants/postfx-spatial.js',
      'orb-math/constants/postfx-tone-curves.js',
      'orb-math/constants/postfx-grade.js',
      'orb-math/constants/postfx-filters-pipeline.js',
      'orb-render/systems/animation-runtime.js',
      'orb-render/systems/deferred-lighting.js',
      'orb-render/systems/quality-performance.js',
      'orb-render/systems/ecs-eventbus.js',
      'orb-render/systems/navigation-ai.js',
      'orb-render/systems/dialogue-save-localization.js'
    ],
    [
      'orb-utils/modules/hash-crypto-network.js',
      'orb-utils/modules/random-input-cache.js',
      'orb-utils/modules/string-array-color-time-object.js',
      'orb-utils/modules/performance-environment.js',
      'orb-utils/modules/dom-storage-file-image.js',
      'orb-utils/modules/keyboard-easing-tween.js',
      'orb-utils/modules/math-clipboard-notification-browser.js'
    ],
    ['orb-core/orb-export.js']
  ];

  function loadFile(filename, layerIdx) {
    return new Promise(function (resolve) {
      const script = document.createElement('script');
      script.src = BASE + filename;
      script.async = false;
      script.onload = function () { resolve(); };
      script.onerror = function () {
        errors.push(filename);
        resolve();
      };
      document.head.appendChild(script);
    });
  }

  let loaded = 0;
  const total = FILES.length;
  const errors = [];

  async function loadLayers(callback) {
    for (let layerIdx = 0; layerIdx < LAYERS.length; layerIdx++) {
      const layer = LAYERS[layerIdx];
      const errorsBefore = errors.length;
      await Promise.all(layer.map(function (f) { return loadFile(f, layerIdx); }));
      if (errors.length > errorsBefore) {
        const failedHere = errors.slice(errorsBefore);
        console.warn('[OrbLoader] 第 ' + (layerIdx + 1) + ' 层加载失败，已停止后续层:', failedHere);
        break;
      }
    }
    if (callback) callback({ success: errors.length === 0, loaded: total, total: total, errors: errors });
  }

  function loadAll(callback) {
    loadLayers(callback);
  }

  function getLoadOrder() {
    return FILES.map(function (f) { return BASE + f; });
  }

  function checkLoaded() {
    const checks = {
      math: typeof V3 !== 'undefined' && typeof M4 !== 'undefined',
      pmx: typeof parsePMX !== 'undefined',
      pmd: typeof parsePMD !== 'undefined',
      bone: typeof buildBoneSystem !== 'undefined',
      vmd: typeof parseVMD !== 'undefined' && typeof createVMDPlayer !== 'undefined',
      renderer: typeof createRenderer !== 'undefined',
      animator: typeof createProceduralAnimator !== 'undefined',
      raycast: typeof raycastModel !== 'undefined',
      loader: typeof loadPMXModel !== 'undefined',
      modelRender: typeof renderModel !== 'undefined',
      camera: typeof createOrbitCamera !== 'undefined',
      morph: typeof computeMorphOffsets !== 'undefined',
      shaders: typeof PBRShaders !== 'undefined',
      utils: typeof HashUtils !== 'undefined',
      exported: typeof window !== 'undefined' && typeof window.MrHuaRenderer !== 'undefined'
    };
    const allLoaded = Object.values(checks).every(function (v) { return v; });
    return { allLoaded: allLoaded, modules: checks };
  }

  window.OrbLoader = {
    loadAll: loadAll,
    getLoadOrder: getLoadOrder,
    checkLoaded: checkLoaded,
    FILES: FILES,
    BASE: BASE,
    moduleCount: FILES.length
  };

  console.log('[orb-index] 模块化入口已就绪，共 ' + FILES.length + ' 个模块文件');
  console.log('[orb-index] 调用 OrbLoader.loadAll(callback) 动态加载，或按顺序手动引入');
})();
