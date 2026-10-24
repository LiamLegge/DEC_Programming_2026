cmake_minimum_required(VERSION 3.16)
project(dec2026_evacuation CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_executable(evac
  src/main.cpp
  src/parser.cpp
  src/planner.cpp
  src/maxflow.cpp
  src/report.cpp
  src/advisor.cpp
  src/simulate.cpp
  src/risk.cpp)

if(MSVC)
  target_compile_options(evac PRIVATE /W4)
else()
  target_compile_options(evac PRIVATE -Wall -Wextra)
endif()

# MinGW: link the C++ runtime statically so the exe can't pick up a mismatched
# libstdc++ DLL from another toolchain on PATH (e.g. Git for Windows).
if(MINGW)
  target_link_options(evac PRIVATE -static)
endif()
