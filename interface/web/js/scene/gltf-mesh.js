/*
 * 把一个 glTF 的静态网格烘成顶点数组，交给世界引擎建 VAO。
 *
 * 只做这一件事：读 accessor、累积节点变换、把位置与法线变换到模型根空间，
 * 按 primitive 输出。不支持蒙皮、动画、贴图——车模都用不到。
 */
(function (global) {
  "use strict";

  function decodeBase64(b64) {
    var bin = global.atob(b64);
    var bytes = new Uint8Array(bin.length);
    for (var i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    return bytes.buffer;
  }

  function readAccessor(json, buffers, index) {
    var acc = json.accessors[index];
    var view = json.bufferViews[acc.bufferView];
    var buffer = buffers[view.buffer];
    var comps = { SCALAR: 1, VEC2: 2, VEC3: 3, VEC4: 4 }[acc.type] || 1;
    var count = acc.count;
    var base = (view.byteOffset || 0) + (acc.byteOffset || 0);
    var out = new Float32Array(count * comps);
    if (acc.componentType === 5126) {
      out.set(new Float32Array(buffer, base, count * comps));
    } else if (acc.componentType === 5123) {
      var u16 = new Uint16Array(buffer, base, count * comps);
      for (var a = 0; a < out.length; a++) out[a] = u16[a];
    } else if (acc.componentType === 5125) {
      var u32 = new Uint32Array(buffer, base, count * comps);
      for (var b = 0; b < out.length; b++) out[b] = u32[b];
    } else if (acc.componentType === 5121) {
      var u8 = new Uint8Array(buffer, base, count * comps);
      for (var c = 0; c < out.length; c++) out[c] = u8[c];
    }
    return { data: out, comps: comps, count: count };
  }

  /* 列主序 4x4 */
  function identity() {
    return [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1];
  }

  function multiply(a, b) {
    var out = new Array(16);
    for (var col = 0; col < 4; col++) {
      for (var row = 0; row < 4; row++) {
        var sum = 0;
        for (var k = 0; k < 4; k++) sum += a[k * 4 + row] * b[col * 4 + k];
        out[col * 4 + row] = sum;
      }
    }
    return out;
  }

  function fromNode(node) {
    if (node.matrix) return node.matrix.slice();
    var t = node.translation || [0, 0, 0];
    var r = node.rotation || [0, 0, 0, 1];
    var s = node.scale || [1, 1, 1];
    var x = r[0], y = r[1], z = r[2], w = r[3];
    var x2 = x + x, y2 = y + y, z2 = z + z;
    var xx = x * x2, xy = x * y2, xz = x * z2;
    var yy = y * y2, yz = y * z2, zz = z * z2;
    var wx = w * x2, wy = w * y2, wz = w * z2;
    return [
      (1 - (yy + zz)) * s[0], (xy + wz) * s[0], (xz - wy) * s[0], 0,
      (xy - wz) * s[1], (1 - (xx + zz)) * s[1], (yz + wx) * s[1], 0,
      (xz + wy) * s[2], (yz - wx) * s[2], (1 - (xx + yy)) * s[2], 0,
      t[0], t[1], t[2], 1
    ];
  }

  /* 法线用上三角的逆转置；非均匀缩放下不这么做会偏。 */
  function normalMatrix(m) {
    var a00 = m[0], a01 = m[1], a02 = m[2];
    var a10 = m[4], a11 = m[5], a12 = m[6];
    var a20 = m[8], a21 = m[9], a22 = m[10];
    var det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
    if (Math.abs(det) < 1e-12) return [1, 0, 0, 0, 1, 0, 0, 0, 1];
    var inv = 1 / det;
    /* 逆转置，写成列主序 3x3 展开 */
    return [
      (a11 * a22 - a12 * a21) * inv, (a12 * a20 - a10 * a22) * inv, (a10 * a21 - a11 * a20) * inv,
      (a02 * a21 - a01 * a22) * inv, (a00 * a22 - a02 * a20) * inv, (a01 * a20 - a00 * a21) * inv,
      (a01 * a12 - a02 * a11) * inv, (a02 * a10 - a00 * a12) * inv, (a00 * a11 - a01 * a10) * inv
    ];
  }

  function transform(matrix, positions) {
    var out = new Float32Array(positions.length);
    for (var i = 0; i < positions.length; i += 3) {
      var x = positions[i], y = positions[i + 1], z = positions[i + 2];
      out[i] = matrix[0] * x + matrix[4] * y + matrix[8] * z + matrix[12];
      out[i + 1] = matrix[1] * x + matrix[5] * y + matrix[9] * z + matrix[13];
      out[i + 2] = matrix[2] * x + matrix[6] * y + matrix[10] * z + matrix[14];
    }
    return out;
  }

  function transformNormals(nm, normals) {
    var out = new Float32Array(normals.length);
    for (var i = 0; i < normals.length; i += 3) {
      var x = normals[i], y = normals[i + 1], z = normals[i + 2];
      var nx = nm[0] * x + nm[3] * y + nm[6] * z;
      var ny = nm[1] * x + nm[4] * y + nm[7] * z;
      var nz = nm[2] * x + nm[5] * y + nm[8] * z;
      var len = Math.sqrt(nx * nx + ny * ny + nz * nz) || 1;
      out[i] = nx / len;
      out[i + 1] = ny / len;
      out[i + 2] = nz / len;
    }
    return out;
  }

  function colorOf(json, materialIndex) {
    var mat = json.materials && json.materials[materialIndex];
    var pbr = mat && mat.pbrMetallicRoughness;
    var c = (pbr && pbr.baseColorFactor) || [0.7, 0.7, 0.7, 1];
    return [c[0], c[1], c[2]];
  }

  function collect(json, buffers, nodeIndex, parentMatrix, parts) {
    var node = json.nodes[nodeIndex];
    var matrix = multiply(parentMatrix, fromNode(node));
    if (node.mesh != null) {
      var mesh = json.meshes[node.mesh];
      var nm = normalMatrix(matrix);
      for (var p = 0; p < mesh.primitives.length; p++) {
        var prim = mesh.primitives[p];
        if (prim.attributes.POSITION == null) continue;
        var pos = readAccessor(json, buffers, prim.attributes.POSITION).data;
        var nrm = prim.attributes.NORMAL != null
          ? readAccessor(json, buffers, prim.attributes.NORMAL).data
          : null;
        var idx;
        if (prim.indices != null) {
          var raw = readAccessor(json, buffers, prim.indices).data;
          idx = new Uint32Array(raw.length);
          for (var i = 0; i < raw.length; i++) idx[i] = raw[i];
        } else {
          idx = new Uint32Array(pos.length / 3);
          for (var j = 0; j < idx.length; j++) idx[j] = j;
        }
        parts.push({
          name: node.name || ('node' + nodeIndex),
          color: colorOf(json, prim.material),
          positions: transform(matrix, pos),
          normals: nrm ? transformNormals(nm, nrm) : null,
          indices: idx
        });
      }
    }
    var children = node.children || [];
    for (var c = 0; c < children.length; c++) collect(json, buffers, children[c], matrix, parts);
  }

  /* 读一个 glTF 文件，返回按 primitive 切好的部件。 */
  function load(url) {
    return global.fetch(url).then(function (res) {
      if (!res.ok) throw new Error('gltf ' + res.status);
      return res.json();
    }).then(function (json) {
      var binaries = [];
      var pending = [];
      for (var i = 0; i < json.buffers.length; i++) {
        var uri = json.buffers[i].uri || '';
        if (uri.indexOf('data:') === 0) {
          binaries[i] = decodeBase64(uri.slice(uri.indexOf(',') + 1));
        } else {
          pending.push(i);
        }
      }
      return Promise.all(pending.map(function (i) {
        return global.fetch(url.replace(/[^/]*$/, json.buffers[i].uri))
          .then(function (r) { return r.arrayBuffer(); })
          .then(function (buf) { binaries[i] = buf; });
      })).then(function () {
        var parts = [];
        var scene = json.scenes[json.scene || 0];
        var roots = (scene && scene.nodes) || json.nodes.map(function (_, i) { return i; });
        for (var r = 0; r < roots.length; r++) collect(json, binaries, roots[r], identity(), parts);
        return parts;
      });
    });
  }

  global.AEVUM_GLTF = { load: load };
})(window);
