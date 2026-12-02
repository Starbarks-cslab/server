add_library(server_config src/server_config.cpp)
target_include_directories(server_config PUBLIC include)

if(BUILD_TESTING)
    add_executable(server_config_tests
        tests/ini_reader_test.cpp
        tests/server_config_test.cpp
    )
    target_link_libraries(server_config_tests PRIVATE server_config GTest::gtest_main)
    gtest_discover_tests(server_config_tests)
endif()
