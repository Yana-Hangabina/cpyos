add_executable(JjwxcBookSweepTest
  JjwxcBookSweepTest.cpp
)

target_include_directories(JjwxcBookSweepTest PRIVATE
  ${REPO_ROOT}/src/jjwxc/app
)

target_link_libraries(JjwxcBookSweepTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(JjwxcBookSweepTest)
