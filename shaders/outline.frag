uniform vec3 outlineColor;
uniform float outlineTint;
uniform int unlit;
out vec4 color;

void main() {
    if (unlit != 0 || dot(worldNormal, worldNormal) < 1e-6) discard;
    vec3 base = surfaceColor().rgb;
    color = vec4(outlineColor * mix(vec3(1.0), mix(vec3(0.3), vec3(1.0), base), outlineTint), 1.0);
}
