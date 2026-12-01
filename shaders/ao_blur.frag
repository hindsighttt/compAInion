uniform sampler2D sourceAo;
uniform vec2 stepUv;
uniform int blurRadius;
uniform float depthSharpness;
uniform float normalSharpness;

void main() {
    float depth = texture(sceneDepth, uv).r;
    color = 1.0;
    if (depth >= 1.0) return;
    vec3 n = normalize(texture(sceneNormals, uv).xyz);
    float z = viewPosition(uv, depth).z;
    float sum = 0.0;
    float weights = 0.0;
    float sigma = max(float(blurRadius) * 0.6, 0.5);
    for (int i = -blurRadius; i <= blurRadius; ++i) {
        vec2 coords = clamp(uv + stepUv * float(i), vec2(0.0), vec2(1.0));
        float otherDepth = texture(sceneDepth, coords).r;
        if (otherDepth >= 1.0) continue;
        float otherZ = viewPosition(coords, otherDepth).z;
        vec3 otherN = normalize(texture(sceneNormals, coords).xyz);
        float dist = float(i) / sigma;
        float weight = exp(-0.5 * dist * dist - abs(otherZ - z) * depthSharpness
                           - (1.0 - clamp(dot(n, otherN), 0.0, 1.0)) * normalSharpness);
        sum += texture(sourceAo, coords).r * weight;
        weights += weight;
    }
    color = sum / max(weights, 1e-6);
}
