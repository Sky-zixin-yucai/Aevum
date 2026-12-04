/* Studio shader sources: PBR-lite, three-point lighting, fog, debug modes, post FX. */
(function (C) {
  "use strict";

  C.shaders = {
    meshVertex: `
attribute vec3 aPos;
attribute vec3 aNormal;
uniform mat4 uVP;
uniform mat4 uModel;
uniform mat3 uNormal;
varying vec3 vN;
varying vec3 vWorld;
void main() {
  vN = normalize(uNormal * aNormal);
  vec4 w = uModel * vec4(aPos, 1.0);
  vWorld = w.xyz;
  gl_Position = uVP * w;
}`,
    meshFragment: `
precision mediump float;
varying vec3 vN;
varying vec3 vWorld;
uniform vec3 uColor;
uniform vec3 uEye;
uniform vec3 uFogColor;
uniform float uRoughness;
uniform float uMetalness;
uniform float uEmissive;
uniform float uAlpha;
uniform float uFogDensity;
uniform float uDebug;
uniform float uTime;

void main() {
  vec3 N = normalize(vN);
  vec3 V = normalize(uEye - vWorld);

  vec3 L1 = normalize(vec3(0.38, 0.86, 0.44));
  vec3 L2 = normalize(vec3(-0.62, 0.30, 0.56));
  vec3 L3 = normalize(vec3(-0.10, 0.18, -0.92));

  float d1 = max(dot(N, L1), 0.0);
  float d2 = max(dot(N, L2), 0.0);
  float d3 = max(dot(N, L3), 0.0);

  float shininess = mix(78.0, 7.0, clamp(uRoughness, 0.0, 1.0));
  float spec1 = pow(max(dot(N, normalize(L1 + V)), 0.0), shininess);
  float spec2 = pow(max(dot(N, normalize(L2 + V)), 0.0), shininess * 0.75);
  float fres = pow(1.0 - max(dot(N, V), 0.0), 3.0);

  vec3 base = uColor;
  vec3 diffuse = base * (0.42 + 0.82 * d1 + 0.26 * d2 + 0.12 * d3);
  vec3 specTint = mix(vec3(1.00, 0.93, 0.82), base, 0.22);
  vec3 specular = specTint * (spec1 * 0.95 + spec2 * 0.26) * mix(0.16, 1.0, clamp(uMetalness, 0.0, 1.0));
  vec3 rim = vec3(0.10, 0.17, 0.23) * fres * mix(0.35, 1.0, clamp(uMetalness, 0.0, 1.0));
  vec3 emissive = base * uEmissive * (0.72 + 0.28 * sin(uTime * 2.4 + vWorld.x * 8.0));

  vec3 col = diffuse + specular + rim + emissive;
  col *= 1.08;

  if (uDebug > 0.5 && uDebug < 1.5) {
    col = N * 0.5 + 0.5;
  } else if (uDebug > 1.5) {
    float z = clamp(gl_FragCoord.z, 0.0, 1.0);
    col = vec3(z * 0.55, z * 0.82, z * 0.96);
  }

  if (uFogDensity > 0.001) {
    float dist = length(uEye - vWorld);
    float fog = 1.0 - exp(-uFogDensity * dist * 1.45);
    col = mix(col, uFogColor, clamp(fog, 0.0, 0.82));
  }

  col = col / (1.0 + col * 0.10);
  gl_FragColor = vec4(clamp(col, 0.0, 1.0), uAlpha);
}`,

    postVertex: `
attribute vec2 aPos;
varying vec2 vUV;
void main() {
  vUV = aPos * 0.5 + 0.5;
  gl_Position = vec4(aPos, 0.0, 1.0);
}`,
    brightFragment: `
precision mediump float;
varying vec2 vUV;
uniform sampler2D uScene;
uniform float uThreshold;
void main() {
  vec3 c = texture2D(uScene, vUV).rgb;
  float l = max(max(c.r, c.g), c.b);
  float k = smoothstep(uThreshold, uThreshold + 0.22, l);
  gl_FragColor = vec4(c * k, 1.0);
}`,
    blurFragment: `
precision mediump float;
varying vec2 vUV;
uniform sampler2D uTex;
uniform vec2 uDir;
uniform vec2 uTexel;
void main() {
  vec3 sum = vec3(0.0);
  float w[5];
  w[0] = 0.227027;
  w[1] = 0.194594;
  w[2] = 0.121621;
  w[3] = 0.054054;
  w[4] = 0.016216;
  sum += texture2D(uTex, vUV).rgb * w[0];
  sum += texture2D(uTex, vUV + uDir * uTexel * 1.0).rgb * w[1];
  sum += texture2D(uTex, vUV - uDir * uTexel * 1.0).rgb * w[1];
  sum += texture2D(uTex, vUV + uDir * uTexel * 2.0).rgb * w[2];
  sum += texture2D(uTex, vUV - uDir * uTexel * 2.0).rgb * w[2];
  sum += texture2D(uTex, vUV + uDir * uTexel * 3.0).rgb * w[3];
  sum += texture2D(uTex, vUV - uDir * uTexel * 3.0).rgb * w[3];
  sum += texture2D(uTex, vUV + uDir * uTexel * 4.0).rgb * w[4];
  sum += texture2D(uTex, vUV - uDir * uTexel * 4.0).rgb * w[4];
  gl_FragColor = vec4(sum, 1.0);
}`,
    compositeFragment: `
precision mediump float;
varying vec2 vUV;
uniform sampler2D uScene;
uniform sampler2D uBloom;
uniform float uBloomStrength;
uniform float uVignette;
uniform float uTime;
uniform float uExposure;

float hash(vec2 p) {
  return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

void main() {
  vec3 scene = texture2D(uScene, vUV).rgb;
  vec3 bloom = texture2D(uBloom, vUV).rgb;
  vec3 col = scene + bloom * uBloomStrength;

  float d = length((vUV - vec2(0.5)) * vec2(1.0, 0.78));
  col *= 1.0 - uVignette * smoothstep(0.25, 0.92, d);

  float grain = hash(vUV * vec2(1400.0, 900.0) + uTime * 0.6) - 0.5;
  col += grain * 0.012;
  col = col * uExposure;

  gl_FragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}`
  };
})(window.AEVUM.CAD);
