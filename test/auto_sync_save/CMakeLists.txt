add_executable(AutoSyncSaveTest
  AutoSyncSaveTest.cpp
  ${REPO_ROOT}/src/sync/AutoSync.cpp
  ${REPO_ROOT}/lib/PlaceSync/PlaceSync.cpp
)

target_include_directories(AutoSyncSaveTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/PlaceSync
  ${REPO_ROOT}/lib/WifiPolicy
  ${REPO_ROOT}/lib/MemProbe
)

target_compile_definitions(AutoSyncSaveTest PRIVATE BOARD_HAS_PSRAM)

target_link_libraries(AutoSyncSaveTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(AutoSyncSaveTest)

add_executable(AutoSyncBookTest
  AutoSyncBookTest.cpp
  ${REPO_ROOT}/src/sync/AutoSync.cpp
  ${REPO_ROOT}/lib/PlaceSync/PlaceSync.cpp
)

target_include_directories(AutoSyncBookTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/PlaceSync
  ${REPO_ROOT}/lib/WifiPolicy
  ${REPO_ROOT}/lib/MemProbe
)

target_compile_definitions(AutoSyncBookTest PRIVATE BOARD_HAS_PSRAM)

target_link_libraries(AutoSyncBookTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(AutoSyncBookTest)
