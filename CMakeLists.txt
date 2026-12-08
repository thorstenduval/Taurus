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
  src/cpu/mmu.cpp
  src/hw/onenand.cpp
  src/hw/unknown.cpp
  src/hw/cbus.cpp
  src/hw/intc.cpp
  src/hw/lcd.cpp
  src/debug/printf_fmt.cpp
  src/debug/fwhooks.cpp
  src/boot/bootrom.cpp
  src/boot/xsr_format.cpp
  src/boot/hle_patches.cpp
  src/boot/hle_inject.cpp
  src/machine/raps2.cpp)
target_include_directories(taurus_core PUBLIC src)

# Link-time optimisation: the interpreter's hot path (step -> exec_thumb/exec_arm -> handlers -> memory access) spans several
# translation units; LTO lets the compiler inline across them (TAURUS_LTO=OFF disables).
option(TAURUS_LTO "Enable link-time optimisation" ON)
if(TAURUS_LTO AND NOT MSVC)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT ipo_ok OUTPUT ipo_msg)
  if(ipo_ok)
    set_property(TARGET taurus_core PROPERTY INTERPROCEDURAL_OPTIMIZATION ON)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
  endif()
endif()

add_executable(taurus src/frontend/main.cpp)
target_link_libraries(taurus PRIVATE taurus_core)

# Optional SDL2 window (--window). Found via sdl2-config (MacPorts/Homebrew/Linux).
find_program(SDL2_CONFIG sdl2-config)
if(SDL2_CONFIG)
  execute_process(COMMAND ${SDL2_CONFIG} --cflags OUTPUT_VARIABLE SDL2_CFLAGS OUTPUT_STRIP_TRAILING_WHITESPACE)
  execute_process(COMMAND ${SDL2_CONFIG} --libs OUTPUT_VARIABLE SDL2_LIBS OUTPUT_STRIP_TRAILING_WHITESPACE)
  separate_arguments(SDL2_CFLAGS_LIST UNIX_COMMAND "${SDL2_CFLAGS}")
  separate_arguments(SDL2_LIBS_LIST UNIX_COMMAND "${SDL2_LIBS}")
  target_compile_definitions(taurus PRIVATE TAURUS_SDL=1)
  target_compile_options(taurus PRIVATE ${SDL2_CFLAGS_LIST})
  target_link_libraries(taurus PRIVATE ${SDL2_LIBS_LIST})
  message(STATUS "SDL2 window enabled")
endif()

enable_testing()
add_subdirectory(tests)
