add_executable(SyncQuestionTurnsTest
  SyncQuestionTurnsTest.cpp
  ${REPO_ROOT}/lib/PlaceSync/PlaceSync.cpp
)

target_include_directories(SyncQuestionTurnsTest PRIVATE
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/PlaceSync
)

target_link_libraries(SyncQuestionTurnsTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(SyncQuestionTurnsTest)
