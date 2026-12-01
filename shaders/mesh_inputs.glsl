#version 330 core
in vec3 worldPosition;
in vec3 worldNormal;
in vec2 texCoord;
centroid in vec4 tint;
centroid in vec4 eyeTint;
in vec2 materialTexCoord;
in vec2 normalTexCoord;
in vec2 occlusionTexCoord;
in vec2 floorCoord;

uniform sampler2D baseTexture;
uniform vec4 baseColor;
uniform int alphaMode;
uniform float alphaCutoff;
uniform bool isFloor;

vec4 surfaceColor() {
    vec4 surface = isFloor ? baseColor : texture(baseTexture, texCoord) * baseColor * tint;
    if ((alphaMode == 1 && surface.a < alphaCutoff) || (isFloor && length(floorCoord) >= 1.0)) discard;
    return surface;
}

vec3 geometricNormal() {
    vec3 n = length(worldNormal) > 0.0 ? normalize(worldNormal)
             : normalize(cross(dFdx(worldPosition), dFdy(worldPosition)));
    if (!gl_FrontFacing && length(worldNormal) > 0.0) n = -n;
    return n;
}
