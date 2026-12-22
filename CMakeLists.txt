cmake_minimum_required(VERSION 3.20)
project(sonanta VERSION 1.0.0 LANGUAGES C CXX)

# Static MSVC runtime for every target, raylib included. If only the
# executable is /MT while raylib stays /MD, raylib's objects reference
# __imp_* CRT symbols the static runtime does not provide (LNK2019).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# raylib: one static C library for window/OpenGL/input/text/image and MP3
# streaming (miniaudio inside). Fetched pinned so the repo stays tiny and
# every platform builds the exact same version.
include(FetchContent)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
# Trim raylib to what an MP3 player needs: JPG/PNG cover art + MP3 audio.
# Everything else (models, WAV/OGG/XM/MOD, extra image formats) is size.
set(CUSTOMIZE_BUILD ON CACHE BOOL "" FORCE)
set(SUPPORT_FILEFORMAT_JPG ON CACHE BOOL "" FORCE)
foreach(fmt BMP GIF QOI DDS FNT OBJ MTL IQM GLTF VOX WAV OGG QOA XM MOD)
    set(SUPPORT_FILEFORMAT_${fmt} OFF CACHE BOOL "" FORCE)
endforeach()
set(SUPPORT_MODULE_RMODELS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(raylib
    URL https://codeload.github.com/raysan5/raylib/tar.gz/refs/tags/6.2
)
FetchContent_MakeAvailable(raylib)
# Pin the audio device to 48 kHz so the equalizer's biquad coefficients
# (computed for 48 kHz, the rate the stream processor receives) are exact.
target_compile_definitions(raylib PRIVATE AUDIO_DEVICE_SAMPLE_RATE=48000)

set(SONANTA_SOURCES
    src/main.cpp
    third_party/tinyfiledialogs.c
)
if(WIN32)
    list(APPEND SONANTA_SOURCES src/sonanta.rc src/win_media.cpp)
endif()

if(WIN32)
    add_executable(sonanta WIN32 ${SONANTA_SOURCES})
else()
    add_executable(sonanta ${SONANTA_SOURCES})
endif()

target_include_directories(sonanta PRIVATE third_party src)
target_link_libraries(sonanta PRIVATE raylib)

# Static runtime where possible: one file to ship, nothing beside it.
if(MSVC)
    set_property(TARGET sonanta PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    target_compile_options(sonanta PRIVATE /O1 /utf-8 /W3)
    # WIN32 subsystem (no console window) with a plain main(): MSVC
    # otherwise looks for WinMain and the link fails with LNK2019.
    # MinGW accepts main() as-is, which is why local builds passed.
    target_link_options(sonanta PRIVATE /ENTRY:mainCRTStartup)
else()
    target_compile_options(sonanta PRIVATE -Os -ffunction-sections -fdata-sections)
    if(WIN32)
        target_link_options(sonanta PRIVATE -static -s -Wl,--gc-sections)
    else()
        target_link_options(sonanta PRIVATE -s -Wl,--gc-sections)
    endif()
endif()
