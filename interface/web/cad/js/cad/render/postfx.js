/* LDR bloom + vignette + grain composite. Keeps the scene in an FBO so effects are optional. */
(function (C) {
  "use strict";

  function compile(gl, type, src) {
    const s = gl.createShader(type);
    gl.shaderSource(s, src);
    gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
    return s;
  }

  function program(gl, vs, fs) {
    const p = gl.createProgram();
    gl.attachShader(p, compile(gl, gl.VERTEX_SHADER, vs));
    gl.attachShader(p, compile(gl, gl.FRAGMENT_SHADER, fs));
    gl.linkProgram(p);
    if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p));
    return p;
  }

  function texture(gl, w, h) {
    const t = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    return t;
  }

  function fbo(gl, tex) {
    const f = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, f);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0);
    return f;
  }

  function PostFX(gl) {
    this.gl = gl;
    this.width = 0;
    this.height = 0;
    this.quad = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, this.quad);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1]), gl.STATIC_DRAW);

    this.brightProg = program(gl, C.shaders.postVertex, C.shaders.brightFragment);
    this.blurProg = program(gl, C.shaders.postVertex, C.shaders.blurFragment);
    this.compProg = program(gl, C.shaders.postVertex, C.shaders.compositeFragment);

    this.brightLoc = {
      aPos: gl.getAttribLocation(this.brightProg, "aPos"),
      uScene: gl.getUniformLocation(this.brightProg, "uScene"),
      uThreshold: gl.getUniformLocation(this.brightProg, "uThreshold")
    };
    this.blurLoc = {
      aPos: gl.getAttribLocation(this.blurProg, "aPos"),
      uTex: gl.getUniformLocation(this.blurProg, "uTex"),
      uDir: gl.getUniformLocation(this.blurProg, "uDir"),
      uTexel: gl.getUniformLocation(this.blurProg, "uTexel")
    };
    this.compLoc = {
      aPos: gl.getAttribLocation(this.compProg, "aPos"),
      uScene: gl.getUniformLocation(this.compProg, "uScene"),
      uBloom: gl.getUniformLocation(this.compProg, "uBloom"),
      uBloomStrength: gl.getUniformLocation(this.compProg, "uBloomStrength"),
      uVignette: gl.getUniformLocation(this.compProg, "uVignette"),
      uTime: gl.getUniformLocation(this.compProg, "uTime"),
      uExposure: gl.getUniformLocation(this.compProg, "uExposure")
    };

    this.black = texture(gl, 1, 1);
    gl.bindTexture(gl.TEXTURE_2D, this.black);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([0, 0, 0, 255]));
  }
  C.PostFX = PostFX;

  PostFX.prototype.resize = function (w, h) {
    if (w === this.width && h === this.height && this.sceneFBO) return;
    const gl = this.gl;
    this.width = w;
    this.height = h;
    this.halfW = Math.max(1, Math.floor(w / 2));
    this.halfH = Math.max(1, Math.floor(h / 2));

    if (this.sceneTex) {
      gl.deleteTexture(this.sceneTex);
      gl.deleteFramebuffer(this.sceneFBO);
      gl.deleteTexture(this.bloomA);
      gl.deleteTexture(this.bloomB);
      gl.deleteFramebuffer(this.bloomAFBO);
      gl.deleteFramebuffer(this.bloomBFBO);
    }

    this.sceneTex = texture(gl, w, h);
    this.sceneFBO = fbo(gl, this.sceneTex);
    this.bloomA = texture(gl, this.halfW, this.halfH);
    this.bloomB = texture(gl, this.halfW, this.halfH);
    this.bloomAFBO = fbo(gl, this.bloomA);
    this.bloomBFBO = fbo(gl, this.bloomB);

    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
  };

  PostFX.prototype.bindScene = function () {
    const gl = this.gl;
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.sceneFBO);
    gl.viewport(0, 0, this.width, this.height);
  };

  PostFX.prototype.drawQuad = function (prog, loc) {
    const gl = this.gl;
    gl.useProgram(prog);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.quad);
    gl.enableVertexAttribArray(loc.aPos);
    gl.vertexAttribPointer(loc.aPos, 2, gl.FLOAT, false, 8, 0);
    gl.drawArrays(gl.TRIANGLES, 0, 6);
  };

  PostFX.prototype.present = function (opts) {
    const gl = this.gl;
    const bloomOn = opts.bloom && opts.bloomStrength > 0;

    if (bloomOn) {
      gl.disable(gl.DEPTH_TEST);
      gl.disable(gl.BLEND);
      gl.bindFramebuffer(gl.FRAMEBUFFER, this.bloomAFBO);
      gl.viewport(0, 0, this.halfW, this.halfH);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, this.sceneTex);
      gl.useProgram(this.brightProg);
      gl.uniform1i(this.brightLoc.uScene, 0);
      gl.uniform1f(this.brightLoc.uThreshold, 0.55);
      this.drawQuad(this.brightProg, this.brightLoc);

      gl.bindFramebuffer(gl.FRAMEBUFFER, this.bloomBFBO);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, this.bloomA);
      gl.useProgram(this.blurProg);
      gl.uniform1i(this.blurLoc.uTex, 0);
      gl.uniform2f(this.blurLoc.uDir, 1.0, 0.0);
      gl.uniform2f(this.blurLoc.uTexel, 1.0 / this.halfW, 1.0 / this.halfH);
      this.drawQuad(this.blurProg, this.blurLoc);

      gl.bindFramebuffer(gl.FRAMEBUFFER, this.bloomAFBO);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, this.bloomB);
      gl.useProgram(this.blurProg);
      gl.uniform1i(this.blurLoc.uTex, 0);
      gl.uniform2f(this.blurLoc.uDir, 0.0, 1.0);
      gl.uniform2f(this.blurLoc.uTexel, 1.0 / this.halfW, 1.0 / this.halfH);
      this.drawQuad(this.blurProg, this.blurLoc);
    }

    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.viewport(0, 0, this.width, this.height);
    gl.disable(gl.DEPTH_TEST);
    gl.disable(gl.BLEND);

    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, this.sceneTex);
    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, bloomOn ? this.bloomA : this.black);
    gl.useProgram(this.compProg);
    gl.uniform1i(this.compLoc.uScene, 0);
    gl.uniform1i(this.compLoc.uBloom, 1);
    gl.uniform1f(this.compLoc.uBloomStrength, bloomOn ? opts.bloomStrength : 0.0);
    gl.uniform1f(this.compLoc.uVignette, opts.vignette === undefined ? 0.16 : opts.vignette);
    gl.uniform1f(this.compLoc.uTime, opts.time || 0.0);
    gl.uniform1f(this.compLoc.uExposure, opts.exposure === undefined ? 1.04 : opts.exposure);
    this.drawQuad(this.compProg, this.compLoc);

    gl.activeTexture(gl.TEXTURE0);
  };
})(window.AEVUM.CAD);
