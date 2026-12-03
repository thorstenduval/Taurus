cmake_minimum_required(VERSION 3.16)
project(Taurus CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

if(MSVC)
  add_compile_options(/W4 /permissive-)
else()
  add_compile_options(-Wall -Wextra)
endif()

add_library(taurus_core STATIC
  src/common/log.cpp
  src/mem/bus.cpp
  src/cpu/arm926.cpp
  src/cpu/arm_exec.cpp
  src/cpu/thumb_exec.cpp
  src/cpu/cp15.cpp
  src/cpu/mmu.cpp)
target_include_directories(taurus_core PUBLIC src)

enable_testing()
add_subdirectory(tests)
