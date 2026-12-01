#version 330 core
in vec2 uv;
uniform sampler2D sceneDepth;
uniform sampler2D sceneNormals;
uniform mat4 inverseProjection;
out float color;

vec3 viewPosition(vec2 coords, float depth) {
    vec4 p = inverseProjection * vec4(coords * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    return p.xyz / p.w;
}
