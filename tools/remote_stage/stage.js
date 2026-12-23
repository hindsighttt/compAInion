// The phone app's stage: draws her with WebGL 2 ports of the desktop renderer (src/renderer.cpp) and model loader
// (src/avatar.cpp), using the PC's own GLSL, converted to GLSL ES 3.00 as it loads. The PC sends what its loader
// decided about the model once (the scene manifest), then her pose many times a second; this page interpolates
// between poses, lip-syncs to the voice it is actually playing and draws every frame itself.
//
// Served by tools/remote_bridge.py at /stage. The app injects window.__stage = {token, fps} before this runs;
// in a desktop browser, put them in the address instead: /stage#token=...&fps=20&debug=1
'use strict';
(function () {
  // --- Configuration and messages to the app ----------------------------------------------------------
  const hash = {};
  for (const part of location.hash.slice(1).split('&')) {
    if (!part) continue;
    const [key, value = ''] = part.split('=');
    hash[decodeURIComponent(key)] = decodeURIComponent(value);
  }
  const config = Object.assign({ fps: 20, debug: false }, window.__stage || {});
  const ready = () => !!config.token;
  if (hash.token) config.token = hash.token;
  if (hash.fps) config.fps = Number(hash.fps);
  if (hash.debug) config.debug = hash.debug === '1';
  const HEADERS = { 'ngrok-skip-browser-warning': '1' };
  const useToken = () => { HEADERS.Authorization = 'Bearer ' + config.token; };

  const post = message => {
    if (window.ReactNativeWebView) window.ReactNativeWebView.postMessage(JSON.stringify(message));
  };
  const statusLine = document.getElementById('status');
  function status(text, error) {
    statusLine.textContent = text || '';
    statusLine.className = error ? 'error' : '';
    statusLine.style.display = text ? 'block' : 'none';
    post(error ? { type: 'error', message: text } : { type: 'status', text: text || '' });
  }
  function fail(error) {
    const text = error && error.message ? error.message : String(error);
    console.error(error);
    status(text, true);
  }
  window.addEventListener('error', event => fail(event.error || event.message));
  window.addEventListener('unhandledrejection', event => fail(event.reason));

  // --- Small matrix library (column-major, like glm) ------------------------------------------------------
  const V = {
    sub: (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]],
    add: (a, b) => [a[0] + b[0], a[1] + b[1], a[2] + b[2]],
    scale: (a, s) => [a[0] * s, a[1] * s, a[2] * s],
    dot: (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2],
    cross: (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]],
    length: a => Math.hypot(a[0], a[1], a[2]),
    normalize: a => { const l = Math.hypot(a[0], a[1], a[2]) || 1; return [a[0] / l, a[1] / l, a[2] / l]; },
  };
  const M = {
    identity() { const m = new Float32Array(16); m[0] = m[5] = m[10] = m[15] = 1; return m; },
    multiply(a, b) {
      const o = new Float32Array(16);
      for (let c = 0; c < 4; ++c) {
        for (let r = 0; r < 4; ++r) {
          o[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
        }
      }
      return o;
    },
    perspective(fovy, aspect, near, far) {
      const f = 1 / Math.tan(fovy / 2), o = new Float32Array(16);
      o[0] = f / aspect; o[5] = f; o[10] = -(far + near) / (far - near); o[11] = -1;
      o[14] = -(2 * far * near) / (far - near);
      return o;
    },
    ortho(l, r, b, t, n, f) {
      const o = M.identity();
      o[0] = 2 / (r - l); o[5] = 2 / (t - b); o[10] = -2 / (f - n);
      o[12] = -(r + l) / (r - l); o[13] = -(t + b) / (t - b); o[14] = -(f + n) / (f - n);
      return o;
    },
    lookAt(eye, center, up) {
      const f = V.normalize(V.sub(center, eye)), s = V.normalize(V.cross(f, up)), u = V.cross(s, f);
      const o = M.identity();
      o[0] = s[0]; o[4] = s[1]; o[8] = s[2];
      o[1] = u[0]; o[5] = u[1]; o[9] = u[2];
      o[2] = -f[0]; o[6] = -f[1]; o[10] = -f[2];
      o[12] = -V.dot(s, eye); o[13] = -V.dot(u, eye); o[14] = V.dot(f, eye);
      return o;
    },
    invert(m) {
      const a00 = m[0], a01 = m[1], a02 = m[2], a03 = m[3], a10 = m[4], a11 = m[5], a12 = m[6], a13 = m[7];
      const a20 = m[8], a21 = m[9], a22 = m[10], a23 = m[11], a30 = m[12], a31 = m[13], a32 = m[14], a33 = m[15];
      const b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10, b02 = a00 * a13 - a03 * a10;
      const b03 = a01 * a12 - a02 * a11, b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
      const b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30, b08 = a20 * a33 - a23 * a30;
      const b09 = a21 * a32 - a22 * a31, b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
      const det = 1 / (b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06);
      const o = new Float32Array(16);
      o[0] = (a11 * b11 - a12 * b10 + a13 * b09) * det; o[1] = (a02 * b10 - a01 * b11 - a03 * b09) * det;
      o[2] = (a31 * b05 - a32 * b04 + a33 * b03) * det; o[3] = (a22 * b04 - a21 * b05 - a23 * b03) * det;
      o[4] = (a12 * b08 - a10 * b11 - a13 * b07) * det; o[5] = (a00 * b11 - a02 * b08 + a03 * b07) * det;
      o[6] = (a32 * b02 - a30 * b05 - a33 * b01) * det; o[7] = (a20 * b05 - a22 * b02 + a23 * b01) * det;
      o[8] = (a10 * b10 - a11 * b08 + a13 * b06) * det; o[9] = (a01 * b08 - a00 * b10 - a03 * b06) * det;
      o[10] = (a30 * b04 - a31 * b02 + a33 * b00) * det; o[11] = (a21 * b02 - a20 * b04 - a23 * b00) * det;
      o[12] = (a11 * b07 - a10 * b09 - a12 * b06) * det; o[13] = (a00 * b09 - a01 * b07 + a02 * b06) * det;
      o[14] = (a31 * b01 - a30 * b03 - a32 * b00) * det; o[15] = (a20 * b03 - a21 * b01 + a22 * b00) * det;
      return o;
    },
    mat3: m => new Float32Array([m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]]),
    // A 4x3 (columns of xyz, as the pose carries them) to a full 4x4.
    from43(source, at) {
      const o = new Float32Array(16);
      for (let c = 0; c < 4; ++c) {
        o[c * 4] = source[at + c * 3]; o[c * 4 + 1] = source[at + c * 3 + 1]; o[c * 4 + 2] = source[at + c * 3 + 2];
      }
      o[15] = 1;
      return o;
    },
    transform: (m, p) => [
      m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12], m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13],
      m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14], m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15]],
  };
  function half(bits) {
    const exponent = (bits >> 10) & 0x1f, fraction = bits & 0x3ff, sign = bits & 0x8000 ? -1 : 1;
    if (exponent === 0) return sign * fraction * 5.960464477539063e-8;
    if (exponent === 31) return fraction ? NaN : sign * Infinity;
    return sign * Math.pow(2, exponent - 15) * (1 + fraction / 1024);
  }

  // --- Render settings (render.cfg text from the PC, same keys as src/render_settings_fields.hpp) -----------
  const DEFAULTS = {
    'lighting.enabled': true, 'lighting.toon': true, 'lighting.toon_bands': 3, 'lighting.toon_softness': 0.15,
    'lighting.toon_diffuse': 0.42, 'lighting.toon_shadow_tint': [0.72, 0.76, 0.86],
    'lighting.ambient_sky': [0.78, 0.86, 1], 'lighting.ambient_ground': [0.62, 0.56, 0.55],
    'lighting.ambient_intensity': 0.55, 'lighting.key_direction': [-0.304, 0.391, 0.869],
    'lighting.key_color': [1, 1, 1], 'lighting.key_intensity': 2.3, 'lighting.fill_direction': [0.8, 0.45, -0.7],
    'lighting.fill_color': [0.6, 0.76, 1], 'lighting.fill_intensity': 0, 'lighting.specular': 1,
    'lighting.exposure': 0, 'lighting.tone_mapping': false, 'lighting.background': [0.005, 0.006, 0.008],
    'style.studio_toon': false, 'style.face_map': true, 'style.face_softness': 0.02, 'style.toon_maps': 1,
    'style.matcap_strength': 0.32, 'style.palette_strength': 1, 'style.palette_midpoint': 0.5,
    'style.palette_shadow_band': 0.25, 'style.palette_softness': 0.05, 'style.toon_specular': 0.1,
    'style.outline': true, 'style.outline_width': 0.9, 'style.outline_color': [0.012, 0.008, 0.015],
    'style.outline_tint': 0.55, 'style.rim': true, 'style.rim_color': [0.76, 0.86, 1], 'style.rim_strength': 0.13,
    'style.rim_power': 3, 'style.rim_depth_pixels': 3, 'style.rim_depth_threshold': 0.009,
    'ao.enabled': true, 'ao.samples': 24, 'ao.scale': 0.5, 'ao.radius': 0.18, 'ao.bias': 0.008, 'ao.strength': 1.35,
    'ao.power': 1.2, 'ao.blur_radius': 2, 'ao.depth_sharpness': 12, 'ao.normal_sharpness': 8,
    'shadows.enabled': true, 'shadows.resolution': 2048, 'shadows.strength': 0.85, 'shadows.bias': 0.0004,
    'shadows.slope_bias': 0.002, 'shadows.filter_radius': 1, 'shadows.filter_spacing': 1, 'shadows.padding': 1.35,
    'shadows.blended_casters': false, 'shadows.blend_cutoff': 0.65, 'aa.msaa': 4,
  };
  function parseSettings(text) {
    const values = Object.assign({}, DEFAULTS);
    for (const line of text.split('\n')) {
      const trimmed = line.trim();
      const equals = trimmed.indexOf('=');
      if (!trimmed || trimmed[0] === '#' || equals < 0) continue;
      const key = trimmed.slice(0, equals).trim(), raw = trimmed.slice(equals + 1).trim();
      if (raw === 'true' || raw === 'false') values[key] = raw === 'true';
      else if (raw.includes(',')) values[key] = raw.split(',').map(Number);
      else if (raw !== '' && !isNaN(Number(raw))) values[key] = Number(raw);
      else values[key] = raw;
    }
    return values;
  }

  // --- WebGL 2 ------------------------------------------------------------------------------------------
  const canvas = document.getElementById('stage');
  const gl = canvas.getContext('webgl2', {
    alpha: true, premultipliedAlpha: true, antialias: false, depth: false, stencil: false,
    preserveDrawingBuffer: false, powerPreference: 'high-performance',
  });
  if (!gl) {
    status('This phone has no WebGL 2, which drawing her needs.', true);
    return;
  }
  const floatTargets = !!(gl.getExtension('EXT_color_buffer_float') || gl.getExtension('EXT_color_buffer_half_float'));
  const limits = {
    texture: gl.getParameter(gl.MAX_TEXTURE_SIZE),
    render: Math.min(gl.getParameter(gl.MAX_RENDERBUFFER_SIZE), gl.getParameter(gl.MAX_TEXTURE_SIZE)),
    samples: gl.getParameter(gl.MAX_SAMPLES),
  };

  // GLSL 3.30 core to GLSL ES 3.00. The joint matrices live in a buffer texture on the PC and in a 2D float
  // texture here, 1024 texels wide.
  const JOINT_ROW = 1024;
  function toEs(source) {
    let text = source.replace(/^﻿/, '').replace(/#version 330 core/,
      '#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\n' +
      'precision highp sampler2DShadow;');
    text = text.replace(/texelFetch\(jointMatrices,\s*([^()]*?)\)/g, 'jointTexel($1)');
    text = text.replace(/uniform samplerBuffer jointMatrices;/,
      'uniform highp sampler2D jointMatrices;\nvec4 jointTexel(int i) { return texelFetch(jointMatrices, ivec2(i % ' +
      JOINT_ROW + ', i / ' + JOINT_ROW + '), 0); }');
    return text;
  }

  class Program {
    constructor(sources, vertex, fragment, shared) {
      const fragmentText = shared ? sources[shared] + '\n#line 1 1\n' + sources[fragment] : sources[fragment];
      const id = gl.createProgram();
      const attach = (stage, text, name) => {
        const shader = gl.createShader(stage);
        gl.shaderSource(shader, toEs(text));
        gl.compileShader(shader);
        if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
          throw new Error(name + ' shader compilation failed: ' + gl.getShaderInfoLog(shader));
        }
        gl.attachShader(id, shader);
        gl.deleteShader(shader);
      };
      attach(gl.VERTEX_SHADER, sources[vertex], vertex);
      attach(gl.FRAGMENT_SHADER, fragmentText, shared ? shared + ' + ' + fragment : fragment);
      gl.linkProgram(id);
      if (!gl.getProgramParameter(id, gl.LINK_STATUS)) {
        throw new Error(vertex + ' + ' + fragment + ' linking failed: ' + gl.getProgramInfoLog(id));
      }
      this.id = id;
      this.locations = new Map();
    }
    use() { gl.useProgram(this.id); return this; }
    at(name) {
      if (!this.locations.has(name)) this.locations.set(name, gl.getUniformLocation(this.id, name));
      return this.locations.get(name);
    }
    i(name, value) { gl.uniform1i(this.at(name), value | 0); }
    b(name, value) { gl.uniform1i(this.at(name), value ? 1 : 0); }
    f(name, value) { gl.uniform1f(this.at(name), value); }
    v2(name, value) { gl.uniform2fv(this.at(name), value); }
    v3(name, value) { gl.uniform3fv(this.at(name), value); }
    v4(name, value) { gl.uniform4fv(this.at(name), value); }
    m3(name, value) { gl.uniformMatrix3fv(this.at(name), false, value); }
    m4(name, value) { gl.uniformMatrix4fv(this.at(name), false, value); }
  }

  function geometryProgram(sources, fragment) {
    const program = new Program(sources, 'avatar.vert', fragment, 'mesh_inputs.glsl').use();
    const units = { baseTexture: 0, jointMatrices: 1, materialTexture: 2, shadowMap: 3, aoMap: 4, normalMap: 5,
                    occlusionMap: 6, matcapAtlas: 7, rimDepth: 8, toonPalette: 9 };
    for (const name in units) program.i(name, units[name]);
    return program;
  }

  function makePrograms(sources) {
    const programs = {
      lit: geometryProgram(sources, 'lighting.frag'),
      normals: geometryProgram(sources, 'normals.frag'),
      shadowMap: geometryProgram(sources, 'shadow.frag'),
      outline: geometryProgram(sources, 'outline.frag'),
      occlusion: new Program(sources, 'fullscreen.vert', 'ao.frag', 'screen_inputs.glsl'),
      blur: new Program(sources, 'fullscreen.vert', 'ao_blur.frag', 'screen_inputs.glsl'),
      composite: new Program(sources, 'fullscreen.vert', 'composite.frag'),
    };
    for (const program of [programs.occlusion, programs.blur]) {
      program.use();
      program.i('sceneDepth', 0);
      program.i('sceneNormals', 1);
    }
    programs.blur.i('sourceAo', 2);
    programs.composite.use();
    programs.composite.i('sceneColor', 0);
    programs.composite.i('debugTexture', 1);
    gl.useProgram(null);
    return programs;
  }

  function bindTexture(unit, texture) {
    gl.activeTexture(gl.TEXTURE0 + unit);
    gl.bindTexture(gl.TEXTURE_2D, texture || null);
  }
  function allocateTexture(width, height, internal, format, type, filter) {
    const texture = gl.createTexture();
    bindTexture(0, texture);
    gl.texImage2D(gl.TEXTURE_2D, 0, internal, width, height, 0, format, type, null);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, filter);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, filter);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    return texture;
  }
  function checkFramebuffer(name) {
    const result = gl.checkFramebufferStatus(gl.FRAMEBUFFER);
    if (result !== gl.FRAMEBUFFER_COMPLETE) throw new Error(name + ' framebuffer is unavailable (status ' + result + ')');
  }
  function destroyTargets(targets) {
    for (const key in targets || {}) {
      const value = targets[key];
      if (value instanceof WebGLTexture) gl.deleteTexture(value);
      else if (value instanceof WebGLFramebuffer) gl.deleteFramebuffer(value);
      else if (value instanceof WebGLRenderbuffer) gl.deleteRenderbuffer(value);
    }
  }
  const colorFormat = () => (floatTargets ? [gl.RGBA16F, gl.HALF_FLOAT] : [gl.RGBA8, gl.UNSIGNED_BYTE]);

  function colorTargets(width, height, requested) {
    const [internal, type] = colorFormat();
    const t = { width, height, requested, samples: 0 };
    t.color = allocateTexture(width, height, internal, gl.RGBA, type, gl.LINEAR);
    t.resolved = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, t.resolved);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t.color, 0);
    checkFramebuffer('Scene color');
    for (let candidate = requested; candidate >= 2; candidate = Math.floor(candidate / 2)) {
      if (candidate > limits.samples) continue;
      t.multisample = gl.createFramebuffer();
      t.colorMsaa = gl.createRenderbuffer();
      t.depth = gl.createRenderbuffer();
      gl.bindFramebuffer(gl.FRAMEBUFFER, t.multisample);
      gl.bindRenderbuffer(gl.RENDERBUFFER, t.colorMsaa);
      gl.renderbufferStorageMultisample(gl.RENDERBUFFER, candidate, internal, width, height);
      gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.RENDERBUFFER, t.colorMsaa);
      gl.bindRenderbuffer(gl.RENDERBUFFER, t.depth);
      gl.renderbufferStorageMultisample(gl.RENDERBUFFER, candidate, gl.DEPTH_COMPONENT24, width, height);
      gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, t.depth);
      if (gl.checkFramebufferStatus(gl.FRAMEBUFFER) === gl.FRAMEBUFFER_COMPLETE && gl.getError() === gl.NO_ERROR) {
        t.samples = candidate;
        return t;
      }
      gl.deleteFramebuffer(t.multisample);
      gl.deleteRenderbuffer(t.colorMsaa);
      gl.deleteRenderbuffer(t.depth);
      t.multisample = t.colorMsaa = t.depth = null;
    }
    t.depth = gl.createRenderbuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, t.resolved);
    gl.bindRenderbuffer(gl.RENDERBUFFER, t.depth);
    gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT24, width, height);
    gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, t.depth);
    checkFramebuffer('Single-sample scene');
    return t;
  }

  function geometryTargets(width, height) {
    const [internal, type] = colorFormat();
    const t = { width, height };
    t.normal = allocateTexture(width, height, internal, gl.RGBA, type, gl.NEAREST);
    t.depth = allocateTexture(width, height, gl.DEPTH_COMPONENT24, gl.DEPTH_COMPONENT, gl.UNSIGNED_INT, gl.NEAREST);
    t.fbo = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, t.fbo);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t.normal, 0);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.TEXTURE_2D, t.depth, 0);
    checkFramebuffer('Normals and depth');
    return t;
  }

  function occlusionTargets(width, height) {
    const t = { width, height, maps: [], fbos: [] };
    for (let i = 0; i < 2; ++i) {
      t.maps[i] = allocateTexture(width, height, gl.R8, gl.RED, gl.UNSIGNED_BYTE, gl.LINEAR);
      t.fbos[i] = gl.createFramebuffer();
      gl.bindFramebuffer(gl.FRAMEBUFFER, t.fbos[i]);
      gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t.maps[i], 0);
      checkFramebuffer('Ambient occlusion');
    }
    return t;
  }

  function shadowTarget(resolution) {
    const t = { resolution };
    t.depth = allocateTexture(resolution, resolution, gl.DEPTH_COMPONENT24, gl.DEPTH_COMPONENT, gl.UNSIGNED_INT,
                              gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_COMPARE_MODE, gl.COMPARE_REF_TO_TEXTURE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_COMPARE_FUNC, gl.LEQUAL);
    t.fbo = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, t.fbo);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.TEXTURE_2D, t.depth, 0);
    gl.drawBuffers([gl.NONE]);
    gl.readBuffer(gl.NONE);
    checkFramebuffer('Shadow map');
    return t;
  }

  function beginTarget(framebuffer, width, height, depth) {
    gl.bindFramebuffer(gl.FRAMEBUFFER, framebuffer);
    gl.viewport(0, 0, width, height);
    if (depth) {
      gl.enable(gl.DEPTH_TEST);
      gl.depthMask(true);
    } else {
      gl.disable(gl.DEPTH_TEST);
    }
  }

  // --- The model: the PC's GLB, decoded the way src/avatar.cpp does it ----------------------------------------
  const COMPONENTS = { SCALAR: 1, VEC2: 2, VEC3: 3, VEC4: 4, MAT2: 4, MAT3: 9, MAT4: 16 };
  const SIZE = { 5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4 };
  function readComponent(view, at, type, normalized) {
    switch (type) {
      case 5126: return view.getFloat32(at, true);
      case 5121: { const v = view.getUint8(at); return normalized ? v / 255 : v; }
      case 5123: { const v = view.getUint16(at, true); return normalized ? v / 65535 : v; }
      case 5125: return view.getUint32(at, true);
      case 5120: { const v = view.getInt8(at); return normalized ? Math.max(v / 127, -1) : v; }
      case 5122: { const v = view.getInt16(at, true); return normalized ? Math.max(v / 32767, -1) : v; }
      default: throw new Error('Unknown accessor component type ' + type);
    }
  }

  function parseGlb(buffer) {
    const view = new DataView(buffer);
    if (view.getUint32(0, true) !== 0x46546c67) throw new Error('The model is not a GLB file');
    let offset = 12, json = null, bin = null;
    while (offset + 8 <= buffer.byteLength) {
      const length = view.getUint32(offset, true), type = view.getUint32(offset + 4, true);
      const start = offset + 8;
      if (type === 0x4e4f534a) json = JSON.parse(new TextDecoder().decode(new Uint8Array(buffer, start, length)));
      else if (type === 0x004e4942) bin = new Uint8Array(buffer, start, length);
      offset = start + length;
    }
    if (!json || !bin) throw new Error('The model has no embedded geometry');
    return { json, bin };
  }

  function bufferViewBytes(model, index, extraOffset) {
    const bufferView = model.json.bufferViews[index];
    return new DataView(model.bin.buffer, model.bin.byteOffset + (bufferView.byteOffset || 0) + (extraOffset || 0));
  }

  // cgltf_accessor_unpack_floats: every component as a float, normalized integers scaled, sparse values applied.
  function unpack(model, index) {
    if (index === undefined || index === null) return null;
    const accessor = model.json.accessors[index];
    const width = COMPONENTS[accessor.type];
    const out = new Float32Array(accessor.count * width);
    if (accessor.bufferView !== undefined) {
      const bufferView = model.json.bufferViews[accessor.bufferView];
      const size = SIZE[accessor.componentType];
      const stride = bufferView.byteStride || size * width;
      const start = model.bin.byteOffset + (bufferView.byteOffset || 0) + (accessor.byteOffset || 0);
      if (accessor.componentType === 5126 && stride === 4 * width && start % 4 === 0) {
        out.set(new Float32Array(model.bin.buffer, start, accessor.count * width));
      } else {
        const view = new DataView(model.bin.buffer, start);
        for (let i = 0; i < accessor.count; ++i) {
          for (let c = 0; c < width; ++c) {
            out[i * width + c] = readComponent(view, i * stride + c * size, accessor.componentType, accessor.normalized);
          }
        }
      }
    }
    if (accessor.sparse) {
      const sparse = accessor.sparse;
      const indices = bufferViewBytes(model, sparse.indices.bufferView, sparse.indices.byteOffset);
      const values = bufferViewBytes(model, sparse.values.bufferView, sparse.values.byteOffset);
      const indexSize = SIZE[sparse.indices.componentType], valueSize = SIZE[accessor.componentType];
      for (let k = 0; k < sparse.count; ++k) {
        const target = readComponent(indices, k * indexSize, sparse.indices.componentType, false);
        for (let c = 0; c < width; ++c) {
          out[target * width + c] = readComponent(values, (k * width + c) * valueSize, accessor.componentType,
                                                  accessor.normalized);
        }
      }
    }
    return { data: out, width, count: accessor.count };
  }

  function unpackIndices(model, index) {
    const accessor = model.json.accessors[index];
    const bufferView = model.json.bufferViews[accessor.bufferView];
    const size = SIZE[accessor.componentType];
    const stride = bufferView.byteStride || size;
    const view = bufferViewBytes(model, accessor.bufferView, accessor.byteOffset);
    const out = new Uint32Array(accessor.count);
    for (let i = 0; i < accessor.count; ++i) out[i] = readComponent(view, i * stride, accessor.componentType, false);
    return out;
  }

  // PNGs are decoded here, like stb_image on the PC: browsers may premultiply alpha or colour-manage images,
  // which would change the toon data maps' exact codes.
  async function decodePng(bytes) {
    if (typeof DecompressionStream === 'undefined') return null;
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    if (bytes.length < 8 || view.getUint32(0) !== 0x89504e47) return null;
    let at = 8, width = 0, height = 0, depth = 0, type = 0, interlace = 0, palette = null, transparency = null;
    const data = [];
    while (at + 8 <= bytes.length) {
      const length = view.getUint32(at);
      const kind = String.fromCharCode(bytes[at + 4], bytes[at + 5], bytes[at + 6], bytes[at + 7]);
      const chunk = bytes.subarray(at + 8, at + 8 + length);
      if (kind === 'IHDR') {
        width = view.getUint32(at + 8); height = view.getUint32(at + 12);
        depth = bytes[at + 16]; type = bytes[at + 17]; interlace = bytes[at + 20];
      } else if (kind === 'PLTE') palette = chunk;
      else if (kind === 'tRNS') transparency = chunk;
      else if (kind === 'IDAT') data.push(chunk);
      else if (kind === 'IEND') break;
      at += 12 + length;
    }
    const channels = { 0: 1, 2: 3, 3: 1, 4: 2, 6: 4 }[type];
    if (!channels || interlace || (depth !== 8 && depth !== 16) || (type === 3 && depth !== 8)) return null;
    const stream = new Blob(data).stream().pipeThrough(new DecompressionStream('deflate'));
    const raw = new Uint8Array(await new Response(stream).arrayBuffer());
    const bpp = channels * depth / 8, stride = width * bpp;
    if (raw.length < height * (stride + 1)) throw new Error('A model texture is truncated');
    const pixels = new Uint8Array(height * stride);
    let previous = new Uint8Array(stride), source = 0;
    for (let y = 0; y < height; ++y) {
      const filter = raw[source++];
      const line = pixels.subarray(y * stride, (y + 1) * stride);
      if (filter === 0) {
        line.set(raw.subarray(source, source + stride));
      } else if (filter === 1) {
        for (let x = 0; x < stride; ++x) line[x] = raw[source + x] + (x >= bpp ? line[x - bpp] : 0);
      } else if (filter === 2) {
        for (let x = 0; x < stride; ++x) line[x] = raw[source + x] + previous[x];
      } else if (filter === 3) {
        for (let x = 0; x < stride; ++x) line[x] = raw[source + x] + (((x >= bpp ? line[x - bpp] : 0) + previous[x]) >> 1);
      } else if (filter === 4) {
        for (let x = 0; x < stride; ++x) {
          const a = x >= bpp ? line[x - bpp] : 0, b = previous[x], c = x >= bpp ? previous[x - bpp] : 0;
          const p = a + b - c, pa = Math.abs(p - a), pb = Math.abs(p - b), pc = Math.abs(p - c);
          line[x] = raw[source + x] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
        }
      } else {
        throw new Error('A model texture uses an unknown PNG filter');
      }
      source += stride;
      previous = line;
    }
    if (type === 6 && depth === 8) return { width, height, rgba: pixels };
    const rgba = new Uint8Array(width * height * 4);
    const sample = (i, c) => pixels[(i * channels + c) * (depth / 8)]; // 16-bit: the high byte, as stb does.
    for (let i = 0; i < width * height; ++i) {
      const o = i * 4;
      if (type === 3) {
        const entry = pixels[i];
        rgba[o] = palette[entry * 3]; rgba[o + 1] = palette[entry * 3 + 1]; rgba[o + 2] = palette[entry * 3 + 2];
        rgba[o + 3] = transparency && entry < transparency.length ? transparency[entry] : 255;
      } else if (type === 0 || type === 4) {
        rgba[o] = rgba[o + 1] = rgba[o + 2] = sample(i, 0);
        rgba[o + 3] = type === 4 ? sample(i, 1) : 255;
      } else {
        rgba[o] = sample(i, 0); rgba[o + 1] = sample(i, 1); rgba[o + 2] = sample(i, 2);
        rgba[o + 3] = type === 6 ? sample(i, 3) : 255;
      }
    }
    return { width, height, rgba };
  }

  async function decodeImage(model, index) {
    const image = model.json.images[index];
    if (image.bufferView === undefined) throw new Error('Model textures must be embedded in the GLB');
    const bufferView = model.json.bufferViews[image.bufferView];
    const bytes = model.bin.subarray(bufferView.byteOffset || 0, (bufferView.byteOffset || 0) + bufferView.byteLength);
    const png = await decodePng(bytes);
    if (png) return png;
    const url = URL.createObjectURL(new Blob([bytes], { type: image.mimeType || 'image/png' }));
    try {
      const element = new Image();
      element.src = url;
      await element.decode();
      return { element };
    } finally {
      URL.revokeObjectURL(url);
    }
  }

  function makeWhite() {
    const texture = gl.createTexture();
    bindTexture(0, texture);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.SRGB8_ALPHA8, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([255, 255, 255, 255]));
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    return texture;
  }

  async function loadAvatar(model, scene) {
    const json = model.json;
    if ((json.nodes || []).length !== scene.nodes) throw new Error('The model file does not match the PC (node count)');
    const avatar = { scene, primitives: [], textures: new Map(), white: makeWhite(), jointCount: scene.joints };

    // Textures: decode each image once, upload once per colour space, filtered as the glTF sampler says.
    const images = new Map();
    const wanted = new Map();
    const want = (index, srgb) => { if (index >= 0) wanted.set(index + (srgb ? ':s' : ':l'), [index, srgb]); };
    for (const info of scene.primitives) {
      want(info.maps[0].texture, true);
      for (let m = 1; m < 4; ++m) want(info.maps[m].texture, false);
    }
    want(scene.matcap, true);
    want(scene.palette, false);
    // Each decoded image is dropped after its last upload: all of them at once can be hundreds of megabytes,
    // more than a phone's browser process may hold.
    const uses = new Map();
    for (const [, [index]] of wanted) {
      const source = json.textures[index].source;
      uses.set(source, (uses.get(source) || 0) + 1);
    }
    let done = 0;
    for (const [key, [index, srgb]] of wanted) {
      status('Preparing her textures… ' + Math.round((done++ / wanted.size) * 100) + '%');
      const texture = json.textures[index];
      if (texture.source === undefined) throw new Error('A model texture has no image');
      if (!images.has(texture.source)) images.set(texture.source, decodeImage(model, texture.source));
      const image = await images.get(texture.source);
      uses.set(texture.source, uses.get(texture.source) - 1);
      if (!uses.get(texture.source)) images.delete(texture.source);
      const handle = gl.createTexture();
      bindTexture(0, handle);
      gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
      gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, false);
      gl.pixelStorei(gl.UNPACK_COLORSPACE_CONVERSION_WEBGL, gl.NONE);
      gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
      const internal = srgb ? gl.SRGB8_ALPHA8 : gl.RGBA8;
      if (image.rgba) {
        if (image.width > limits.texture || image.height > limits.texture) {
          throw new Error("A model texture exceeds this phone's texture size limit");
        }
        gl.texImage2D(gl.TEXTURE_2D, 0, internal, image.width, image.height, 0, gl.RGBA, gl.UNSIGNED_BYTE, image.rgba);
      } else {
        gl.texImage2D(gl.TEXTURE_2D, 0, internal, gl.RGBA, gl.UNSIGNED_BYTE, image.element);
      }
      const sampler = texture.sampler !== undefined ? json.samplers[texture.sampler] : null;
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, sampler && sampler.minFilter ? sampler.minFilter : gl.LINEAR_MIPMAP_LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, sampler && sampler.magFilter ? sampler.magFilter : gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, sampler && sampler.wrapS ? sampler.wrapS : gl.REPEAT);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, sampler && sampler.wrapT ? sampler.wrapT : gl.REPEAT);
      gl.generateMipmap(gl.TEXTURE_2D);
      avatar.textures.set(key, handle);
    }
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
    const textureOf = (index, srgb) => (index >= 0 ? avatar.textures.get(index + (srgb ? ':s' : ':l')) : avatar.white);
    avatar.matcap = scene.matcap >= 0 ? textureOf(scene.matcap, true) : null;
    avatar.palette = scene.palette >= 0 ? textureOf(scene.palette, false) : null;

    status('Building her mesh…');
    for (const info of scene.primitives) {
      const source = json.meshes[info.mesh].primitives[info.primitive];
      const node = json.nodes[info.node];
      const attributes = source.attributes;
      const positions = unpack(model, attributes.POSITION);
      const count = positions.count;
      const normals = unpack(model, attributes.NORMAL);
      const uv = info.maps.map(map => {
        const out = new Float32Array(count * 2);
        if (map.texture < 0) return out;
        const values = unpack(model, attributes['TEXCOORD_' + map.set]);
        if (!values) return out;
        const [ox, oy, m00, m01, m10, m11] = map.transform;
        for (let i = 0; i < count; ++i) {
          const u = values.data[i * 2], v = values.data[i * 2 + 1];
          out[i * 2] = ox + m00 * u + m10 * v;
          out[i * 2 + 1] = oy + m01 * u + m11 * v;
        }
        return out;
      });
      const joints = new Uint32Array(count * 4);
      const weights = new Float32Array(count * 4);
      if (info.skin >= 0) {
        const jointData = unpack(model, attributes.JOINTS_0), weightData = unpack(model, attributes.WEIGHTS_0);
        if (!jointData || !weightData) throw new Error('Skinned mesh is missing joints or weights');
        const skinJoints = json.skins[node.skin].joints.length;
        for (let i = 0; i < count; ++i) {
          let total = 0;
          for (let k = 0; k < 4; ++k) total += weightData.data[i * 4 + k];
          for (let k = 0; k < 4; ++k) {
            const joint = jointData.data[i * 4 + k];
            weights[i * 4 + k] = total > 0 ? weightData.data[i * 4 + k] / total : weightData.data[i * 4 + k];
            joints[i * 4 + k] = joint >= skinJoints ? 0 : joint;
          }
        }
      }
      const colors = new Float32Array(count * 4).fill(1);
      // The second set names each part of the eye: its red value picks the part's tint and opacity in the palette.
      const eyeParts = info.toonData === 4 && attributes.COLOR_1 !== undefined;
      const colorData = unpack(model, eyeParts ? attributes.COLOR_1 : attributes.COLOR_0);
      if (colorData) {
        for (let i = 0; i < count; ++i) {
          for (let c = 0; c < colorData.width; ++c) colors[i * 4 + c] = colorData.data[i * colorData.width + c];
        }
      }

      const primitive = Object.assign({}, info, { vao: gl.createVertexArray(), count: 0, indexed: false });
      gl.bindVertexArray(primitive.vao);
      const buffer = (location, values, size, integer, usage) => {
        const handle = gl.createBuffer();
        gl.bindBuffer(gl.ARRAY_BUFFER, handle);
        gl.bufferData(gl.ARRAY_BUFFER, values, usage || gl.STATIC_DRAW);
        gl.enableVertexAttribArray(location);
        if (integer) gl.vertexAttribIPointer(location, size, gl.UNSIGNED_INT, 0, 0);
        else gl.vertexAttribPointer(location, size, gl.FLOAT, false, 0, 0);
        return handle;
      };
      const targets = source.targets || [];
      primitive.morph = null;
      if (targets.length) {
        const morph = { targets: [], applied: null, basePositions: positions.data.slice(), baseNormals: null };
        let normalTargets = false;
        for (const target of targets) {
          const sparse = (values) => {
            const vertices = [], deltas = [];
            if (!values) return { vertices: new Uint32Array(0), deltas: new Float32Array(0) };
            for (let v = 0; v < values.count; ++v) {
              const x = values.data[v * 3], y = values.data[v * 3 + 1], z = values.data[v * 3 + 2];
              if (x === 0 && y === 0 && z === 0) continue;
              vertices.push(v);
              deltas.push(x, y, z);
            }
            return { vertices: new Uint32Array(vertices), deltas: new Float32Array(deltas) };
          };
          const entry = { positions: sparse(unpack(model, target.POSITION)), normals: sparse(unpack(model, target.NORMAL)) };
          normalTargets = normalTargets || entry.normals.vertices.length > 0;
          morph.targets.push(entry);
        }
        if (normalTargets) morph.baseNormals = (normals ? normals.data : new Float32Array(count * 3)).slice();
        morph.positions = new Float32Array(morph.basePositions);
        morph.normals = morph.baseNormals ? new Float32Array(morph.baseNormals) : null;
        primitive.morph = morph;
      }
      primitive.positionBuffer = buffer(0, positions.data, 3, false, primitive.morph ? gl.DYNAMIC_DRAW : gl.STATIC_DRAW);
      primitive.normalBuffer = buffer(1, normals ? normals.data : new Float32Array(count * 3), 3, false,
                                      primitive.morph && primitive.morph.baseNormals ? gl.DYNAMIC_DRAW : gl.STATIC_DRAW);
      buffer(2, uv[0], 2);
      buffer(3, joints, 4, true);
      buffer(4, weights, 4);
      buffer(5, colors, 4);
      buffer(6, uv[1], 2);
      buffer(7, uv[2], 2);
      buffer(8, uv[3], 2);
      if (source.indices !== undefined) {
        const indices = unpackIndices(model, source.indices);
        const handle = gl.createBuffer();
        gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, handle);
        gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, indices, gl.STATIC_DRAW);
        primitive.count = indices.length;
        primitive.indexed = true;
      } else {
        primitive.count = count;
      }
      gl.bindVertexArray(null);
      primitive.texture = textureOf(info.maps[0].texture, true);
      primitive.materialTexture = textureOf(info.maps[1].texture, false);
      primitive.normalTexture = textureOf(info.maps[2].texture, false);
      primitive.occlusionTexture = textureOf(info.maps[3].texture, false);
      avatar.primitives.push(primitive);
    }

    // Joint matrices: a float texture, four texels (columns) per matrix.
    avatar.jointRows = Math.max(1, Math.ceil(scene.joints * 4 / JOINT_ROW));
    avatar.jointData = new Float32Array(JOINT_ROW * avatar.jointRows * 4);
    avatar.jointTexture = gl.createTexture();
    bindTexture(0, avatar.jointTexture);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA32F, JOINT_ROW, avatar.jointRows, 0, gl.RGBA, gl.FLOAT, avatar.jointData);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    avatar.nodeSlot = new Map(scene.meshNodes.map((node, slot) => [node, slot]));
    avatar.morphSlot = new Map();
    let weightOffset = 0;
    for (const [node, count] of scene.morphNodes) {
      avatar.morphSlot.set(node, { offset: weightOffset, count });
      weightOffset += count;
    }
    avatar.weightCount = weightOffset;
    return avatar;
  }

  function applyMorphs(avatar, weightsOf) {
    for (const primitive of avatar.primitives) {
      const morph = primitive.morph;
      if (!morph) continue;
      const weights = weightsOf(primitive.node);
      if (!weights) continue;
      if (morph.applied && morph.applied.length === weights.length && morph.applied.every((w, i) => w === weights[i])) continue;
      morph.applied = weights.slice();
      morph.positions.set(morph.basePositions);
      if (morph.normals) morph.normals.set(morph.baseNormals);
      for (let j = 0; j < weights.length && j < morph.targets.length; ++j) {
        const weight = weights[j];
        if (weight === 0) continue;
        const target = morph.targets[j];
        for (const [list, out] of [[target.positions, morph.positions], [target.normals, morph.normals]]) {
          if (!out) continue;
          const { vertices, deltas } = list;
          for (let k = 0; k < vertices.length; ++k) {
            const v = vertices[k] * 3;
            out[v] += weight * deltas[k * 3];
            out[v + 1] += weight * deltas[k * 3 + 1];
            out[v + 2] += weight * deltas[k * 3 + 2];
          }
        }
      }
      gl.bindBuffer(gl.ARRAY_BUFFER, primitive.positionBuffer);
      gl.bufferData(gl.ARRAY_BUFFER, morph.positions, gl.DYNAMIC_DRAW);
      if (morph.normals) {
        gl.bindBuffer(gl.ARRAY_BUFFER, primitive.normalBuffer);
        gl.bufferData(gl.ARRAY_BUFFER, morph.normals, gl.DYNAMIC_DRAW);
      }
    }
  }

  // --- Poses from the PC -----------------------------------------------------------------------------------
  // Decoded to plain arrays: joints as 4x3 matrices, mesh node transforms as 4x3, morph weights before speech.
  function decodePose(buffer, offset, scene) {
    const view = new DataView(buffer, offset);
    const format = view.getUint8(0), flags = view.getUint8(1), count = view.getUint16(2, true);
    if (format !== 2 || count !== scene.joints) throw new Error('The pose does not match the scene; update the app');
    const ground = [view.getFloat32(4, true), view.getFloat32(8, true), view.getFloat32(12, true)];
    const center = [view.getFloat32(16, true), view.getFloat32(20, true), view.getFloat32(24, true)];
    const range = view.getFloat32(28, true);
    const mask = 32;
    let at = mask + Math.ceil(count / 8);
    const joints = new Float32Array(count * 12);
    for (let j = 0; j < count; ++j) {
      const o = j * 12;
      if (!(view.getUint8(mask + (j >> 3)) & (1 << (j & 7)))) {
        const x = view.getInt16(at, true) / 32767, y = view.getInt16(at + 2, true) / 32767;
        const z = view.getInt16(at + 4, true) / 32767, w = view.getInt16(at + 6, true) / 32767;
        const l = Math.hypot(x, y, z, w) || 1;
        const qx = x / l, qy = y / l, qz = z / l, qw = w / l;
        joints[o] = 1 - 2 * (qy * qy + qz * qz); joints[o + 1] = 2 * (qx * qy + qw * qz); joints[o + 2] = 2 * (qx * qz - qw * qy);
        joints[o + 3] = 2 * (qx * qy - qw * qz); joints[o + 4] = 1 - 2 * (qx * qx + qz * qz); joints[o + 5] = 2 * (qy * qz + qw * qx);
        joints[o + 6] = 2 * (qx * qz + qw * qy); joints[o + 7] = 2 * (qy * qz - qw * qx); joints[o + 8] = 1 - 2 * (qx * qx + qy * qy);
        for (let i = 0; i < 3; ++i) joints[o + 9 + i] = center[i] + view.getInt16(at + 8 + i * 2, true) / 32767 * range;
        at += 14;
      } else {
        for (let i = 0; i < 12; ++i) joints[o + i] = half(view.getUint16(at + i * 2, true));
        at += 24;
      }
    }
    const nodes = new Float32Array(scene.meshNodes.length * 12);
    for (let i = 0; i < nodes.length; ++i, at += 4) nodes[i] = view.getFloat32(at, true);
    let weightCount = 0;
    for (const [, n] of scene.morphNodes) weightCount += n;
    const weights = new Float32Array(weightCount);
    for (let i = 0; i < weightCount; ++i, at += 2) weights[i] = half(view.getUint16(at, true));
    return { flags, ground, joints, nodes, weights };
  }

  function mixPose(from, to, amount) {
    if (!from || amount >= 1) return to;
    const mix = (a, b) => { const o = new Float32Array(b.length); for (let i = 0; i < b.length; ++i) o[i] = a[i] + (b[i] - a[i]) * amount; return o; };
    return { flags: to.flags, ground: Array.from(mix(from.ground, to.ground)), joints: mix(from.joints, to.joints),
             nodes: mix(from.nodes, to.nodes), weights: mix(from.weights, to.weights) };
  }

  // --- Lip sync, as Avatar::setSpeechViseme does it on the PC ------------------------------------------------
  const MOUTH_SHAPES = [
    [0.90, 0, 0, 0, 0], [0, 0.80, 0, 0, 0], [0, 0, 0.76, 0, 0], [0, 0, 0, 0.85, 0], [0, 0, 0, 0, 0.85],
    [0, 0, 0, 0, 0], [0, 0, 0.26, 0, 0], [0.13, 0.18, 0, 0, 0], [0.23, 0, 0.15, 0, 0], [0, 0, 0.14, 0, 0],
    [0.29, 0, 0, 0, 0], [0.13, 0, 0.19, 0, 0], [0, 0, 0, 0.24, 0], [0, 0, 0.22, 0, 0.22], [0, 0, 0, 0, 0],
  ];
  const SILENCE = MOUTH_SHAPES.length - 1;
  const speech = { blend: 0, weights: [0, 0, 0, 0, 0] };
  function speechViseme(viseme, elapsed) {
    const index = Math.max(0, Math.min(SILENCE, viseme));
    const speaking = index !== SILENCE;
    const amount = 1 - Math.exp(-elapsed / (speaking ? 0.024 : 0.048));
    speech.blend += ((speaking ? 1 : 0) - speech.blend) * amount;
    if (!speaking && speech.blend < 0.002) speech.blend = 0;
    for (let i = 0; i < 5; ++i) {
      speech.weights[i] = speech.blend === 0 ? 0 : speech.weights[i] + (MOUTH_SHAPES[index][i] - speech.weights[i]) * amount;
    }
  }

  // --- Camera: the phone framing (src/remote_view.cpp, phoneCamera) -------------------------------------------
  function phoneCamera(scene, ground, width, height, closeUp, yaw) {
    const b = scene.bounds, min = [b[0], b[1], b[2]], max = [b[3], b[4], b[5]];
    const tall = Math.max(max[1] - min[1], 0.01);
    const radius = Math.max(V.length(V.sub(max, min)) * 0.5, 0.01);
    const fov = (closeUp ? 24 : 30) * Math.PI / 180;
    const visible = closeUp ? tall * 0.60 : tall * 1.22;
    const centreY = closeUp ? max[1] - visible * 0.44 : min[1] + visible * 0.38;
    const target = [(min[0] + max[0]) * 0.5 + ground[0], centreY + ground[1], (min[2] + max[2]) * 0.5 + ground[2]];
    const distance = visible * 0.5 / Math.tan(fov * 0.5);
    const pitch = 0.03;
    const eye = V.add(target, V.scale([Math.sin(yaw) * Math.cos(pitch), Math.sin(pitch), Math.cos(yaw) * Math.cos(pitch)], distance));
    return { view: M.lookAt(eye, target, [0, 1, 0]), projection: M.perspective(fov, width / height, radius * 0.005, distance + radius * 16),
             eye, radius, distance };
  }

  // --- Drawing: Renderer::Impl::draw with a transparent background (the desktop overlay path) --------------------
  const renderer = { programs: null, targets: {}, shadow: null, fullscreen: null };

  function drawAvatar(avatar, pose, program, pass, viewProjection, blendedCasters) {
    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, avatar.jointTexture);
    program.b('isFloor', false);
    if (pass === 'color') {
      program.b('hasPalette', !!avatar.palette);
      bindTexture(7, avatar.matcap || avatar.white);
      bindTexture(9, avatar.palette || avatar.white);
    }
    const outline = pass === 'outline';
    if (outline) gl.cullFace(gl.FRONT);
    const worldOf = node => {
      const slot = avatar.nodeSlot.get(node);
      return M.from43(pose.nodes, slot * 12);
    };
    const render = (primitive, alphaOverride) => {
      const world = worldOf(primitive.node);
      if (primitive.doubleSided && !outline) gl.disable(gl.CULL_FACE);
      else gl.enable(gl.CULL_FACE);
      const m = world;
      const determinant = m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]);
      gl.frontFace(primitive.skin < 0 && determinant < 0 ? gl.CW : gl.CCW);
      program.m4('model', world);
      program.i('skinOffset', primitive.skin);
      program.v4('baseColor', primitive.color);
      const override = alphaOverride !== undefined;
      program.i('alphaMode', override ? alphaOverride : primitive.alpha);
      program.f('alphaCutoff', override ? 0.5 : primitive.cutoff);
      program.i('unlit', primitive.unlit ? 1 : 0);
      if (pass === 'color') {
        program.v2('metallicRoughness', primitive.metallicRoughness);
        bindTexture(2, primitive.materialTexture);
        program.f('normalScale', primitive.normalScale);
        program.f('occlusionStrength', primitive.occlusionStrength);
        const needsMatcap = primitive.toonData === 1 || primitive.toonData === 2 || primitive.toonData === 5;
        program.i('toonData', needsMatcap && !avatar.matcap ? -primitive.toonData : primitive.toonData);
        program.i('paletteOffset', primitive.paletteOffset);
        if (primitive.toonData === 3) {
          const j = primitive.faceJoint;
          program.m3('faceBasis', j >= 0 ? M.mat3(M.from43(pose.joints, j * 12)) : M.mat3(world));
        }
        bindTexture(5, primitive.normalTexture);
        bindTexture(6, primitive.occlusionTexture);
      }
      bindTexture(0, primitive.texture);
      gl.bindVertexArray(primitive.vao);
      if (primitive.indexed) gl.drawElements(gl.TRIANGLES, primitive.count, gl.UNSIGNED_INT, 0);
      else gl.drawArrays(gl.TRIANGLES, 0, primitive.count);
    };

    const transparent = [], eyes = [];
    for (const primitive of avatar.primitives) {
      if (pass === 'color' && primitive.toonData === 4) eyes.push(primitive);
      else if (primitive.alpha !== 2 || (pass === 'shadow' && blendedCasters)) render(primitive);
      else if (pass === 'color') transparent.push(primitive);
    }
    if (transparent.length) {
      const depth = primitive => M.transform(viewProjection, M.transform(worldOf(primitive.node), primitive.center))[3];
      const ordered = transparent.map((primitive, index) => ({ primitive, index, depth: depth(primitive) }));
      ordered.sort((a, b) => (b.depth - a.depth) || (a.index - b.index));
      gl.enable(gl.BLEND);
      gl.blendFuncSeparate(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA, gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
      gl.depthMask(false);
      for (const { primitive } of ordered) {
        if (primitive.layered) {
          gl.colorMask(false, false, false, false);
          gl.depthMask(true);
          render(primitive, 1);
          gl.colorMask(true, true, true, true);
          gl.depthMask(false);
          gl.depthFunc(gl.LEQUAL);
          render(primitive);
          gl.depthFunc(gl.LESS);
        } else {
          render(primitive);
        }
      }
      gl.depthMask(true);
      gl.disable(gl.BLEND);
    }
    if (eyes.length) {
      // Painted over the white of the eye, which belongs to the lash layer above: the iris, the shadow the
      // lashes cast on it, then the highlight.
      gl.enable(gl.BLEND);
      gl.depthMask(false);
      gl.depthFunc(gl.LEQUAL);
      for (const primitive of eyes) {
        for (let layer = 1; layer <= 3; ++layer) {
          program.i('eyeLayer', layer);
          if (layer === 2) gl.blendFuncSeparate(gl.DST_COLOR, gl.ONE_MINUS_SRC_ALPHA, gl.ZERO, gl.ONE);
          else gl.blendFuncSeparate(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA, gl.ONE, gl.ONE_MINUS_SRC_ALPHA);
          render(primitive, 2);
        }
      }
      program.i('eyeLayer', 0);
      gl.depthFunc(gl.LESS);
      gl.depthMask(true);
      gl.disable(gl.BLEND);
    }
    if (outline) gl.cullFace(gl.BACK);
    gl.frontFace(gl.CCW);
    gl.bindVertexArray(null);
  }

  function fullscreenPass() {
    gl.disable(gl.CULL_FACE);
    gl.bindVertexArray(renderer.fullscreen);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
  }

  function draw(avatar, pose, camera, width, height, s) {
    const p = renderer.programs, t = renderer.targets;
    const key = V.normalize(s['lighting.key_direction']);
    const lightOn = s['lighting.enabled'];
    const useShadow = lightOn && s['shadows.enabled'] && s['shadows.strength'] > 0 && s['lighting.key_intensity'] > 0;
    const useAo = lightOn && s['ao.enabled'] && s['ao.strength'] > 0 && floatTargets;
    const useRimDepth = lightOn && s['lighting.toon'] && s['style.rim'] && s['style.rim_strength'] > 0 &&
                        s['style.rim_depth_pixels'] > 0;
    const showGeometry = useAo || useRimDepth;
    const viewProjection = M.multiply(camera.projection, camera.view);
    const inverseProjection = M.invert(camera.projection);
    const b = avatar.scene.bounds;
    const center = [(b[0] + b[3]) / 2 + pose.ground[0], (b[1] + b[4]) / 2 + pose.ground[1], (b[2] + b[5]) / 2 + pose.ground[2]];

    gl.disable(gl.BLEND);
    gl.disable(gl.SCISSOR_TEST);
    let lightViewProjection = M.identity();
    let shadowUsed = 0;
    if (useShadow) {
      const resolution = Math.min(s['shadows.resolution'], limits.texture);
      if (!renderer.shadow || renderer.shadow.resolution !== resolution) {
        destroyTargets(renderer.shadow);
        renderer.shadow = shadowTarget(resolution);
      }
      shadowUsed = resolution;
      const span = camera.radius * s['shadows.padding'];
      const up = Math.abs(key[1]) > 0.95 ? [0, 0, 1] : [0, 1, 0];
      const lightView = M.lookAt(V.add(center, V.scale(key, span * 2)), center, up);
      lightViewProjection = M.multiply(M.ortho(-span, span, -span, span, span * 0.05, span * 4), lightView);
      beginTarget(renderer.shadow.fbo, resolution, resolution, true);
      gl.clear(gl.DEPTH_BUFFER_BIT);
      p.shadowMap.use();
      p.shadowMap.m4('viewProjection', lightViewProjection);
      p.shadowMap.f('blendCutoff', s['shadows.blend_cutoff']);
      drawAvatar(avatar, pose, p.shadowMap, 'shadow', lightViewProjection, s['shadows.blended_casters']);
    }
    if (showGeometry) {
      if (!t.geometry || t.geometry.width !== width || t.geometry.height !== height) {
        destroyTargets(t.geometry);
        t.geometry = geometryTargets(width, height);
      }
      beginTarget(t.geometry.fbo, width, height, true);
      gl.clearColor(0, 0, 0, 0);
      gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
      p.normals.use();
      p.normals.m4('viewProjection', viewProjection);
      p.normals.m3('viewRotation', M.mat3(camera.view));
      drawAvatar(avatar, pose, p.normals, 'opaque', viewProjection);
    }
    if (useAo) {
      const aoWidth = Math.max(Math.trunc(width * s['ao.scale']), 1), aoHeight = Math.max(Math.trunc(height * s['ao.scale']), 1);
      if (!t.ao || t.ao.width !== aoWidth || t.ao.height !== aoHeight) {
        if (t.ao) { t.ao.maps.forEach(m => gl.deleteTexture(m)); t.ao.fbos.forEach(f => gl.deleteFramebuffer(f)); }
        t.ao = occlusionTargets(aoWidth, aoHeight);
      }
      beginTarget(t.ao.fbos[0], aoWidth, aoHeight, false);
      bindTexture(0, t.geometry.depth);
      bindTexture(1, t.geometry.normal);
      const o = p.occlusion.use();
      o.m4('inverseProjection', inverseProjection);
      o.m4('projection', camera.projection);
      o.i('sampleCount', s['ao.samples']);
      o.f('radius', camera.radius * s['ao.radius']);
      o.f('bias', camera.radius * s['ao.bias']);
      o.f('strength', s['ao.strength']);
      o.f('power', s['ao.power']);
      fullscreenPass();
      if (s['ao.blur_radius'] > 0) {
        const blur = p.blur.use();
        blur.m4('inverseProjection', inverseProjection);
        blur.i('blurRadius', s['ao.blur_radius']);
        blur.f('depthSharpness', s['ao.depth_sharpness'] / (camera.radius * s['ao.radius']));
        blur.f('normalSharpness', s['ao.normal_sharpness']);
        for (let pass = 0; pass < 2; ++pass) {
          beginTarget(t.ao.fbos[1 - pass], aoWidth, aoHeight, false);
          bindTexture(2, t.ao.maps[pass]);
          blur.v2('stepUv', pass === 0 ? [1 / aoWidth, 0] : [0, 1 / aoHeight]);
          fullscreenPass();
        }
        bindTexture(2, null);
      }
    }

    const requested = s['aa.msaa'] | 0;
    if (!t.color || t.color.width !== width || t.color.height !== height || t.color.requested !== requested) {
      destroyTargets(t.color);
      t.color = colorTargets(width, height, requested);
    }
    beginTarget(t.color.samples ? t.color.multisample : t.color.resolved, width, height, true);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    const lit = p.lit.use();
    lit.m4('viewProjection', viewProjection);
    lit.v3('camera', camera.eye);
    lit.m3('viewRotation', M.mat3(camera.view));
    lit.b('lightingEnabled', lightOn);
    lit.b('studioToon', s['style.studio_toon']);
    lit.b('faceMapEnabled', s['style.face_map']);
    lit.f('faceSoftness', s['style.face_softness']);
    lit.b('toonEnabled', s['lighting.toon']);
    lit.i('toonBands', s['lighting.toon_bands']);
    lit.f('toonSoftness', s['lighting.toon_softness']);
    lit.f('toonDiffuse', s['lighting.toon_diffuse']);
    lit.v3('toonShadowTint', s['lighting.toon_shadow_tint']);
    lit.f('toonMapInfluence', s['style.toon_maps']);
    lit.f('matcapStrength', s['style.matcap_strength']);
    lit.f('paletteStrength', s['style.palette_strength']);
    lit.f('paletteMidpoint', s['style.palette_midpoint']);
    lit.f('paletteShadowBand', s['style.palette_shadow_band']);
    lit.f('paletteSoftness', s['style.palette_softness']);
    lit.f('toonSpecular', s['style.toon_specular']);
    lit.v3('rimColor', s['style.rim_color']);
    lit.f('rimStrength', s['style.rim'] ? s['style.rim_strength'] : 0);
    lit.f('rimPower', s['style.rim_power']);
    lit.f('rimDepthPixels', useRimDepth ? s['style.rim_depth_pixels'] : 0);
    lit.f('rimDepthThreshold', camera.radius * s['style.rim_depth_threshold']);
    lit.m4('inverseProjection', inverseProjection);
    lit.v3('ambientSky', s['lighting.ambient_sky']);
    lit.v3('ambientGround', s['lighting.ambient_ground']);
    lit.f('ambientIntensity', s['lighting.ambient_intensity']);
    lit.v3('keyDirection', key);
    lit.v3('keyColor', V.scale(s['lighting.key_color'], s['lighting.key_intensity']));
    lit.v3('fillDirection', V.normalize(s['lighting.fill_direction']));
    lit.v3('fillColor', V.scale(s['lighting.fill_color'], s['lighting.fill_intensity']));
    lit.f('specularStrength', s['lighting.specular']);
    lit.b('useAo', useAo);
    lit.v2('inverseViewport', [1 / width, 1 / height]);
    lit.b('useShadow', useShadow);
    lit.m4('lightViewProjection', lightViewProjection);
    lit.f('shadowStrength', s['shadows.strength']);
    lit.f('shadowBias', s['shadows.bias']);
    lit.f('shadowSlopeBias', s['shadows.slope_bias']);
    lit.i('shadowFilterRadius', s['shadows.filter_radius']);
    lit.f('shadowStep', s['shadows.filter_spacing'] / Math.max(shadowUsed, 1));
    lit.v3('background', s['lighting.background']);
    bindTexture(3, useShadow ? renderer.shadow.depth : null);
    bindTexture(4, useAo ? t.ao.maps[0] : null);
    bindTexture(8, useRimDepth ? t.geometry.depth : null);
    if (lightOn && s['lighting.toon'] && s['style.outline'] && s['style.outline_width'] > 0) {
      const outline = p.outline.use();
      outline.m4('viewProjection', viewProjection);
      outline.v2('outlineViewport', [width, height]);
      outline.f('outlinePixels', s['style.outline_width']);
      outline.v3('outlineColor', s['style.outline_color']);
      outline.f('outlineTint', s['style.outline_tint']);
      drawAvatar(avatar, pose, outline, 'outline', viewProjection);
      lit.use();
    }
    drawAvatar(avatar, pose, lit, 'color', viewProjection);
    if (t.color.samples) {
      gl.bindFramebuffer(gl.READ_FRAMEBUFFER, t.color.multisample);
      gl.bindFramebuffer(gl.DRAW_FRAMEBUFFER, t.color.resolved);
      gl.blitFramebuffer(0, 0, width, height, 0, 0, width, height, gl.COLOR_BUFFER_BIT, gl.NEAREST);
    }

    beginTarget(null, canvas.width, canvas.height, false);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT);
    const composite = p.composite.use();
    composite.i('debugView', 0);
    composite.m4('inverseProjection', inverseProjection);
    composite.v2('depthBounds', [camera.distance - camera.radius, camera.distance + camera.radius * 2]);
    composite.v2('texel', [1 / width, 1 / height]);
    composite.f('exposure', s['lighting.exposure']);
    composite.b('toneMapping', s['lighting.tone_mapping']);
    composite.b('studioToneCurve', s['style.studio_toon']);
    composite.b('fxaaEnabled', false);
    composite.b('transparentBackground', true);
    bindTexture(0, t.color.color);
    bindTexture(1, null);
    fullscreenPass();
  }

  // --- State --------------------------------------------------------------------------------------------------
  const state = {
    scene: null, modelVersion: null, settings: parseSettings(''), avatar: null, loading: null,
    from: null, to: null, arrived: 0, interval: 1 / config.fps, shown: false,
    closeUp: false, yaw: 0, viseme: SILENCE, lastFrame: 0, paused: false,
    snapshot: null, frozen: false,
  };

  function resize() {
    if (state.frozen) return;
    // Like the PC's phone view, at most 1280 pixels tall: the full pipeline at 3x density costs too much.
    const ratio = Math.min(window.devicePixelRatio || 1, 1280 / Math.max(window.innerHeight, 1));
    canvas.width = Math.max(2, Math.round(window.innerWidth * ratio));
    canvas.height = Math.max(2, Math.round(window.innerHeight * ratio));
  }

  function currentPose(now) {
    if (!state.to) return null;
    const amount = Math.min(1, (now - state.arrived) / 1000 / state.interval);
    return mixPose(state.from, state.to, amount);
  }

  function prepare(pose, elapsed) {
    const avatar = state.avatar;
    // Joints into the float texture.
    const data = avatar.jointData;
    for (let j = 0; j < avatar.jointCount; ++j) {
      const o = j * 16, s = j * 12;
      for (let c = 0; c < 4; ++c) {
        data[o + c * 4] = pose.joints[s + c * 3];
        data[o + c * 4 + 1] = pose.joints[s + c * 3 + 1];
        data[o + c * 4 + 2] = pose.joints[s + c * 3 + 2];
        data[o + c * 4 + 3] = c === 3 ? 1 : 0;
      }
    }
    bindTexture(0, avatar.jointTexture);
    gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, JOINT_ROW, avatar.jointRows, gl.RGBA, gl.FLOAT, data);
    // Morph weights, with the speech overlay for the voice this phone is playing.
    speechViseme(state.viseme, elapsed);
    const speechInfo = avatar.scene.speech;
    applyMorphs(avatar, node => {
      const slot = avatar.morphSlot.get(node);
      if (!slot) return null;
      const weights = Array.from(pose.weights.subarray(slot.offset, slot.offset + slot.count));
      if (speechInfo && speechInfo.node === node && speech.blend > 0) {
        speechInfo.targets.forEach((target, i) => {
          weights[target] = weights[target] * (1 - speech.blend) + speech.weights[i];
        });
      }
      return weights;
    });
  }

  function frame(now) {
    requestAnimationFrame(frame);
    if (!state.avatar || !state.to || state.paused || state.frozen) return;
    const elapsed = state.lastFrame ? Math.min((now - state.lastFrame) / 1000, 0.1) : 0;
    // About 30 frames a second is plenty for poses that arrive at 20.
    if (state.lastFrame && now - state.lastFrame < 30) return;
    state.lastFrame = now;
    updateViseme();
    const pose = currentPose(now);
    prepare(pose, elapsed);
    const camera = phoneCamera(state.scene, pose.ground, canvas.width, canvas.height, state.closeUp, state.yaw);
    draw(state.avatar, pose, camera, canvas.width, canvas.height, state.settings);
    if (!state.shown) {
      state.shown = true;
      status('');
      post({ type: 'frame' });
    }
  }

  // --- Loading the model: cached in IndexedDB by version, so it downloads once --------------------------------
  function database() {
    return new Promise((resolve, reject) => {
      if (!window.indexedDB) return reject(new Error('no IndexedDB'));
      const request = indexedDB.open('compainion-stage', 1);
      request.onupgradeneeded = () => request.result.createObjectStore('models');
      request.onsuccess = () => resolve(request.result);
      request.onerror = () => reject(request.error);
    });
  }
  async function cachedModel() {
    try {
      const db = await database();
      return await new Promise(resolve => {
        const request = db.transaction('models').objectStore('models').get('model');
        request.onsuccess = () => resolve(request.result || null);
        request.onerror = () => resolve(null);
      });
    } catch (error) {
      return null;
    }
  }
  async function storeModel(version, bytes) {
    try {
      const db = await database();
      db.transaction('models', 'readwrite').objectStore('models').put({ version, bytes }, 'model');
    } catch (error) {
      // Not cached: it downloads again next time.
    }
  }
  // The PC's copy is the truth: ask with the cached ETag, keep the cache on 304, replace it on 200.
  async function downloadModel(cached) {
    const headers = Object.assign({}, HEADERS);
    if (cached && cached.version) headers['If-None-Match'] = cached.version;
    const response = await fetch('/model', { headers, cache: 'no-store' });
    if (response.status === 304 && cached) return cached.bytes;
    if (response.status === 401) throw new Error('The PC rejected this pairing token.');
    if (!response.ok) throw new Error('The PC could not send her model (' + response.status + ').');
    const version = response.headers.get('ETag');
    const total = Number(response.headers.get('Content-Length')) || 0;
    if (!response.body || !total) {
      const whole = await response.arrayBuffer();
      if (version) storeModel(version, whole);
      return whole;
    }
    const reader = response.body.getReader();
    const bytes = new Uint8Array(total);
    let received = 0, lastShown = -1;
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      bytes.set(value, received);
      received += value.length;
      const percent = Math.floor(received / total * 100);
      if (percent !== lastShown) { lastShown = percent; status('Downloading her model… ' + percent + '%'); }
    }
    if (version) storeModel(version, bytes.buffer);
    return bytes.buffer;
  }

  async function load(scene) {
    status('Loading her model…');
    const [shaders, cached] = await Promise.all([
      fetch('/shaders', { headers: HEADERS }).then(r => { if (!r.ok) throw new Error('The PC could not send its shaders.'); return r.json(); }),
      cachedModel(),
    ]);
    const bytes = await downloadModel(cached);
    status('Compiling shaders…');
    renderer.programs = makePrograms(shaders);
    renderer.fullscreen = gl.createVertexArray();
    const model = parseGlb(bytes);
    const avatar = await loadAvatar(model, scene);
    if (!floatTargets) console.warn('No float render targets: ambient occlusion is off on this phone');
    status('Waiting for her pose…');
    return avatar;
  }

  function onScene(scene, version) {
    if (state.scene && version === state.modelVersion && JSON.stringify(scene) === JSON.stringify(state.scene)) return;
    state.scene = scene;
    state.modelVersion = version;
    state.avatar = null;
    state.from = state.to = null;
    state.shown = false;
    const loading = load(scene).then(avatar => {
      if (state.loading === loading) state.avatar = avatar;
    }, fail);
    state.loading = loading;
  }

  function onPose(buffer) {
    if (!state.scene) return;
    const pose = decodePose(buffer, 1, state.scene);
    const now = performance.now();
    if (pose.flags & 1) {
      if (state.snapshot) state.snapshot.pose = pose;
      finishSnapshot();
      return;
    }
    if (state.frozen) return;
    if (state.to) {
      const gap = (now - state.arrived) / 1000;
      state.interval = Math.min(0.2, Math.max(0.03, state.interval * 0.8 + gap * 0.2));
    }
    state.from = currentPose(now);
    state.to = pose;
    state.arrived = now;
  }

  // --- Her voice ------------------------------------------------------------------------------------------------
  const RATE = 44100, BLOCK = 514, BLOCK_SECONDS = 256 / RATE;
  let audio = null, gain = null, nextStart = 0, muted = false, speakingUntil = 0, toldLocked = false;
  const visemeQueue = []; // [audio time, viseme] for each block scheduled to play.
  try { if (navigator.audioSession) navigator.audioSession.type = 'playback'; } catch (error) { /* older iOS */ }

  function ensureAudio() {
    if (!audio) {
      const Context = window.AudioContext || window.webkitAudioContext;
      try { audio = new Context({ sampleRate: RATE }); } catch (error) { audio = new Context(); }
      gain = audio.createGain();
      gain.gain.value = muted ? 0 : 1;
      gain.connect(audio.destination);
    }
    if (audio.state !== 'running') audio.resume().catch(() => {});
    return audio;
  }

  function playSpeech(view, offset) {
    const context = ensureAudio();
    const count = Math.floor((view.byteLength - offset) / BLOCK);
    const samples = new Float32Array(count * 256);
    const visemes = [];
    for (let block = 0; block < count; ++block) {
      const at = offset + block * BLOCK;
      const viseme = view.getInt16(at, true);
      if (viseme <= -100) continue; // Emotion cue: the PC applies it to the pose.
      for (let i = 0; i < 256; ++i) samples[visemes.length * 256 + i] = view.getInt16(at + 2 + i * 2, true) / 32768;
      visemes.push(viseme < 0 || viseme > SILENCE ? SILENCE : viseme);
    }
    if (!visemes.length) return;
    if (context.state !== 'running' && !toldLocked) { toldLocked = true; post({ type: 'soundLocked' }); }
    const clip = context.createBuffer(1, visemes.length * 256, RATE);
    clip.getChannelData(0).set(samples.subarray(0, visemes.length * 256));
    const source = context.createBufferSource();
    source.buffer = clip;
    source.connect(gain);
    // A short buffer absorbs network jitter; after a gap, start again a little ahead of now.
    const start = Math.max(nextStart, context.currentTime + 0.18);
    source.start(start);
    visemes.forEach((viseme, i) => visemeQueue.push([start + i * BLOCK_SECONDS, viseme]));
    nextStart = start + clip.duration;
    speakingUntil = nextStart;
  }

  function updateViseme() {
    if (!audio) return;
    const now = audio.currentTime;
    while (visemeQueue.length && visemeQueue[0][0] <= now) state.viseme = visemeQueue.shift()[1];
    if (now >= speakingUntil) state.viseme = SILENCE;
  }

  function unlock() {
    ensureAudio();
    if (toldLocked && audio.state === 'running') { toldLocked = false; post({ type: 'soundUnlocked' }); }
  }

  setInterval(() => {
    const speaking = !!audio && audio.currentTime < speakingUntil;
    if (speaking !== window.__speaking) { window.__speaking = speaking; post({ type: 'speaking', on: speaking }); }
  }, 150);

  // --- Touch: drag turns her, double tap switches full body and close-up ------------------------------------------
  let dragging = false, lastX = 0, lastTap = 0;
  canvas.addEventListener('pointerdown', event => { unlock(); dragging = true; lastX = event.clientX; });
  window.addEventListener('pointermove', event => {
    if (!dragging) return;
    state.yaw = Math.max(-3.1, Math.min(3.1, state.yaw - (event.clientX - lastX) * 0.01));
    lastX = event.clientX;
  });
  window.addEventListener('pointerup', () => {
    dragging = false;
    const now = Date.now();
    if (now - lastTap < 300) {
      state.yaw = 0;
      state.closeUp = !state.closeUp;
      post({ type: 'framing', framing: state.closeUp ? 'close' : 'full' });
    }
    lastTap = now;
  });
  document.addEventListener('touchstart', unlock, { passive: true });

  // --- Connection -------------------------------------------------------------------------------------------------
  let socket = null;
  function sendView() {
    if (socket && socket.readyState === 1) {
      socket.send(JSON.stringify({ type: 'view', on: !state.paused && !document.hidden, fps: config.fps }));
    }
  }
  function connect() {
    const url = location.origin.replace(/^http/, 'ws') + '/ws';
    socket = new WebSocket(url);
    socket.binaryType = 'arraybuffer';
    let ping = 0;
    socket.onopen = () => {
      socket.send(JSON.stringify({ type: 'hello', token: config.token, audio: true, view: !state.paused && !document.hidden }));
      sendView();
      ping = setInterval(() => socket.send('{"type":"ping"}'), 20000);
    };
    socket.onmessage = message => {
      if (typeof message.data === 'string') {
        let event;
        try { event = JSON.parse(message.data); } catch (error) { return; }
        if (event.type === 'scene') onScene(event.scene, event.modelVersion);
        else if (event.type === 'render') state.settings = parseSettings(event.settings);
        else if (event.type === 'error') status(event.message, true);
        return;
      }
      const view = new DataView(message.data);
      const kind = view.getUint8(0);
      if (kind === 1) playSpeech(view, 1);
      else if (kind === 3) onPose(message.data);
      else if (kind === 4 && state.snapshot) { state.snapshot.png = new Uint8Array(message.data, 1); finishSnapshot(); }
    };
    socket.onclose = () => {
      clearInterval(ping);
      setTimeout(connect, 2000);
    };
  }

  // --- Commands from the app --------------------------------------------------------------------------------------
  window.__host = command => {
    if (command.type === 'mute') {
      muted = command.on;
      if (gain) gain.gain.value = muted ? 0 : 1;
    } else if (command.type === 'framing') {
      state.closeUp = command.framing === 'close';
      state.yaw = 0;
    } else if (command.type === 'unlock') {
      unlock();
    } else if (command.type === 'pause') {
      state.paused = !!command.on;
      sendView();
    } else if (command.type === 'fps') {
      config.fps = command.fps;
      sendView();
    } else if (command.type === 'config') {
      // The app's setup, sent again after the page loads in case it ran too late the first time.
      const first = !ready();
      Object.assign(config, command.config || {});
      if (first && ready()) start();
    }
  };
  document.addEventListener('visibilitychange', sendView);

  // --- Checking against the PC: the same pose drawn by both, compared pixel by pixel --------------------------------
  // In a desktop browser with #debug=1: await __snapshot({width: 590, height: 1280, framing: 'full', yaw: 0})
  function finishSnapshot() {
    const snap = state.snapshot;
    if (!snap || !snap.pose || !snap.png) return;
    state.snapshot = null;
    (async () => {
      const pc = await decodePng(snap.png);
      canvas.width = snap.width;
      canvas.height = snap.height;
      state.viseme = SILENCE;
      speech.blend = 0;
      speech.weights.fill(0);
      prepare(snap.pose, 0);
      const camera = phoneCamera(state.scene, snap.pose.ground, snap.width, snap.height, snap.framing === 'close', snap.yaw);
      draw(state.avatar, snap.pose, camera, snap.width, snap.height, state.settings);
      const mine = new Uint8Array(snap.width * snap.height * 4);
      gl.readPixels(0, 0, snap.width, snap.height, gl.RGBA, gl.UNSIGNED_BYTE, mine);
      // readPixels is bottom row first; the PNG is top row first.
      const phone = new Uint8Array(mine.length), row = snap.width * 4;
      for (let y = 0; y < snap.height; ++y) phone.set(mine.subarray((snap.height - 1 - y) * row, (snap.height - y) * row), y * row);
      let total = 0, worst = 0, different = 0;
      const diff = new Uint8ClampedArray(phone.length);
      for (let i = 0; i < phone.length; i += 4) {
        let pixel = 0;
        for (let c = 0; c < 4; ++c) {
          const d = Math.abs(phone[i + c] - pc.rgba[i + c]);
          total += d;
          pixel = Math.max(pixel, d);
        }
        worst = Math.max(worst, pixel);
        if (pixel > 8) ++different;
        diff[i] = diff[i + 1] = diff[i + 2] = Math.min(255, pixel * 8);
        diff[i + 3] = 255;
      }
      const result = { width: snap.width, height: snap.height, meanDifference: total / phone.length, maxDifference: worst,
                       pixelsOver8: different, percentOver8: 100 * different / (phone.length / 4) };
      const panel = document.getElementById('compare');
      panel.innerHTML = '';
      [pc.rgba, phone, diff].forEach((pixels, i) => {
        const c = document.createElement('canvas');
        c.width = snap.width; c.height = snap.height;
        c.style.left = (i * 33.33) + '%';
        c.getContext('2d').putImageData(new ImageData(new Uint8ClampedArray(pixels), snap.width, snap.height), 0, 0);
        panel.appendChild(c);
      });
      panel.style.display = 'block';
      snap.resolve(result);
    })().catch(snap.reject);
  }
  window.__snapshot = options => new Promise((resolve, reject) => {
    const o = Object.assign({ width: 590, height: 1280, framing: 'full', yaw: 0 }, options || {});
    state.frozen = true;
    state.snapshot = Object.assign(o, { resolve, reject, pose: null, png: null });
    socket.send(JSON.stringify({ type: 'snapshot', width: o.width, height: o.height, framing: o.framing, yaw: o.yaw }));
  });
  window.__resume = () => {
    state.frozen = false;
    document.getElementById('compare').style.display = 'none';
    resize();
  };
  window.__stageInfo = () => ({ floatTargets, limits, samples: renderer.targets.color && renderer.targets.color.samples,
                                interval: state.interval, canvas: [canvas.width, canvas.height],
                                viseme: state.viseme, speechBlend: speech.blend,
                                audio: audio ? audio.state : 'none' });

  function start() {
    useToken();
    window.addEventListener('resize', resize);
    resize();
    status('Connecting to your PC…');
    connect();
    requestAnimationFrame(frame);
  }
  if (ready()) start();
  else status('Waiting for the app…');
})();
