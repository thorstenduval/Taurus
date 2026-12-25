// Unity build of the CPU core: one translation unit so the compiler can inline the instruction handlers and memory accessors
// into the run loop (the hot path) without depending on LTO.
#include "cpu/arm926.cpp"
#include "cpu/arm_exec.cpp"
#include "cpu/thumb_exec.cpp"
#include "cpu/cp15.cpp"
#include "cpu/mmu.cpp"
#include "cpu/jit_x64.cpp"
