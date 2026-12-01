#version 330 core
in vec2 uv;
uniform sampler2D sceneColor;
uniform sampler2D debugTexture;
uniform vec2 texel;
uniform float exposure;
uniform bool toneMapping;
uniform bool studioToneCurve;
uniform bool fxaaEnabled;
uniform bool transparentBackground;
uniform float fxaaContrast;
uniform float fxaaMinimum;
uniform float fxaaStrength;
uniform float fxaaSpan;
uniform int debugView;
uniform mat4 inverseProjection;
uniform vec2 depthBounds;
out vec4 color;

vec3 displayColor(vec2 coords) {
    vec4 sampleColor = texture(sceneColor, coords);
    vec3 linearColor = transparentBackground ? sampleColor.rgb / max(sampleColor.a, 0.0001) : sampleColor.rgb;
    vec3 x = max(linearColor * exp2(exposure), vec3(0.0));
    if (toneMapping && studioToneCurve) {
        const mat3 inputMatrix = mat3(
            0.59719, 0.07600, 0.02840, 0.35458, 0.90834, 0.13383, 0.04823, 0.01566, 0.83777);
        const mat3 outputMatrix = mat3(
            1.60475, -0.10208, -0.00327, -0.53108, 1.10813, -0.07276, -0.07367, -0.00605, 1.07602);
        vec3 film = inputMatrix * (x / 0.6);
        vec3 response = (film * (film + 0.0245786) - 0.000090537)
                      / (film * (0.983729 * film + 0.432951) + 0.238081);
        x = outputMatrix * response;
    } else if (toneMapping) {
        x = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14);
    }
    x = clamp(x, 0.0, 1.0);
    return mix(12.92 * x, 1.055 * pow(x, vec3(1.0 / 2.4)) - 0.055,
               greaterThan(x, vec3(0.0031308)));
}

float luma(vec3 rgb) { return dot(rgb, vec3(0.299, 0.587, 0.114)); }

vec3 fxaa(vec3 center) {
    float nw = luma(displayColor(uv + vec2(-1, 1) * texel));
    float ne = luma(displayColor(uv + vec2(1, 1) * texel));
    float sw = luma(displayColor(uv + vec2(-1, -1) * texel));
    float se = luma(displayColor(uv + vec2(1, -1) * texel));
    float mid = luma(center);
    float lo = min(mid, min(min(nw, ne), min(sw, se)));
    float hi = max(mid, max(max(nw, ne), max(sw, se)));
    if (hi - lo <= max(fxaaMinimum, hi * fxaaContrast)) return center;
    vec2 dir = vec2(-(nw + ne - sw - se), nw + sw - ne - se);
    float reduce = max((nw + ne + sw + se) * 0.03125, 0.0078125);
    dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + reduce), vec2(-fxaaSpan), vec2(fxaaSpan)) * texel;
    vec3 a = 0.5 * (displayColor(uv - dir / 6.0) + displayColor(uv + dir / 6.0));
    vec3 b = 0.5 * a + 0.25 * (displayColor(uv - dir * 0.5) + displayColor(uv + dir * 0.5));
    float filtered = luma(b);
    return mix(center, filtered < lo || filtered > hi ? a : b, fxaaStrength);
}

void main() {
    vec3 rgb;
    if (debugView != 0) {
        vec3 sampleValue = texture(debugTexture, uv).rgb;
        if (debugView == 2) rgb = dot(sampleValue, sampleValue) > 0.01 ? sampleValue * 0.5 + 0.5 : vec3(0);
        else if (debugView == 3) {
            vec4 p = inverseProjection * vec4(uv * 2.0 - 1.0, sampleValue.r * 2.0 - 1.0, 1.0);
            rgb = vec3(1.0 - smoothstep(depthBounds.x, depthBounds.y, -p.z / p.w));
        } else rgb = vec3(sampleValue.r);
    } else {
        rgb = displayColor(uv);
        if (fxaaEnabled) rgb = fxaa(rgb);
    }
    float coverage = transparentBackground ? texture(sceneColor, uv).a : 1.0;
    color = vec4(rgb * coverage, coverage);
}
