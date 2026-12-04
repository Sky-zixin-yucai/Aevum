/* One owner of the studio GL program: materials, lighting, wire overlay, contact shadow. */
(function (C) {
  "use strict";

  const M = window.AEVUM.FORGE.math;

  function compile(gl, type, src) {
    const s = gl.createShader(type);
    gl.shaderSource(s, src);
    gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) {
      throw new Error(gl.getShaderInfoLog(s));
    }
    return s;
  }

  function program(gl, vs, fs) {
    const p = gl.createProgram();
    gl.attachShader(p, compile(gl, gl.VERTEX_SHADER, vs));
    gl.attachShader(p, compile(gl, gl.FRAGMENT_SHADER, fs));
    gl.linkProgram(p);
    if (!gl.getProgramParameter(p, gl.LINK_STATUS)) {
      throw new Error(gl.getProgramInfoLog(p));
    }
    return p;
  }

  function StudioRenderer(ctx, buffers) {
    this.ctx = ctx;
    this.gl = ctx.gl;
    this.buffers = buffers;
    this.prog = program(this.gl, C.shaders.meshVertex, C.shaders.meshFragment);
    this.loc = {
      aPos: this.gl.getAttribLocation(this.prog, "aPos"),
      aNormal: this.gl.getAttribLocation(this.prog, "aNormal"),
      uVP: this.gl.getUniformLocation(this.prog, "uVP"),
      uModel: this.gl.getUniformLocation(this.prog, "uModel"),
      uNormal: this.gl.getUniformLocation(this.prog, "uNormal"),
      uColor: this.gl.getUniformLocation(this.prog, "uColor"),
      uEye: this.gl.getUniformLocation(this.prog, "uEye"),
      uFogColor: this.gl.getUniformLocation(this.prog, "uFogColor"),
      uRoughness: this.gl.getUniformLocation(this.prog, "uRoughness"),
      uMetalness: this.gl.getUniformLocation(this.prog, "uMetalness"),
      uEmissive: this.gl.getUniformLocation(this.prog, "uEmissive"),
      uAlpha: this.gl.getUniformLocation(this.prog, "uAlpha"),
      uFogDensity: this.gl.getUniformLocation(this.prog, "uFogDensity"),
      uDebug: this.gl.getUniformLocation(this.prog, "uDebug"),
      uTime: this.gl.getUniformLocation(this.prog, "uTime")
    };
    this.triangles = 0;
    this.parts = 0;
  }

  StudioRenderer.prototype.setFrame = function (vp, eye, options) {
    const gl = this.gl;
    this.vp = vp;
    this.eye = eye;
    this.options = options || {};
    this.triangles = 0;
    this.parts = 0;
    gl.useProgram(this.prog);
    gl.uniformMatrix4fv(this.loc.uVP, false, vp);
    gl.uniform3fv(this.loc.uEye, eye);
    gl.uniform3fv(this.loc.uFogColor, [0.045, 0.060, 0.075]);
    gl.uniform1f(this.loc.uFogDensity, this.options.fog ? (this.options.fogDensity || 0.18) : 0.0);
    gl.uniform1f(this.loc.uTime, this.options.time || 0.0);
    let debug = 0;
    if (this.options.mode === "normals") debug = 1;
    if (this.options.mode === "depth") debug = 2;
    gl.uniform1f(this.loc.uDebug, debug);
  };

  StudioRenderer.prototype.meshFor = function (kind) {
    const b = this.buffers;
    if (kind === "box") return b.boxMesh;
    if (kind === "flatBox") return b.plainBox;
    if (kind === "cylZ" || kind === "cylX" || kind === "cylY") return b.cylMesh;
    if (kind === "ring") return b.ringMesh;
    return b.boxMesh;
  };

  StudioRenderer.prototype.partModel = function (part, group) {
    const size = part.size || [1, 1, 1];
    const pos = part.pos || [0, 0, 0];
    let local = M.mul(M.trans(pos[0], pos[1], pos[2]), M.scale(size[0], size[1], size[2]));
    if (part.baseRot) local = M.mul(M.mul(M.trans(pos[0], pos[1], pos[2]), part.baseRot), M.scale(size[0], size[1], size[2]));
    if (part.rot) local = M.mul(local, part.rot);
    return M.mul(group || M.mat4(), local);
  };

  StudioRenderer.prototype.partNormal = function (part, group) {
    return M.mat3(this.partModel(part, group));
  };

  StudioRenderer.prototype.applyMaterial = function (mat) {
    const gl = this.gl;
    gl.uniform3fv(this.loc.uColor, mat.color);
    gl.uniform1f(this.loc.uRoughness, mat.roughness);
    gl.uniform1f(this.loc.uMetalness, mat.metalness);
    gl.uniform1f(this.loc.uEmissive, mat.emissive);
    gl.uniform1f(this.loc.uAlpha, mat.alpha);
  };

  StudioRenderer.prototype.drawPart = function (part, group) {
    const gl = this.gl;
    const mesh = this.meshFor(part.kind);
    if (!mesh) return;
    const model = this.partModel(part, group);
    gl.bindBuffer(gl.ARRAY_BUFFER, mesh.buf);
    gl.enableVertexAttribArray(this.loc.aPos);
    gl.vertexAttribPointer(this.loc.aPos, 3, gl.FLOAT, false, 24, 0);
    gl.enableVertexAttribArray(this.loc.aNormal);
    gl.vertexAttribPointer(this.loc.aNormal, 3, gl.FLOAT, false, 24, 12);
    gl.uniformMatrix4fv(this.loc.uModel, false, model);
    gl.uniformMatrix3fv(this.loc.uNormal, false, M.mat3(model));
    this.applyMaterial(part.material);
    gl.drawArrays(gl.TRIANGLES, 0, mesh.count);
    this.triangles += mesh.count / 3;
    this.parts += 1;
  };

  StudioRenderer.prototype.drawParts = function (parts, groups, options) {
    const gl = this.gl;
    const mode = options.mode || "solid";
    const xray = options.xray;
    const list = [];

    for (let i = 0; i < parts.length; i++) {
      const p = parts[i];
      if (p.group === "lights" && options.lights === false) continue;
      if (p.group === "target" && options.target === false) continue;
      let mat = p.material;
      if (mode === "blueprint") {
        mat = {
          color: [0.16, 0.46, 0.66],
          roughness: 0.78,
          metalness: 0.08,
          emissive: 0.18,
          alpha: 0.34
        };
      } else if (xray) {
        mat = {
          color: [0.20, 0.62, 0.78],
          roughness: 0.45,
          metalness: 0.15,
          emissive: 0.22,
          alpha: 0.28
        };
      }
      list.push({ part: p, mat: mat });
    }

    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LEQUAL);
    gl.depthMask(true);
    gl.disable(gl.BLEND);
    gl.enable(gl.CULL_FACE);
    gl.cullFace(gl.BACK);

    // Opaque pass first.
    for (let i = 0; i < list.length; i++) {
      if (list[i].mat.alpha >= 0.98 && !xray) {
        this.drawPartWithMaterial(list[i].part, groups[list[i].part.group], list[i].mat);
      }
    }

    // Transparent pass: blueprint/xray/glass/emissive shells.
    gl.enable(gl.BLEND);
    gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
    gl.depthMask(false);
    for (let i = 0; i < list.length; i++) {
      if (list[i].mat.alpha < 0.98 || xray) {
        this.drawPartWithMaterial(list[i].part, groups[list[i].part.group], list[i].mat);
      }
    }
    gl.depthMask(true);
    gl.disable(gl.BLEND);
  };

  StudioRenderer.prototype.drawPartWithMaterial = function (part, group, mat) {
    const old = part.material;
    part.material = mat;
    this.drawPart(part, group);
    part.material = old;
  };

  StudioRenderer.prototype.drawWire = function (parts, groups, alpha, options) {
    const segments = [];
    for (let i = 0; i < parts.length; i++) {
      const part = parts[i];
      if (part.group === "lights" && options && options.lights === false) continue;
      if (part.group === "target" && options && options.target === false) continue;
      const model = this.partModel(part, groups[part.group]);
      const half = this.partHalfExtents(part);
      const c = [];
      for (let x = -1; x <= 1; x += 2) {
        for (let y = -1; y <= 1; y += 2) {
          for (let z = -1; z <= 1; z += 2) {
            const p = M.transformPoint(model, [x * half[0], y * half[1], z * half[2]]);
            c.push(p);
          }
        }
      }
      const edges = [
        [0, 1], [0, 2], [0, 4], [1, 3], [1, 5], [2, 3],
        [2, 6], [3, 7], [4, 5], [4, 6], [5, 7], [6, 7]
      ];
      for (let e = 0; e < edges.length; e++) {
        const a = c[edges[e][0]], b = c[edges[e][1]];
        segments.push(a[0], a[1], a[2], b[0], b[1], b[2]);
      }
    }
    if (segments.length) {
      this.buffers.drawSegments(segments, this.vp, [0.42, 0.82, 1.0], alpha === undefined ? 0.30 : alpha);
    }
  };

  StudioRenderer.prototype.partHalfExtents = function (part) {
    const s = part.size || [1, 1, 1];
    if (part.kind === "box" || part.kind === "flatBox") return [s[0] / 2, s[1] / 2, s[2] / 2];
    if (part.kind === "ring") return [s[0], s[0], s[0]];
    return [s[0] / 2, s[0] / 2, s[2] / 2];
  };

  StudioRenderer.prototype.drawContactShadow = function (x, z, sx, sz, alpha) {
    const V = window.AEVUM.FORGE.math;
    const model = V.mul(V.trans(x, 0.004, z), V.scale(sx, 1, sz));
    this.buffers.drawShadow(model, this.vp, alpha === undefined ? 0.35 : alpha);
  };

  C.StudioRenderer = StudioRenderer;
})(window.AEVUM.CAD);
