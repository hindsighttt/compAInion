#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 3) in uvec4 joints;
layout(location = 4) in vec4 weights;
layout(location = 5) in vec4 vertexColor;
layout(location = 6) in vec2 materialUv;
layout(location = 7) in vec2 normalUv;
layout(location = 8) in vec2 occlusionUv;

uniform mat4 viewProjection;
uniform mat4 model;
uniform samplerBuffer jointMatrices;
uniform int skinOffset;
uniform float outlinePixels;
uniform vec2 outlineViewport;
uniform int toonData;
uniform sampler2D occlusionMap;
uniform bool studioToon;
uniform int eyeLayer; // 0 draws everything, 1 the iris and its details, 2 the lash shadow, 3 the highlight.

out vec3 worldPosition;
out vec3 worldNormal;
out vec2 texCoord;
centroid out vec4 tint;
centroid out vec4 eyeTint;
out vec2 materialTexCoord;
out vec2 normalTexCoord;
out vec2 occlusionTexCoord;
out vec2 floorCoord;

mat4 jointMatrix(uint index) {
    int i = (skinOffset + int(index)) * 4;
    return mat4(texelFetch(jointMatrices, i), texelFetch(jointMatrices, i + 1),
                texelFetch(jointMatrices, i + 2), texelFetch(jointMatrices, i + 3));
}

void main() {
    mat4 transform = model;
    if (skinOffset >= 0 && dot(weights, vec4(1.0)) > 0.0) {
        transform = jointMatrix(joints.x) * weights.x + jointMatrix(joints.y) * weights.y
                  + jointMatrix(joints.z) * weights.z + jointMatrix(joints.w) * weights.w;
    }
    vec4 world = transform * vec4(position, 1.0);
    worldPosition = world.xyz;
    worldNormal = vec3(0.0);
    if (dot(normal, normal) > 0.0 && abs(determinant(mat3(transform))) > 1e-10) {
        worldNormal = transpose(inverse(mat3(transform))) * normal;
    }
    texCoord = uv;
    tint = vertexColor;
    eyeTint = vec4(1.0);
    int layer = 0;
    if (toonData == 4) {
        float red = clamp(vertexColor.r, 0.0, 1.0);
        float srgb = red <= 0.0031308 ? red * 12.92 : 1.055 * pow(red, 1.0 / 2.4) - 0.055;
        int index = int(round(srgb * 255.0));
        ivec2 last = textureSize(occlusionMap, 0) - 1;
        layer = index == 0 ? 3 : (index <= 2 ? 2 : 1);
        int column = index % 16 + (studioToon && last.x >= 31 ? 16 : 0);
        eyeTint = texelFetch(occlusionMap, min(ivec2(column, index / 16), last), 0)
            * vec4(2.0, 2.0, 2.0, 1.0);
        // The vertex color is only an index here. Without the face shading, the part keeps its opacity.
        tint = vec4(1.0, 1.0, 1.0, eyeTint.a);
    }
    materialTexCoord = materialUv;
    normalTexCoord = normalUv;
    occlusionTexCoord = occlusionUv;
    floorCoord = position.xz;
    gl_Position = viewProjection * world;
    if (eyeLayer != 0 && layer != eyeLayer) gl_Position = vec4(2.0, 2.0, 2.0, 1.0); // Outside the picture.
    if (outlinePixels > 0.0 && gl_Position.w > 0.0 && dot(worldNormal, worldNormal) > 0.0) {
        // Convert the derivative of the perspective projection to a screen-pixel direction.
        vec4 projectedNormal = viewProjection * vec4(normalize(worldNormal), 0.0);
        vec2 delta = (projectedNormal.xy * gl_Position.w - gl_Position.xy * projectedNormal.w) * outlineViewport;
        float magnitude = length(delta);
        if (magnitude > 1e-6) {
            gl_Position.xy += delta / magnitude * (2.0 * outlinePixels / outlineViewport) * gl_Position.w;
        }
    }
}
