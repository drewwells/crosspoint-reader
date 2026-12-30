# ArduinoJson 7.4.2 as pinned in platformio.ini, headers only.
FetchContent_Declare(arduinojson GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git GIT_TAG v7.4.2
                     SOURCE_SUBDIR no-build)
FetchContent_MakeAvailable(arduinojson)

set(SD_CARD_DIR ${REPO_ROOT}/freeink-sdk/libs/hardware/SDCardManager)

add_executable(StoreRecoveryTest
  StoreRecoveryTest.cpp
  ${REPO_ROOT}/lib/Serialization/CutRename.cpp
  ${REPO_ROOT}/src/ClippingStore.cpp
  ${REPO_ROOT}/lib/Serialization/PersistableStore.cpp
  ${REPO_ROOT}/src/util/BookCacheUtils.cpp
  ${REPO_ROOT}/src/util/BookMove.cpp
  ${REPO_ROOT}/src/util/BookOwner.cpp
  ${REPO_ROOT}/lib/KOReaderSync/KOReaderDocumentId.cpp
  ${REPO_ROOT}/src/util/BookmarkFile.cpp
  ${REPO_ROOT}/src/util/BookmarkUtil.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${SD_CARD_DIR}/src/SDCardManager.cpp
)
target_include_directories(StoreRecoveryTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${SD_CARD_DIR}/test/host/stubs
  ${SD_CARD_DIR}/include
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/KOReaderSync
  ${CMAKE_CURRENT_SOURCE_DIR}/../koreader_document_id/stubs
  ${REPO_ROOT}/src
  ${CMAKE_CURRENT_SOURCE_DIR}/../clipping_store/stubs
)
target_include_directories(StoreRecoveryTest SYSTEM PRIVATE ${arduinojson_SOURCE_DIR}/src)
target_compile_options(StoreRecoveryTest PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/stubs/JsonString.h)
target_link_libraries(StoreRecoveryTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(StoreRecoveryTest)
