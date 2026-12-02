#pragma once

#include <algorithm>
#include <array>

namespace waifu {

template<class Settings, class Section, class Number, class Flag, class Vector, class Choices>
void visitRenderSettings(Settings& settings, Section section, Number number, Flag flag, Vector vector, Choices choices) {
    section("Lighting");
    auto& lighting = settings.lighting;
    flag("lighting.enabled", lighting.enabled);
    flag("lighting.toon", lighting.toon);
    number("lighting.toon_bands", lighting.toonBands, 2, 8);
    number("lighting.toon_softness", lighting.toonSoftness, 0.0f, 0.49f);
    number("lighting.toon_diffuse", lighting.toonDiffuse, 0.0f, 2.0f);
    vector("lighting.toon_shadow_tint", lighting.toonShadowTint);
    vector("lighting.ambient_sky", lighting.ambientSky);
    vector("lighting.ambient_ground", lighting.ambientGround);
    number("lighting.ambient_intensity", lighting.ambientIntensity, 0.0f, 16.0f);
    vector("lighting.key_direction", lighting.key.direction, true);
    vector("lighting.key_color", lighting.key.color);
    number("lighting.key_intensity", lighting.key.intensity, 0.0f, 32.0f);
    vector("lighting.fill_direction", lighting.fill.direction, true);
    vector("lighting.fill_color", lighting.fill.color);
    number("lighting.fill_intensity", lighting.fill.intensity, 0.0f, 32.0f);
    number("lighting.specular", lighting.specular, 0.0f, 4.0f);
    number("lighting.exposure", lighting.exposure, -8.0f, 8.0f);
    flag("lighting.tone_mapping", lighting.toneMapping);
    vector("lighting.background", lighting.background);

    section("Style");
    auto& style = settings.style;
    flag("style.studio_toon", style.studioToon);
    flag("style.face_map", style.faceMap);
    number("style.face_softness", style.faceSoftness, 0.0f, 0.49f);
    number("style.toon_maps", style.toonMaps, 0.0f, 2.0f);
    number("style.matcap_strength", style.matcapStrength, 0.0f, 2.0f);
    number("style.palette_strength", style.paletteStrength, 0.0f, 1.0f);
    number("style.palette_midpoint", style.paletteMidpoint, 0.0f, 1.0f);
    number("style.palette_shadow_band", style.paletteShadowBand, 0.0f, 1.0f);
    number("style.palette_softness", style.paletteSoftness, 0.0f, 0.49f);
    number("style.toon_specular", style.toonSpecular, 0.0f, 2.0f);
    flag("style.outline", style.outline);
    number("style.outline_width", style.outlineWidth, 0.0f, 6.0f);
    vector("style.outline_color", style.outlineColor);
    number("style.outline_tint", style.outlineTint, 0.0f, 1.0f);
    flag("style.rim", style.rim);
    vector("style.rim_color", style.rimColor);
    number("style.rim_strength", style.rimStrength, 0.0f, 2.0f);
    number("style.rim_power", style.rimPower, 0.5f, 12.0f);
    number("style.rim_depth_pixels", style.rimDepthPixels, 0.0f, 8.0f);
    number("style.rim_depth_threshold", style.rimDepthThreshold, 0.001f, 0.1f);

    section("Ambient occlusion");
    auto& ao = settings.ao;
    flag("ao.enabled", ao.enabled);
    number("ao.samples", ao.samples, 4, 64);
    number("ao.scale", ao.scale, 0.25f, 1.0f);
    number("ao.radius", ao.radius, 0.01f, 1.0f);
    number("ao.bias", ao.bias, 0.0f, 0.1f);
    number("ao.strength", ao.strength, 0.0f, 8.0f);
    number("ao.power", ao.power, 0.1f, 8.0f);
    number("ao.blur_radius", ao.blurRadius, 0, 4);
    number("ao.depth_sharpness", ao.depthSharpness, 0.0f, 64.0f);
    number("ao.normal_sharpness", ao.normalSharpness, 0.0f, 64.0f);

    section("Shadows");
    auto& shadows = settings.shadows;
    flag("shadows.enabled", shadows.enabled);
    choices("shadows.resolution", shadows.resolution, std::array{128, 256, 512, 1024, 2048, 4096, 8192});
    number("shadows.strength", shadows.strength, 0.0f, 1.0f);
    number("shadows.bias", shadows.bias, 0.0f, 0.02f);
    number("shadows.slope_bias", shadows.slopeBias, 0.0f, 0.02f);
    number("shadows.filter_radius", shadows.filterRadius, 0, 4);
    number("shadows.filter_spacing", shadows.filterSpacing, 0.25f, 4.0f);
    number("shadows.padding", shadows.padding, 1.05f, 4.0f);
    flag("shadows.blended_casters", shadows.blendedCasters);
    number("shadows.blend_cutoff", shadows.blendCutoff, 0.0f, 1.0f);

    section("Anti-aliasing");
    auto& aa = settings.aa;
    choices("aa.msaa", aa.msaa, std::array{0, 2, 4, 8, 16});
    flag("aa.fxaa", aa.fxaa);
    number("aa.fxaa_contrast", aa.fxaaContrast, 0.0f, 1.0f);
    number("aa.fxaa_minimum", aa.fxaaMinimum, 0.0f, 1.0f);
    number("aa.fxaa_strength", aa.fxaaStrength, 0.0f, 1.0f);
    number("aa.fxaa_span", aa.fxaaSpan, 1.0f, 16.0f);

    section("Floor");
    auto& floor = settings.floor;
    flag("floor.enabled", floor.enabled);
    flag("floor.shadow_only", floor.shadowOnly);
    number("floor.contact_strength", floor.contactStrength, 0.0f, 2.0f);
    number("floor.cast_strength", floor.castStrength, 0.0f, 1.0f);
    vector("floor.color", floor.color);
    number("floor.radius", floor.radius, 0.5f, 12.0f);
    number("floor.offset", floor.offset, -0.25f, 0.25f);
    number("floor.fade_start", floor.fadeStart, 0.0f, 0.99f);
    number("floor.roughness", floor.roughness, 0.04f, 1.0f);

    section("Hair motion");
    auto& hair = settings.hair;
    flag("hair.enabled", hair.enabled);
    flag("hair.preview_head_sway", hair.preview);
    number("hair.frequency_hz", hair.frequency, 0.5f, 8.0f);
    number("hair.damping_ratio", hair.damping, 0.25f, 0.95f);
    number("hair.max_bend_degrees", hair.bendDegrees, 0.0f, 30.0f);
    number("hair.preview_degrees", hair.previewDegrees, 0.0f, 35.0f);

    section("Cloth physics");
    auto& cloth = hair.cloth;
    flag("cloth.enabled", cloth.enabled);
    flag("cloth.colliders", cloth.colliders);
    number("cloth.collider_scale", cloth.colliderScale, 0.25f, 2.5f);
    const auto group = [&](const char* stiffness, const char* drag, const char* bend, auto& chain) {
        number(stiffness, chain.stiffness, 1.0f, 80.0f);
        number(drag, chain.drag, 0.0f, 0.95f);
        number(bend, chain.maxBendDegrees, 0.0f, 90.0f);
    };
    group("cloth.hair_stiffness", "cloth.hair_drag", "cloth.hair_max_bend_degrees", cloth.hair);
    group("cloth.skirt_stiffness", "cloth.skirt_drag", "cloth.skirt_max_bend_degrees", cloth.skirt);
    group("cloth.tail_stiffness", "cloth.tail_drag", "cloth.tail_max_bend_degrees", cloth.tail);
    group("cloth.accessory_stiffness", "cloth.accessory_drag", "cloth.accessory_max_bend_degrees", cloth.accessory);

    section("Diagnostics");
    flag("display.vsync", settings.vsync);
}

} // namespace waifu
