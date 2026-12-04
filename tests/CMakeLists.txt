add_executable(taurus_tests
  test_main.cpp
  test_common.cpp
  test_arm.cpp
  test_thumb.cpp
  test_system.cpp
  test_mmu.cpp
  test_hw.cpp)
target_link_libraries(taurus_tests PRIVATE taurus_core)
add_test(NAME unit COMMAND taurus_tests)

# Differential-test harness driven by tools/cpu_diff.py
add_executable(taurus-cpu-test cpu_test_cli.cpp)
target_link_libraries(taurus-cpu-test PRIVATE taurus_core)
