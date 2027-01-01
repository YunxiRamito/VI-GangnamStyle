cmake_minimum_required(VERSION 3.20)
project(VI_GangnamStyle LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# MinHook static library (vendored, BSD-2-Clause)
add_library(minhook STATIC
    third_party/minhook/buffer.c
    third_party/minhook/hook.c
    third_party/minhook/trampoline.c
    third_party/minhook/hde/hde64.c
)
target_include_directories(minhook PUBLIC third_party/minhook)
if(MINGW)
    target_compile_options(minhook PRIVATE -O2 -Wall)
endif()

# Shared config/slot/log library (also linked by offline tests)
add_library(vidance_config STATIC
    src/common/log.cpp
    src/config/addon_catalog.cpp
    src/config/hotkey_slots.cpp
)
target_include_directories(vidance_config PUBLIC src)

# Core game DLL: mods/vi_dance_core.dll
add_library(vi_dance_core SHARED
    src/common/game_locator.cpp
    src/audio/music_player.cpp
    src/engine/game_runtime.cpp
    src/engine/pose_hooks.cpp
    src/engine/dance_controller.cpp
    src/dllmain.cpp
)
target_include_directories(vi_dance_core PRIVATE src)
target_include_directories(vi_dance_core SYSTEM PRIVATE
    third_party/vi_emotes
    third_party/minhook
)
target_link_libraries(vi_dance_core PRIVATE
    vidance_config
    minhook
    psapi
    ole32
    winmm
)
set_target_properties(vi_dance_core PROPERTIES
    PREFIX ""
    OUTPUT_NAME "vi_dance_core"
    SUFFIX ".dll"
)

if(MINGW)
    target_compile_options(vidance_config PRIVATE -O2 -Wall -Wextra)
    target_compile_options(vi_dance_core PRIVATE -O2 -Wall -Wextra -Wno-missing-field-initializers)
    # Zero external MinGW DLL dependencies (no libstdc++-6.dll / libgcc / libwinpthread)
    target_link_options(vi_dance_core PRIVATE
        -static
        -static-libgcc
        -static-libstdc++
        -Wl,--gc-sections
    )
elseif(MSVC)
    target_compile_options(vidance_config PRIVATE /O2 /W4 /utf-8)
    target_compile_options(vi_dance_core PRIVATE /O2 /W4 /utf-8 /EHsc)
endif()

# Offline tests
enable_testing()

add_executable(test_addons_and_slots
    tests/test_addons_and_slots.cpp
)
target_include_directories(test_addons_and_slots PRIVATE src)
target_link_libraries(test_addons_and_slots PRIVATE vidance_config)
if(MINGW)
    target_link_options(test_addons_and_slots PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_test(NAME addons_and_slots COMMAND test_addons_and_slots)

add_executable(test_pose_core
    tests/test_pose_core.cpp
)
target_include_directories(test_pose_core PRIVATE src third_party/vi_emotes)
if(MINGW)
    target_link_options(test_pose_core PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_test(NAME pose_core COMMAND test_pose_core
    "${CMAKE_SOURCE_DIR}/addons/gangnamstyle/assets"
    "${CMAKE_SOURCE_DIR}/addons/hardtraining/assets"
    "${CMAKE_SOURCE_DIR}/addons/californiagurls/assets"
    "${CMAKE_SOURCE_DIR}/addons/specialist/assets"
    "${CMAKE_SOURCE_DIR}/addons/drunkenbutterfly/assets"
    "${CMAKE_SOURCE_DIR}/addons/superidol105/assets"
    "${CMAKE_SOURCE_DIR}/addons/loligodrequiem/assets")

add_executable(test_game_locator tests/test_game_locator.cpp src/common/game_locator.cpp)
target_include_directories(test_game_locator PRIVATE src)
target_link_libraries(test_game_locator PRIVATE psapi)
if(MINGW)
    target_link_options(test_game_locator PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_test(NAME game_locator COMMAND test_game_locator)
