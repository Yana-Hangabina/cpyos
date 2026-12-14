add_executable(PluginCatalogParseTest
  PluginCatalogParseTest.cpp
  ${REPO_ROOT}/src/plugins/PluginCatalogParse.cpp
)

target_include_directories(PluginCatalogParseTest PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${REPO_ROOT}/src
  ${REPO_ROOT}/src/plugins
)

target_compile_definitions(PluginCatalogParseTest PRIVATE
  CROSSPOINT_PLUGIN_RUNTIME=1
)

target_link_libraries(PluginCatalogParseTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(PluginCatalogParseTest)
