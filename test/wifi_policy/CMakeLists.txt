add_executable(WifiPolicyTest
  WifiPolicyTest.cpp
  ${REPO_ROOT}/lib/WifiPolicy/WifiPolicy.cpp
)

target_include_directories(WifiPolicyTest PRIVATE
  ${REPO_ROOT}/lib/WifiPolicy
)

target_link_libraries(WifiPolicyTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(WifiPolicyTest)
