uniform sampler2D materialTexture;
uniform sampler2D normalMap;
uniform sampler2D occlusionMap;
uniform sampler2D matcapAtlas;
uniform sampler2D rimDepth;
uniform sampler2D toonPalette;
uniform sampler2DShadow shadowMap;
uniform sampler2D aoMap;
uniform vec2 metallicRoughness;
uniform float normalScale;
uniform float occlusionStrength;
uniform int toonData;
uniform int eyeLayer;
uniform int paletteOffset;
uniform mat3 faceBasis;
uniform bool studioToon;
uniform bool faceMapEnabled;
uniform float faceSoftness;
uniform float toonMapInfluence;
uniform float matcapStrength;
uniform bool hasPalette;
uniform float paletteStrength;
uniform float paletteMidpoint;
uniform float paletteShadowBand;
uniform float paletteSoftness;
uniform float toonSpecular;
uniform mat3 viewRotation;
uniform vec3 camera;
uniform int unlit;
uniform bool lightingEnabled;
uniform bool toonEnabled;
uniform int toonBands;
uniform float toonSoftness;
uniform float toonDiffuse;
uniform vec3 toonShadowTint;
uniform vec3 rimColor;
uniform float rimStrength;
uniform float rimPower;
uniform float rimDepthPixels;
uniform float rimDepthThreshold;
uniform mat4 inverseProjection;
uniform vec3 ambientSky;
uniform vec3 ambientGround;
uniform float ambientIntensity;
uniform vec3 keyDirection;
uniform vec3 keyColor;
uniform vec3 fillDirection;
uniform vec3 fillColor;
uniform float specularStrength;
uniform bool useAo;
uniform vec2 inverseViewport;
uniform bool useShadow;
uniform mat4 lightViewProjection;
uniform float shadowStrength;
uniform float shadowBias;
uniform float shadowSlopeBias;
uniform int shadowFilterRadius;
uniform float shadowStep;
uniform float floorFadeStart;
uniform bool floorShadowOnly;
uniform float floorContactStrength;
uniform float floorCastStrength;
uniform vec3 background;
out vec4 color;

float shadowVisibility(vec3 n) {
    if (!useShadow) return 1.0;
    vec4 clip = lightViewProjection * vec4(worldPosition, 1.0);
    vec3 projected = clip.xyz * 0.5 + 0.5;
    if (any(lessThan(projected, vec3(0.0))) || any(greaterThan(projected, vec3(1.0)))) return 1.0;
    projected.z -= max(shadowBias, shadowSlopeBias * (1.0 - max(dot(n, keyDirection), 0.0)));
    float visibility = 0.0;
    int taps = 0;
    for (int y = -shadowFilterRadius; y <= shadowFilterRadius; ++y) {
        for (int x = -shadowFilterRadius; x <= shadowFilterRadius; ++x) {
            visibility += texture(shadowMap, vec3(projected.xy + vec2(x, y) * shadowStep, projected.z));
            ++taps;
        }
    }
    return mix(1.0, visibility / float(taps), shadowStrength);
}

vec3 shadingNormal(vec3 n) {
    if (isFloor || normalScale == 0.0) return n;
    vec3 dx = dFdx(worldPosition), dy = dFdy(worldPosition);
    vec2 du = dFdx(normalTexCoord), dv = dFdy(normalTexCoord);
    float determinant = du.x * dv.y - du.y * dv.x;
    if (abs(determinant) < 1e-10) return n;
    vec3 tangent = (dx * dv.y - dy * du.y) * sign(determinant);
    tangent -= n * dot(n, tangent);
    if (dot(tangent, tangent) < 1e-16) return n;
    tangent = normalize(tangent);
    vec3 bitangent = cross(n, tangent);
    if (dot(bitangent, (dy * du.x - dx * dv.x) * sign(determinant)) < 0.0) bitangent = -bitangent;
    vec3 sampleNormal = texture(normalMap, normalTexCoord).xyz * 2.0 - 1.0;
    sampleNormal.xy *= normalScale;
    return normalize(mat3(tangent, bitangent, n) * sampleNormal);
}

float depthRim(vec3 normal) {
    if (rimDepthPixels <= 0.0 || alphaMode == 2) return 1.0;
    vec2 direction = (viewRotation * normal).xy;
    float projectedLength = length(direction);
    if (projectedLength < 0.001) return 0.0;
    vec2 here = gl_FragCoord.xy * inverseViewport;
    vec2 there = here + direction * (rimDepthPixels / projectedLength) * inverseViewport;
    if (any(lessThan(there, vec2(0.0))) || any(greaterThan(there, vec2(1.0)))) return 1.0;
    float depth = texture(rimDepth, there).r;
    if (depth >= 1.0) return 1.0;
    vec4 closePoint = inverseProjection * vec4(here * 2.0 - 1.0, gl_FragCoord.z * 2.0 - 1.0, 1.0);
    vec4 farPoint = inverseProjection * vec4(there * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    return smoothstep(rimDepthThreshold, rimDepthThreshold * 4.0,
                      closePoint.z / closePoint.w - farPoint.z / farPoint.w);
}

vec3 directLight(vec3 base, float metal, float roughness, vec3 n, vec3 v, vec3 l, vec3 radiance, float rampBias) {
    float nl = max(dot(n, l), 0.0);
    if (nl <= 0.0 && rampBias <= 0.0) return vec3(0.0);
    vec3 h = normalize(l + v + vec3(1e-7));
    float nv = max(dot(n, v), 0.001);
    float nh = max(dot(n, h), 0.0);
    float vh = max(dot(v, h), 0.0);
    float a = roughness * roughness;
    float a2 = a * a;
    float denominator = nh * nh * (a2 - 1.0) + 1.0;
    float distribution = a2 / max(3.141593 * denominator * denominator, 1e-8);
    float viewTerm = nl * sqrt(nv * nv * (1.0 - a2) + a2);
    float lightTerm = nv * sqrt(nl * nl * (1.0 - a2) + a2);
    float visibility = 0.5 / max(viewTerm + lightTerm, 1e-5);
    vec3 f0 = mix(vec3(0.04), base, metal);
    vec3 fresnel = f0 + (1.0 - f0) * pow(1.0 - vh, 5.0);
    vec3 specular = fresnel * distribution * visibility * specularStrength;
    if (toonEnabled && !isFloor) {
        float levels = float(toonBands - 1);
        float gradient = clamp(dot(n, l) + rampBias, 0.0, 1.0) * levels;
        float edge = max(toonSoftness, 0.0001);
        float band = (floor(gradient) + smoothstep(0.5 - edge, 0.5 + edge, fract(gradient))) / levels;
        return radiance * (base * band * toonDiffuse * mix(1.0, 0.45, metal) + specular * nl * toonSpecular);
    }
    vec3 diffuse = (1.0 - fresnel) * (1.0 - metal) * base / 3.141593;
    return (diffuse + specular) * radiance * nl;
}

vec4 toonFace(vec3 geometry, vec3 v) {
    vec4 base = texture(baseTexture, texCoord, -1.0) * baseColor;
    if (toonData == 4) {
        vec3 eyeLight = studioToon ? vec3(1.0) : keyColor * toonDiffuse;
        return base * eyeTint * vec4(eyeLight, 1.0);
    }
    vec3 up = normalize(faceBasis[1]);
    vec3 forward = normalize(faceBasis[2]);
    vec3 side = normalize(cross(up, forward));
    vec3 flatLight = normalize(keyDirection - dot(keyDirection, up) * up + forward * 1e-6);
    float angle = acos(clamp(dot(forward, flatLight), -1.0, 1.0)) / 3.141593;
    vec4 mask = texture(occlusionMap, occlusionTexCoord);
    vec4 mirrored = texture(occlusionMap, vec2(1.0 - occlusionTexCoord.x, occlusionTexCoord.y));
    float threshold = (dot(side, flatLight) < 0.0 ? mirrored.r : mask.r) + mask.g - 0.5;
    float width = max(faceSoftness, 0.001);
    float mapLit = smoothstep(angle - width, angle + width, threshold);
    float lambert = dot(geometry, keyDirection) * 0.5 + 0.5;
    float lit = mix(smoothstep(0.45, 0.55, lambert), mapLit, mask.a);
    lit = min(lit, shadowVisibility(geometry));

    // Vertex blue labels face regions. It is metadata and does not tint the diffuse texture.
    int region = tint.b < 0.002322 ? 1 : (tint.b < 0.019607 ? 0 : 2);
    vec3 shallow = region == 0 ? vec3(0.891262, 0.796917, 0.796917)
                  : vec3(region == 1 ? 0.893289 : 0.612066);
    vec3 faceColor = base.rgb * mix(shallow, vec3(1.0), lit) * keyColor * toonDiffuse;
    if (studioToon) {
        vec3 skinShallow = vec3(0.8879, 0.7913, 0.7913);
        vec3 skinShadow = vec3(0.7682, 0.6038, 0.6038);
        float shallowWeight = smoothstep(0.20, 0.40, mix(lambert, mapLit, mask.a));
        faceColor = base.rgb * mix(mix(skinShadow, skinShallow, shallowWeight), vec3(1.0), lit);
    } else {
        vec3 flatView = normalize(v - dot(v, up) * up + forward * 1e-6);
        float nose = mask.b * (1.0 - smoothstep(0.82, 0.92, dot(flatView, forward)));
        faceColor = mix(faceColor, base.rgb * vec3(0.4, 0.0882, 0.0882), nose);
    }
    return vec4(faceColor, base.a);
}

void main() {
    vec4 surface = surfaceColor();
    if (eyeLayer == 2) {
        // Multiplied with what is under it, so it is premultiplied and takes no light of its own.
        vec4 shade = texture(baseTexture, texCoord, -1.0) * baseColor * eyeTint;
        color = vec4(min(shade.rgb, vec3(1.0)) * shade.a, shade.a);
        return;
    }
    if (!isFloor && lightingEnabled && toonEnabled && faceMapEnabled && (toonData == 3 || toonData == 4)) {
        vec4 face = toonFace(geometricNormal(), normalize(camera - worldPosition));
        color = vec4(face.rgb, alphaMode == 2 ? face.a : 1.0);
        return;
    }
    vec3 lit = surface.rgb;
    if (lightingEnabled && unlit == 0) {
        vec3 geometry = geometricNormal();
        vec3 n = shadingNormal(geometry);
        vec3 v = normalize(camera - worldPosition + vec3(1e-7));
        vec2 material = metallicRoughness;
        if (!isFloor) material *= texture(materialTexture, materialTexCoord).bg;
        float metal = clamp(material.x, 0.0, 1.0);
        float roughness = clamp(material.y, 0.045, 1.0);
        float screenOcclusion = useAo ? texture(aoMap, gl_FragCoord.xy * inverseViewport).r : 1.0;
        int dataFormat = abs(toonData);
        bool authoredToon = !isFloor && toonEnabled && (dataFormat == 1 || dataFormat == 2 || dataFormat == 5);
        vec3 data = vec3(1.0, 0.5, 0.0);
        if (!isFloor && (occlusionStrength > 0.0 || authoredToon)) data = texture(occlusionMap, occlusionTexCoord).rgb;
        float baked = isFloor ? 1.0 : mix(1.0, data.r, occlusionStrength);
        float rampBias = authoredToon ? ((data.g - 0.5) * 0.55 - (1.0 - baked) * 0.30) * toonMapInfluence : 0.0;
        float mapWeight = clamp(toonMapInfluence, 0.0, 1.0);
        float occlusion = screenOcclusion * mix(1.0, baked, authoredToon ? mapWeight : 1.0);
        vec3 ambient = mix(ambientGround, ambientSky, n.y * 0.5 + 0.5) * ambientIntensity * occlusion;
        float shadow = shadowVisibility(geometry);
        if (isFloor) shadow = mix(1.0, shadow, floorCastStrength);
        lit = surface.rgb * ambient * mix(1.0, 0.35, metal);
        if (toonEnabled && !isFloor) lit *= mix(toonShadowTint, vec3(1.0), max(dot(n, keyDirection), 0.0) * shadow);
        lit += directLight(surface.rgb, metal, roughness, n, v, keyDirection, keyColor, rampBias) * shadow;
        vec3 fill = directLight(surface.rgb, metal, roughness, n, v, fillDirection, fillColor, rampBias * 0.4);
        lit += fill;
        float paletteWeight = 0.0;
        if (authoredToon) {
            ivec2 dimensions = textureSize(occlusionMap, 0);
            ivec2 pixel = min(ivec2(fract(occlusionTexCoord) * vec2(dimensions)), dimensions - 1);
            float selector = texelFetch(occlusionMap, pixel, 0).a;
            int code = int(round(selector * 255.0));
            bool packedPalette = dataFormat == 2 || dataFormat == 5;
            int slotCount = dataFormat == 5 ? 8 : 4;
            float slot = packedPalette ? float(code % slotCount) : round(selector * 3.0);
            if (packedPalette && hasPalette && textureSize(toonPalette, 0).x >= 2 && paletteStrength > 0.0) {
                int region = min(code / slotCount, textureSize(toonPalette, 0).y - 1);
                int row = min(region + paletteOffset, textureSize(toonPalette, 0).y - 1);
                if (textureSize(toonPalette, 0).x < 4) row = region;
                vec3 shallow = texelFetch(toonPalette, ivec2(0, row), 0).rgb;
                vec3 deep = texelFetch(toonPalette, ivec2(1, row), 0).rgb;
                // The authored maps shift the half-Lambert ramp before the two band transitions.
                float incidence = 0.5 + 0.5 * dot(n, keyDirection)
                    + ((data.g - 0.5) - 0.5 * (1.0 - data.r)) * toonMapInfluence;
                float softness = max(paletteSoftness, 0.001);
                float deepEdge = paletteMidpoint - paletteShadowBand;
                float shallowWeight = smoothstep(deepEdge - softness, deepEdge + softness, incidence);
                float keyWeight = min(smoothstep(paletteMidpoint - softness, paletteMidpoint + softness, incidence), shadow);
                vec3 tint = mix(mix(deep, shallow, shallowWeight), vec3(1.0), keyWeight);
                vec3 diffuse = surface.rgb * (1.0 - metal) * tint * keyColor * toonDiffuse * screenOcclusion;
                if (studioToon && textureSize(toonPalette, 0).x >= 4) {
                    shallow = texelFetch(toonPalette, ivec2(2, row), 0).rgb;
                    deep = texelFetch(toonPalette, ivec2(3, row), 0).rgb;
                    float ramp = dot(n, keyDirection) + (data.g * 4.0 - 2.0) * toonMapInfluence;
                    shallowWeight = smoothstep(-0.3333 - softness, -0.3333 + softness, ramp);
                    keyWeight = min(smoothstep(0.3333 - softness, 0.3333 + softness, ramp), shadow);
                    vec3 studioTint = mix(mix(deep, shallow, shallowWeight), vec3(1.0), keyWeight);
                    diffuse = surface.rgb * studioTint * mix(vec3(1.0), keyColor * toonDiffuse, keyWeight)
                        * screenOcclusion;
                }
                float gloss = clamp((1.0 - roughness) / 0.78, 0.0, 1.0);
                vec3 halfVector = normalize(keyDirection + v + vec3(1e-7));
                float lobe = pow(max(dot(n, halfVector), 0.0), exp2(2.0 + gloss * 9.0));
                float specular = smoothstep(0.49, 0.51, lobe) * gloss * mix(0.2, 1.0, keyWeight);
                if (region == 6 && !studioToon) {
                    // This region paints the highlight shape into the gloss map.
                    float facing = smoothstep(0.0, 0.1, dot(n, v) * 0.9);
                    specular = facing * smoothstep(0.49, 0.51, gloss * 2.5) * mix(0.25, 1.0, keyWeight);
                }
                vec3 highlight = mix(vec3(1.0), surface.rgb * 2.0, metal) * keyColor * toonDiffuse
                    * (specular * toonSpecular * specularStrength);
                paletteWeight = paletteStrength * mapWeight;
                lit = mix(lit, diffuse + highlight + fill, paletteWeight);
            }
            if (toonData > 0 && slot > 0.0 && matcapStrength > 0.0) {
                vec2 coords = (viewRotation * n).xy * vec2(0.49, -0.49) + 0.5;
                ivec2 atlasSize = textureSize(matcapAtlas, 0);
                float tiles = dataFormat == 5 ? float(atlasSize.x) / float(atlasSize.y) : 3.0;
                vec3 reflection = texture(matcapAtlas, vec2((coords.x + slot - 1.0) / tiles, coords.y)).rgb;
                vec3 accent = reflection * mix(vec3(0.65), surface.rgb * 1.7, metal);
                lit = mix(lit, lit * 0.55 + accent, clamp(data.b * matcapStrength, 0.0, 1.0));
            }
        }
        if (toonEnabled && !isFloor && rimStrength > 0.0) {
            float facing = clamp(dot(geometry, v), 0.0, 1.0);
            float facingLight = mix(max(dot(n, fillDirection), 0.0),
                                    0.5 + 0.5 * dot(n, keyDirection), paletteWeight);
            lit += surface.rgb * rimColor * (rimStrength * pow(1.0 - facing, rimPower) * facingLight * depthRim(geometry));
        }
        if (isFloor && floorShadowOnly) {
            lit = background * min(shadow, clamp(1.0 - (1.0 - occlusion) * floorContactStrength, 0.0, 1.0));
        }
    }
    if (isFloor && floorShadowOnly && !lightingEnabled) lit = background;
    if (isFloor) lit = mix(lit, background, smoothstep(floorFadeStart, 1.0, length(floorCoord)));
    color = vec4(lit, alphaMode == 2 ? surface.a : 1.0);
}
