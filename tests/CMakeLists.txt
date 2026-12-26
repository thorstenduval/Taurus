add_executable(taurus_tests
  test_main.cpp
  test_common.cpp
  test_arm.cpp
  test_thumb.cpp
  test_system.cpp
  test_mmu.cpp
  test_fat16.cpp
  test_hw.cpp
  test_jit.cpp)
target_link_libraries(taurus_tests PRIVATE taurus_core)
add_test(NAME unit COMMAND taurus_tests)
# The same tests on the interpreter, and with everything compiled at once (JIT hosts). TAURUS_JIT_STRICT keeps every flag exact.
add_test(NAME unit-interp COMMAND taurus_tests)
set_tests_properties(unit-interp PROPERTIES ENVIRONMENT "TAURUS_JIT=0")
add_test(NAME unit-jit COMMAND taurus_tests)
set_tests_properties(unit-jit PROPERTIES ENVIRONMENT "TAURUS_JIT_THRESHOLD=1")
foreach(n 1 2 3)
  add_test(NAME unit-jit-block${n} COMMAND taurus_tests)
  set_tests_properties(unit-jit-block${n} PROPERTIES
    ENVIRONMENT "TAURUS_JIT_THRESHOLD=1;TAURUS_JIT_STRICT=1;TAURUS_JIT_MAXBLOCK=${n}")
endforeach()

# Differential-test harness driven by tools/cpu_diff.py
add_executable(taurus-cpu-test cpu_test_cli.cpp)
target_link_libraries(taurus-cpu-test PRIVATE taurus_core)
