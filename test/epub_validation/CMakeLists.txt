find_package(ZLIB REQUIRED)

add_executable(EpubValidationTest
  EpubValidationTest.cpp
  ConvertedBooksProvenanceTest.cpp
  ${REPO_ROOT}/src/plugins/EpubValidation.cpp
  ${REPO_ROOT}/src/plugins/ConvertedBooks.cpp
  ${REPO_ROOT}/lib/ZipFile/ZipFile.cpp
  ${REPO_ROOT}/lib/InflateReader/InflateReader.cpp
  ${REPO_ROOT}/lib/miniz/src/InflateStream.cpp
  ${REPO_ROOT}/lib/miniz/src/miniz_impl.c
  ${REPO_ROOT}/lib/uzlib/src/tinflate.c
  ${REPO_ROOT}/lib/Memory/BuildScratch.cpp
  ${REPO_ROOT}/lib/hal/HalMemory.cpp
)

target_include_directories(EpubValidationTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/plugins
  ${REPO_ROOT}/lib/ZipFile
  ${REPO_ROOT}/lib/InflateReader
  ${REPO_ROOT}/lib/uzlib/src
  ${REPO_ROOT}/lib/miniz/src
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/hal
)

target_compile_definitions(EpubValidationTest PRIVATE
  CROSSPOINT_PLUGIN_RUNTIME=1
  TEST_EPUBS_DIR="${REPO_ROOT}/test/epubs"
)

target_link_libraries(EpubValidationTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
  ZLIB::ZLIB
)

gtest_discover_tests(EpubValidationTest)