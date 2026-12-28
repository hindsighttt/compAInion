#pragma once

// What the app has to know about particular character models, found by the names inside their files. A model that
// isn't listed works too, without these extras. To support another one, add its names here.

#include "default_character.hpp"

#include <algorithm>
#include <string_view>

namespace waifu::known_models {

inline bool contains(const auto& names, std::string_view name) { return std::ranges::find(names, name) != std::end(names); }

// Face meshes whose mouth shapes follow her speech.
inline constexpr std::string_view faces[]{"Cissia_Face", "Velina_Face", "JaneDoe_Face", "Pheony_Face", "Koko_Face", "YiXuan_Face"};
// A mesh with this name has hair bones ("Ctr_...Hair...") that swing by themselves.
inline constexpr std::string_view hair = "Cissia_Hair";
// Meshes that stay hidden: the grapefruit is split across these two. Its animated bones still load.
inline constexpr std::string_view hidden[]{"Cissia_Item_1", "Cissia_Item_2"};
// Toon materials that use the second half of their palette.
inline constexpr std::string_view secondPalette[]{"MAT_Cissia_Hair_T_UI", "MAT_Cissia_Weapon_T_UI"};

// Animations. What follows the prefix says what a clip is for, such as "MC_Idle_Loop".
inline constexpr std::string_view janeClips = "JaneDoe_Default_Ani_";
inline constexpr std::string_view clipPrefixes[]{default_character::clipPrefix, "Cissia_Ani_", "Velina_Ani_", janeClips,
                                                 "YiXuan_Ani_", "YiXuan_TrailsofInk_Ani_"};
// Clips that don't follow those names.
inline constexpr std::string_view idleClips[]{"JaneDoe_Nocturne_Ani_Maincity_Idle",
                                              "YiXuan_TrailsofInk_Ani_MainCity_Idle_Loop"};
inline constexpr std::string_view neutralFaceClips[]{"Pheony_Ani_Gal_Facial_Blink_Idle",
                                                     "YiXuan_Ani_Galgame_Facial_Blink_Idle"};

// Clips whose name marks a one-off reaction or movement play once; everything else can loop.
inline bool playsOnce(std::string_view name) {
    if (name.find("_Start") != std::string_view::npos) return true;
    if (name.starts_with(janeClips)) {
        name.remove_prefix(janeClips.size());
        return name.starts_with("Taunt") || (name.starts_with("UI_") && name != "UI_MainPage_01") ||
               name == "QuestStart" || name == "Run_End" || name == "Walk_End_Interact";
    }
    // Yixuan's clips that can repeat say so. The rest are attacks, reactions and scenes.
    if (name.starts_with("YiXuan_"))
        return name.find("_Loop") == std::string_view::npos && !name.ends_with("_Idle") && !name.ends_with("_UI_MainPage_01");
    return name == "JaneDoe_Nocturne_Ani_MainCity_TurnBack";
}

} // namespace waifu::known_models
