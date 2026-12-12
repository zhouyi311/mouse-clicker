cmake_minimum_required(VERSION 3.16)
project(mouse_clicker CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: the exe runs on a clean Windows install, no VC++ redistributable needed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

add_executable(mouse_clicker WIN32 src/main.cpp app.rc)
target_compile_definitions(mouse_clicker PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
if(MSVC)
  target_compile_options(mouse_clicker PRIVATE /utf-8 /W4)
endif()
target_link_libraries(mouse_clicker PRIVATE user32 shell32 comctl32 winmm winhttp)
