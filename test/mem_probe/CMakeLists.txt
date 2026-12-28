add_executable(MemProbeTest
  MemProbeTest.cpp
)

target_include_directories(MemProbeTest PRIVATE
  ${REPO_ROOT}/lib/MemProbe
)

target_link_libraries(MemProbeTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(MemProbeTest)
