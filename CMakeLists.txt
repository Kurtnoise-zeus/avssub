cmake_minimum_required(VERSION 3.21)
project(AVSSub VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT: the plugin is a single DLL without VC++ redistributable dependency.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# AviSynth+ headers (folder that contains avisynth.h and avs/)
set(AVS_INCLUDE_DIR "D:/media-autobuild_suite/build/AviSynthPlus-git/avs_core/include"
    CACHE PATH "AviSynth+ include directory (avisynth.h)")
if(NOT EXISTS "${AVS_INCLUDE_DIR}/avisynth.h")
  message(FATAL_ERROR "avisynth.h not found in AVS_INCLUDE_DIR='${AVS_INCLUDE_DIR}'")
endif()

# libass (text rendering). With vcpkg: x64-windows-static / x86-windows-static triplets (see CMakePresets.json).
find_package(PkgConfig QUIET)
set(AVSSUB_ASS_TARGET "")
if(PkgConfig_FOUND)
  pkg_check_modules(ASS IMPORTED_TARGET libass)
  if(ASS_FOUND)
    set(AVSSUB_ASS_TARGET PkgConfig::ASS)
  endif()
endif()
if(NOT AVSSUB_ASS_TARGET)
  find_path(ASS_INCLUDE_DIR ass/ass.h)
  find_library(ASS_LIBRARY NAMES ass libass)
  if(NOT ASS_INCLUDE_DIR OR NOT ASS_LIBRARY)
    message(FATAL_ERROR "libass not found (vcpkg install libass:<triplet>, or set ASS_INCLUDE_DIR / ASS_LIBRARY)")
  endif()
  add_library(avssub_ass INTERFACE)
  target_include_directories(avssub_ass INTERFACE "${ASS_INCLUDE_DIR}")
  target_link_libraries(avssub_ass INTERFACE "${ASS_LIBRARY}")
  set(AVSSUB_ASS_TARGET avssub_ass)
endif()

add_library(AVSSub SHARED
  src/plugin.cpp
  src/sub_filter.cpp
  src/blend.cpp
  src/timing.cpp
  src/provider_factory.cpp
  src/text_sub.cpp
  src/vobsub.cpp
  src/pgs_sub.cpp
  src/ts_demux.cpp
  src/AVSSub.rc
)

target_include_directories(AVSSub PRIVATE "${AVS_INCLUDE_DIR}" src)
target_link_libraries(AVSSub PRIVATE ${AVSSUB_ASS_TARGET})
target_compile_definitions(AVSSub PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)

if(MSVC)
  target_compile_options(AVSSub PRIVATE /W3 /permissive- /utf-8 /Zc:__cplusplus /MP)
  if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    # AviSynth looks for the undecorated name on x86 too
    target_link_options(AVSSub PRIVATE "/EXPORT:AvisynthPluginInit3=_AvisynthPluginInit3@8")
  endif()
endif()

set_target_properties(AVSSub PROPERTIES PREFIX "" OUTPUT_NAME "AVSSub")
