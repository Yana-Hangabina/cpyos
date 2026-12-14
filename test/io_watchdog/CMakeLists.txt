add_executable(IoWatchdogTest IoWatchdogTest.cpp)
target_include_directories(IoWatchdogTest PRIVATE ${REPO_ROOT}/lib/hal)
target_link_libraries(IoWatchdogTest PRIVATE crosspoint_test_common GTest::gtest_main)
gtest_discover_tests(IoWatchdogTest)