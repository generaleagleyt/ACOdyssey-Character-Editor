cmake_minimum_required(VERSION 3.20)
project(CharacterEditor LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static C runtime: the .asi has no extra DLL dependencies.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# The ACO Mod Kit (shared code and libraries): the master copy next to this project on the developer's PC, else the
# copy in kit/ (GitHub; scripts/sync-kit.ps1 refreshes it).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../ACO Mod Kit/kit.cmake")
    set(ACO_KIT "${CMAKE_CURRENT_SOURCE_DIR}/../ACO Mod Kit")
else()
    set(ACO_KIT "${CMAKE_CURRENT_SOURCE_DIR}/kit")
endif()
include("${ACO_KIT}/kit.cmake")

add_library(CharacterEditor SHARED
    src/main.cpp
    src/settings.cpp
    src/heroes.cpp
    src/skins.cpp
    src/editor.cpp
    src/clothes.cpp
    src/links.cpp
    src/custom.cpp src/lookcam.cpp
    src/colours.cpp
    src/eagle.cpp
    src/persave.cpp
    src/tagtables.cpp
    src/crashnote.cpp
    src/dlcforge.cpp
    src/modforge.cpp
    src/armourfit.cpp
    src/dlcskins.cpp
    src/bodyshape.cpp
    src/bodysettings.cpp
    src/shapes.cpp
    src/bounce.cpp)
aco_kit_use(CharacterEditor log sigscan startup overlay gameevents gamestates camdata camhold saves herolink)
target_include_directories(CharacterEditor PRIVATE include)
target_compile_definitions(CharacterEditor PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_compile_options(CharacterEditor PRIVATE /W4 /utf-8)
set_target_properties(CharacterEditor PROPERTIES SUFFIX ".asi")

# For the developer, not shipped: the DLC skins builder (src/dlcforge.cpp) run outside the game, to compare its forge
# byte for byte with tools/build_dlc_forge.py's.
add_executable(DlcForgeTool src/dlcforgetool.cpp src/dlcforge.cpp src/modforge.cpp src/dlcskins.cpp src/armourfit.cpp)
aco_kit_use(DlcForgeTool log startup)
target_compile_definitions(DlcForgeTool PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_compile_options(DlcForgeTool PRIVATE /W4 /utf-8)

# For the developer, not shipped: the armour fit (src/armourfit.cpp) on decoded meshes, against the Python reference
# (tools/retie/all_retie.py's ties).
add_executable(ArmourFitTool src/armourfittool.cpp src/armourfit.cpp)
target_compile_definitions(ArmourFitTool PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_compile_options(ArmourFitTool PRIVATE /W4 /utf-8)
