cmake_minimum_required(VERSION 3.24)
project(compAInion VERSION 0.13.0 LANGUAGES C CXX)

include(FetchContent)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
set(GLM_BUILD_LIBRARY OFF CACHE BOOL "" FORCE)
set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(glfw URL https://codeload.github.com/glfw/glfw/tar.gz/refs/tags/3.4)
FetchContent_Declare(glm URL https://codeload.github.com/g-truc/glm/tar.gz/refs/tags/1.0.1)
FetchContent_Declare(glad URL https://codeload.github.com/Dav1dde/glad/tar.gz/refs/tags/v2.0.8 SOURCE_SUBDIR cmake)
FetchContent_Declare(cgltf URL https://codeload.github.com/jkuhlmann/cgltf/tar.gz/refs/tags/v1.15 SOURCE_SUBDIR unused)
FetchContent_Declare(stb URL https://codeload.github.com/nothings/stb/tar.gz/6b5799bae8a1fe3792691ef4b72ae26434c3e799 SOURCE_SUBDIR unused)
FetchContent_Declare(imgui URL https://codeload.github.com/ocornut/imgui/tar.gz/refs/tags/v1.92.8-docking SOURCE_SUBDIR unused)
if(APPLE)
    enable_language(OBJC) # For GLFW, which would otherwise be compiled as C++.
    enable_language(OBJCXX)
endif()
FetchContent_MakeAvailable(glfw glm glad cgltf stb imgui)
glad_add_library(waifu_gl STATIC REPRODUCIBLE API gl:core=3.3 EXTENSIONS NONE)

add_library(waifu_imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp" "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp" "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp" "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp")
target_include_directories(waifu_imgui SYSTEM PUBLIC "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
target_link_libraries(waifu_imgui PRIVATE glfw ${CMAKE_DL_LIBS})

add_executable(waifu_viewer
    src/main.cpp src/character_profile.cpp src/character_file.cpp src/avatar.cpp src/cloth_physics.cpp src/renderer.cpp src/render_settings.cpp src/tuning_panel.cpp src/voice_controls.cpp
    src/launch.cpp src/first_start.cpp src/updates.cpp src/account.cpp src/scene.cpp src/self_tests.cpp
    src/background_load.cpp src/ui/kit.cpp src/ui/art.cpp src/ui/theme.cpp src/ui/widgets.cpp src/ui/stage.cpp src/ui/rows.cpp src/ui/settings_rows.cpp
    src/ui/shell.cpp src/ui/talk.cpp src/ui/look.cpp src/ui/motion.cpp src/ui/character.cpp src/ui/character_files.cpp src/ui/new_character.cpp src/ui/desktop.cpp src/ui/settings.cpp
    src/ui/dialogs.cpp src/ui/first_start.cpp src/ui/capture.cpp)
target_include_directories(waifu_viewer PRIVATE src)
set(shader_directory "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(shader_entries "")
foreach(shader IN ITEMS avatar.vert mesh_inputs.glsl shadow.frag normals.frag outline.frag lighting.frag
                        fullscreen.vert screen_inputs.glsl ao.frag ao_blur.frag composite.frag)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${shader_directory}/${shader}")
    file(READ "${shader_directory}/${shader}" shader_source)
    string(APPEND shader_entries "    {\"${shader}\", R\"waifu(${shader_source})waifu\"},\n")
endforeach()
# The character the app comes with. The voice scripts read the same file.
set(character_file "${CMAKE_CURRENT_SOURCE_DIR}/tools/default-character.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${character_file}")
file(READ "${character_file}" character)
foreach(key IN ITEMS name voice model clipPrefix startingLook)
    string(JSON character_${key} GET "${character}" ${key})
endforeach()
foreach(index IN ITEMS 0 1)
    string(JSON look${index}_name GET "${character}" looks ${index} name)
    string(JSON look${index}_file GET "${character}" looks ${index} file)
endforeach()
configure_file(src/default_character.hpp.in generated/default_character.hpp @ONLY)
configure_file(src/embedded_shaders.hpp.in generated/embedded_shaders.hpp @ONLY)
target_include_directories(waifu_viewer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_features(waifu_viewer PRIVATE cxx_std_20)
set_target_properties(waifu_viewer PROPERTIES CXX_EXTENSIONS OFF)
target_compile_definitions(waifu_viewer PRIVATE GLFW_INCLUDE_NONE WAIFU_VERSION="${PROJECT_VERSION}"
    WAIFU_SYSTEM_PROMPT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/cissia-system-prompt.txt")
target_include_directories(waifu_viewer SYSTEM PRIVATE "${cgltf_SOURCE_DIR}" "${stb_SOURCE_DIR}")
target_link_libraries(waifu_viewer PRIVATE glfw glm::glm-header-only waifu_gl waifu_imgui)
if(WIN32)
    # A windowed app, so launching it opens no console. main() attaches to the parent console when run from
    # a terminal, and pipes from a parent process (such as the voice session) still work.
    set_target_properties(waifu_viewer PROPERTIES WIN32_EXECUTABLE TRUE OUTPUT_NAME compAInion)
    if(MSVC)
        target_link_options(waifu_viewer PRIVATE /ENTRY:mainCRTStartup)
    endif()
endif()
if(APPLE)
    # The scripts look for the app in build/Release, whatever the generator.
    set_target_properties(waifu_viewer PROPERTIES OUTPUT_NAME compAInion RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Release")
    # What macOS does in place of Windows. The tests use parts of it too.
    file(GLOB mac_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/mac/*.mm" "${CMAKE_CURRENT_SOURCE_DIR}/src/mac/*.cpp")
    add_library(waifu_mac STATIC ${mac_sources})
    target_include_directories(waifu_mac PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_features(waifu_mac PUBLIC cxx_std_20)
    set_target_properties(waifu_mac PROPERTIES CXX_EXTENSIONS OFF OBJCXX_STANDARD 20 OBJCXX_EXTENSIONS OFF)
    target_compile_definitions(waifu_mac PRIVATE GLFW_INCLUDE_NONE WAIFU_VERSION="${PROJECT_VERSION}")
    target_compile_options(waifu_mac PRIVATE -Wall -Wextra -fobjc-arc)
    target_link_libraries(waifu_mac PUBLIC glfw glm::glm-header-only waifu_gl waifu_imgui
        "-framework Cocoa" "-framework Carbon" "-framework CoreText" "-framework CoreGraphics" "-framework QuartzCore" "-framework Security"
        "-framework CoreAudio" "-framework AudioToolbox" "-framework ApplicationServices" "-framework IOKit" "-framework IOSurface" "-framework OpenGL" "-framework UniformTypeIdentifiers")
endif()
if(WIN32 OR APPLE)
    FetchContent_Declare(miniaudio URL https://codeload.github.com/mackron/miniaudio/tar.gz/877ea4a7c2601c7b0f2a44e83dfac42e6470fea6 SOURCE_SUBDIR unused)
    FetchContent_Declare(headaudio URL https://codeload.github.com/met4citizen/HeadAudio/tar.gz/9f7654914559cf3beaf731117d2efa91958ef640 SOURCE_SUBDIR unused)
    FetchContent_MakeAvailable(miniaudio headaudio)
    add_library(waifu_audio STATIC "${miniaudio_SOURCE_DIR}/miniaudio.c")
    target_compile_definitions(waifu_audio PUBLIC MA_NO_DECODING MA_NO_ENCODING MA_NO_ENGINE)
    target_include_directories(waifu_audio SYSTEM PUBLIC "${miniaudio_SOURCE_DIR}")
    target_sources(waifu_viewer PRIVATE src/speech_stream.cpp src/desktop_overlay.cpp src/desktop_settings.cpp src/overlay_drawing.cpp src/voice_overlays.cpp src/approval_prompt.cpp
        src/startup_entry.cpp src/app_ducking.cpp src/remote_view.cpp src/window_frame.cpp)
    target_link_libraries(waifu_viewer PRIVATE waifu_audio)
    if(APPLE)
        target_link_libraries(waifu_viewer PRIVATE waifu_mac)
    else()
        configure_file(src/app.rc.in generated/app.rc @ONLY)
        target_sources(waifu_viewer PRIVATE src/gpu_preference.cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/app.rc")
        target_link_libraries(waifu_viewer PRIVATE user32 gdi32 dwmapi shell32 winmm ole32 ws2_32 advapi32 opengl32 winhttp bcrypt crypt32 comdlg32 d2d1 dwrite)
    endif()
    set(headaudio_modules processor.mjs parameters.mjs ringbuffer.mjs mfcc.mjs vadgate.mjs classifier.mjs training.mjs)
    list(TRANSFORM headaudio_modules PREPEND "${headaudio_SOURCE_DIR}/modules/")
    # The prompts are personal and not in Git, so a fresh clone builds without them.
    set(prompt_files "")
    foreach(prompt IN ITEMS cissia-system-prompt.txt cissia-operating-prompt.txt)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${prompt}")
            list(APPEND prompt_files "${CMAKE_CURRENT_SOURCE_DIR}/${prompt}")
        else()
            message(STATUS "No ${prompt}: voice chat uses the starter prompt in tools/ instead.")
        endif()
    endforeach()
    add_custom_target(waifu_speech_assets
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:waifu_viewer>/headaudio/modules"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            ${headaudio_modules} "$<TARGET_FILE_DIR:waifu_viewer>/headaudio/modules"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${headaudio_SOURCE_DIR}/dist/model-en-mixed.bin" "${headaudio_SOURCE_DIR}/LICENSE"
            "$<TARGET_FILE_DIR:waifu_viewer>/headaudio"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/play_lipsync.mjs"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/desktop_agent.mjs"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/mcp_client.mjs"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/providers.mjs"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/shared_files.mjs"
            "${character_file}"
            ${prompt_files} "$<TARGET_FILE_DIR:waifu_viewer>"
        VERBATIM)
    add_dependencies(waifu_viewer waifu_speech_assets)
endif()
if(MSVC)
    target_compile_options(waifu_viewer PRIVATE /W4 /permissive- /utf-8 /MP)
else()
    target_compile_options(waifu_viewer PRIVATE -Wall -Wextra -Wpedantic)
    if(APPLE)
        target_compile_options(waifu_viewer PRIVATE -Wno-missing-field-initializers -Wno-unknown-pragmas -Wno-unused-private-field)
    endif()
endif()

# Only what the app uses: the folder may hold other pictures while a character is being made.
set(asset_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets")
file(GLOB sample_files "${asset_directory}/CesiumMan*")
add_custom_command(TARGET waifu_viewer POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:waifu_viewer>/assets"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${sample_files} "$<TARGET_FILE_DIR:waifu_viewer>/assets"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${asset_directory}/fonts" "$<TARGET_FILE_DIR:waifu_viewer>/assets/fonts"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${asset_directory}/art" "$<TARGET_FILE_DIR:waifu_viewer>/assets/art"
    VERBATIM)
if(APPLE)
    # macOS reads an app's name and its reasons for each permission from here, also in a program without a bundle.
    set(launcher_only "")
    configure_file(src/mac/app/Info.plist.in generated/Info.plist @ONLY)
    target_link_options(waifu_viewer PRIVATE "SHELL:-Wl,-sectcreate,__TEXT,__info_plist,${CMAKE_CURRENT_BINARY_DIR}/generated/Info.plist")
    set_property(TARGET waifu_viewer APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/generated/Info.plist")
    # compAInion.app next to it, to open from Finder. It only starts the program, whose own icon is the one in the Dock.
    set(launcher_only "    <key>LSUIElement</key>\n    <true/>")
    configure_file(src/mac/app/Info.plist.in generated/app/Info.plist @ONLY)
    add_executable(waifu_app src/mac/app/launcher.mm)
    target_compile_options(waifu_app PRIVATE -Wall -Wextra -Wno-unused-parameter -fobjc-arc)
    target_link_libraries(waifu_app PRIVATE "-framework Cocoa")
    add_dependencies(waifu_viewer waifu_app)
    set(app_bundle "$<TARGET_FILE_DIR:waifu_viewer>/compAInion.app")
    set(app_icon "$<TARGET_FILE_DIR:waifu_viewer>/assets/app-icon.png")
    add_custom_command(TARGET waifu_viewer POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${app_bundle}/Contents/MacOS" "${app_bundle}/Contents/Resources"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:waifu_app>" "${app_bundle}/Contents/MacOS/compAInion"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_CURRENT_BINARY_DIR}/generated/app/Info.plist" "${app_bundle}/Contents/Info.plist"
        COMMAND sips -s format png "${CMAKE_CURRENT_SOURCE_DIR}/src/app_icon.ico" --out "${app_icon}" > /dev/null
        COMMAND sips -s format icns "${app_icon}" --out "${app_bundle}/Contents/Resources/compAInion.icns" > /dev/null
        COMMAND codesign --force --sign - --identifier cc.compainion.app "$<TARGET_FILE:waifu_viewer>"
        COMMAND codesign --force --sign - "${app_bundle}"
        VERBATIM)
endif()

# Like the character models they belong to, the presets are not in Git.
set(preset_files "")
foreach(preset IN ITEMS ${look0_file} ${look1_file})
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/models/${preset}")
        list(APPEND preset_files "${CMAKE_CURRENT_SOURCE_DIR}/models/${preset}")
    endif()
endforeach()
if(preset_files)
    add_custom_target(waifu_presets
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:waifu_viewer>/presets"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${preset_files} "$<TARGET_FILE_DIR:waifu_viewer>/presets")
    add_dependencies(waifu_viewer waifu_presets)
endif()

# compAInion Setup: `cmake --build build --config Release --target waifu_setup`. tools/package.ps1 puts the app's files behind it.
# It shares Studio's drawing kit, but draws with Windows' software Direct3D and brings its own C++ runtime, so it runs on any PC.
if(MSVC)
    configure_file(src/setup/setup.rc.in generated/setup.rc @ONLY)
    set(setup_sources
        src/setup/main.cpp src/setup/engine.cpp src/setup/archive.cpp src/setup/window.cpp src/setup/mascot.cpp src/setup/bundled.cpp
        src/ui/kit.cpp src/ui/theme.cpp src/ui/widgets.cpp
        "${imgui_SOURCE_DIR}/imgui.cpp" "${imgui_SOURCE_DIR}/imgui_draw.cpp" "${imgui_SOURCE_DIR}/imgui_tables.cpp" "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
        "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp" "${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
        "${CMAKE_CURRENT_BINARY_DIR}/generated/setup.rc")
    add_executable(waifu_setup WIN32 EXCLUDE_FROM_ALL ${setup_sources})
    add_executable(waifu_setup_test WIN32 EXCLUDE_FROM_ALL ${setup_sources}) # Keeps to a sandbox. For tools/test_setup.py.
    target_compile_definitions(waifu_setup_test PRIVATE SETUP_TESTING)
    add_executable(waifu_setup_pack EXCLUDE_FROM_ALL src/setup/pack.cpp src/setup/archive.cpp src/setup/engine.cpp)
    foreach(target waifu_setup waifu_setup_test waifu_setup_pack)
        target_compile_features(${target} PRIVATE cxx_std_20)
        set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF MSVC_RUNTIME_LIBRARY MultiThreaded
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/setup/$<CONFIG>") # Apart from the app, which is packaged as a folder.
        target_include_directories(${target} PRIVATE src src/setup)
        target_include_directories(${target} SYSTEM PRIVATE "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WAIFU_VERSION="${PROJECT_VERSION}")
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /MP)
        target_link_libraries(${target} PRIVATE cabinet bcrypt rstrtmgr shell32 ole32 advapi32 user32 gdi32 d3d11 dwmapi uuid)
        # Setup is opened from the Downloads folder. Only Windows' own DLLs may be loaded, never one that lies next to it.
        target_link_options(${target} PRIVATE /DEPENDENTLOADFLAG:0x800 /MANIFEST:NO)
    endforeach()
    set_target_properties(waifu_setup PROPERTIES OUTPUT_NAME compAInion-setup)
endif()

# Checks that need no window or model: `cmake --build build --config Release --target waifu_tests`, then `ctest`.
# tools/run_tests.py runs these and every other test.
enable_testing()
add_custom_target(waifu_tests)
foreach(test IN ITEMS keyed_motion loop_momentum)
    add_executable(${test}_test EXCLUDE_FROM_ALL tests/${test}_test.cpp src/cloth_physics.cpp)
    target_include_directories(${test}_test PRIVATE src)
    target_compile_features(${test}_test PRIVATE cxx_std_20)
    target_link_libraries(${test}_test PRIVATE glm::glm-header-only)
    if(MSVC)
        target_compile_options(${test}_test PRIVATE /W4 /permissive- /utf-8)
    endif()
    set_target_properties(${test}_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,Release>")
    add_test(NAME ${test} COMMAND ${test}_test)
    add_dependencies(waifu_tests ${test}_test)
endforeach()
# Updates, with a server on this computer in GitHub's place. For tools/test_updates.py, which also uses the real app.
if(WIN32 OR APPLE)
    add_executable(updates_test EXCLUDE_FROM_ALL tests/updates_test.cpp src/updates.cpp)
    target_include_directories(updates_test PRIVATE src)
    target_compile_features(updates_test PRIVATE cxx_std_20)
    target_compile_definitions(updates_test PRIVATE UPDATE_TESTING WAIFU_VERSION="${PROJECT_VERSION}")
    target_link_libraries(updates_test PRIVATE "$<$<BOOL:${WIN32}>:winhttp;bcrypt;shell32>" $<$<BOOL:${APPLE}>:waifu_mac>)
    if(MSVC)
        target_compile_options(updates_test PRIVATE /W4 /permissive- /utf-8)
    endif()
    set_target_properties(updates_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,Release>")
    add_dependencies(waifu_tests updates_test)
    # Connecting to an account, with a server on this computer in the real one's place. For tools/test_account.py.
    add_executable(account_test EXCLUDE_FROM_ALL tests/account_test.cpp src/account.cpp)
    target_include_directories(account_test PRIVATE src)
    target_compile_features(account_test PRIVATE cxx_std_20)
    target_compile_definitions(account_test PRIVATE ACCOUNT_TESTING)
    target_link_libraries(account_test PRIVATE "$<$<BOOL:${WIN32}>:winhttp;crypt32>" $<$<BOOL:${APPLE}>:waifu_mac>)
    if(MSVC)
        target_compile_options(account_test PRIVATE /W4 /permissive- /utf-8)
    endif()
    set_target_properties(account_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,Release>")
    add_dependencies(waifu_tests account_test)
    # Characters as files to share, with a library of their own.
    add_executable(character_file_test EXCLUDE_FROM_ALL tests/character_file_test.cpp src/character_file.cpp src/character_profile.cpp
        src/render_settings.cpp src/desktop_settings.cpp)
    target_include_directories(character_file_test PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_include_directories(character_file_test SYSTEM PRIVATE "${cgltf_SOURCE_DIR}")
    target_compile_features(character_file_test PRIVATE cxx_std_20)
    target_compile_definitions(character_file_test PRIVATE GLFW_INCLUDE_NONE)
    target_link_libraries(character_file_test PRIVATE glfw glm::glm-header-only waifu_imgui $<$<BOOL:${APPLE}>:waifu_mac>)
    if(MSVC)
        target_compile_options(character_file_test PRIVATE /W4 /permissive- /utf-8)
    endif()
    set_target_properties(character_file_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,Release>")
    add_test(NAME character_file COMMAND character_file_test)
    add_dependencies(waifu_tests character_file_test)
    # The window that asks for approval, without the rest of the app. For tools/test_approval_prompt.py.
    add_executable(approval_prompt_test EXCLUDE_FROM_ALL tests/approval_prompt_test.cpp src/approval_prompt.cpp)
    target_include_directories(approval_prompt_test PRIVATE src)
    target_compile_features(approval_prompt_test PRIVATE cxx_std_20)
    target_compile_definitions(approval_prompt_test PRIVATE GLFW_INCLUDE_NONE)
    target_link_libraries(approval_prompt_test PRIVATE glfw "$<$<BOOL:${WIN32}>:d2d1;dwrite;user32;gdi32>" $<$<BOOL:${APPLE}>:waifu_mac>)
    if(MSVC)
        target_compile_options(approval_prompt_test PRIVATE /W4 /permissive- /utf-8)
    endif()
    set_target_properties(approval_prompt_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,Release>")
    add_dependencies(waifu_tests approval_prompt_test)
endif()

# The version on compainion.cc also has a part that isn't in this repository. Nothing here needs it.
set(WAIFU_WEBSITE_SOURCE "" CACHE PATH "The folder with the website version's own part")
if(WAIFU_WEBSITE_SOURCE)
    include("${WAIFU_WEBSITE_SOURCE}/website.cmake")
endif()
