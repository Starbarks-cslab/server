find_package(PkgConfig REQUIRED)
pkg_check_modules(MOSQUITTO REQUIRED IMPORTED_TARGET libmosquitto)

add_library(mqtt_publishers
    src/mqtt_publisher.cpp
    src/status_publisher.cpp
    src/server_stats.cpp
    src/device_change_publisher.cpp
)
target_include_directories(mqtt_publishers PUBLIC include)
target_link_libraries(mqtt_publishers PUBLIC server_config common::model
    PRIVATE PkgConfig::MOSQUITTO persistency spdlog::spdlog)

if(BUILD_TESTING)
    add_executable(server_stats_tests tests/server_stats_test.cpp tests/device_change_publisher_test.cpp)
    target_link_libraries(server_stats_tests PRIVATE mqtt_publishers GTest::gtest_main)
    gtest_discover_tests(server_stats_tests)
endif()
