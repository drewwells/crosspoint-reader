add_executable(PlaceSyncTest
  PlaceSyncTest.cpp
  ${REPO_ROOT}/lib/PlaceSync/PlaceSync.cpp
)

target_include_directories(PlaceSyncTest PRIVATE
  ${REPO_ROOT}/lib/PlaceSync
)

target_link_libraries(PlaceSyncTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(PlaceSyncTest)
