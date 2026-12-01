uniform mat4 projection;
uniform int sampleCount;
uniform float radius;
uniform float bias;
uniform float strength;
uniform float power;

void main() {
    float depth = texture(sceneDepth, uv).r;
    color = 1.0;
    if (depth >= 1.0) return;
    vec3 p = viewPosition(uv, depth);
    vec3 n = normalize(texture(sceneNormals, uv).xyz);
    vec3 axis = abs(n.z) < 0.95 ? vec3(0, 0, 1) : vec3(0, 1, 0);
    vec3 tangent = normalize(cross(axis, n));
    mat3 frame = mat3(tangent, cross(n, tangent), n);
    float rotation = 6.283185 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    float blocked = 0.0;
    for (int i = 0; i < sampleCount; ++i) {
        float index = float(i) + 0.5;
        float z = index / float(sampleCount);
        float theta = index * 2.399963 + rotation;
        float planar = sqrt(1.0 - z * z);
        vec3 direction = vec3(vec2(cos(theta), sin(theta)) * planar, z);
        float offset = fract(index * 0.618034);
        vec3 shifted = p + frame * direction * radius * mix(0.15, 1.0, offset * offset);
        vec4 clip = projection * vec4(shifted, 1.0);
        vec2 coords = (clip.xy / clip.w) * 0.5 + 0.5;
        if (clip.w <= 0.0 || any(lessThan(coords, vec2(0.0))) || any(greaterThan(coords, vec2(1.0)))) continue;
        float otherDepth = texture(sceneDepth, coords).r;
        if (otherDepth >= 1.0) continue;
        float otherZ = viewPosition(coords, otherDepth).z;
        float proximity = 1.0 - smoothstep(radius * 0.25, radius, abs(p.z - otherZ));
        blocked += otherZ >= shifted.z + bias ? proximity : 0.0;
    }
    color = pow(clamp(1.0 - strength * blocked / float(sampleCount), 0.0, 1.0), power);
}
