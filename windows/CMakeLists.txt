cmake_minimum_required(VERSION 3.16)
project(RainGlass CXX RC)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(RainGlass WIN32
    src/main.cpp src/sim.cpp src/common.cpp src/renderer.cpp src/capture.cpp
    src/overlay.cpp src/audio.cpp src/rendertest.cpp rainglass.rc)
target_compile_definitions(RainGlass PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(RainGlass PRIVATE d3d11 dxgi winmm windowscodecs ole32 shell32 user32 gdi32 advapi32 uuid)

if(MSVC)
    target_compile_options(RainGlass PRIVATE /W3 /utf-8 /permissive-)
    set_property(TARGET RainGlass PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")   # no VC++ redistributable needed
else()
    target_link_options(RainGlass PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()
