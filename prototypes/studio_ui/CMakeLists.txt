# Blender-style Studio UI prototype. Reuses the main project's GLFW, glad, ImGui and settings code.
add_executable(studio_ui_prototype
    main.cpp "${PROJECT_SOURCE_DIR}/src/studio_ui/bui.cpp"
    "${PROJECT_SOURCE_DIR}/src/render_settings.cpp"
    "${PROJECT_SOURCE_DIR}/src/avatar.cpp"
    "${PROJECT_SOURCE_DIR}/src/cloth_physics.cpp"
    "${PROJECT_SOURCE_DIR}/src/renderer.cpp"
    "${PROJECT_SOURCE_DIR}/src/character_profile.cpp")
if(WIN32)
    target_sources(studio_ui_prototype PRIVATE "${PROJECT_SOURCE_DIR}/src/desktop_overlay.cpp")
    target_link_libraries(studio_ui_prototype PRIVATE user32 gdi32 shell32 winmm ole32)
endif()
target_include_directories(studio_ui_prototype PRIVATE
    "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/src/studio_ui" "${PROJECT_SOURCE_DIR}/src/new_menu")
target_include_directories(studio_ui_prototype PRIVATE "${PROJECT_BINARY_DIR}/generated")
target_include_directories(studio_ui_prototype SYSTEM PRIVATE "${stb_SOURCE_DIR}" "${cgltf_SOURCE_DIR}")
target_compile_features(studio_ui_prototype PRIVATE cxx_std_20)
set_target_properties(studio_ui_prototype PROPERTIES CXX_EXTENSIONS OFF)
target_compile_definitions(studio_ui_prototype PRIVATE GLFW_INCLUDE_NONE
    WAIFU_PROTOTYPE_PROMPT="${PROJECT_SOURCE_DIR}/cissia-system-prompt.txt")
target_link_libraries(studio_ui_prototype PRIVATE glfw glm::glm-header-only waifu_gl waifu_imgui)
if(MSVC)
    target_compile_options(studio_ui_prototype PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(studio_ui_prototype PRIVATE -Wall -Wextra -Wpedantic)
endif()
