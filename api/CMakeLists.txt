add_library(server_api_routes
    routes/routes.cpp
    routes/device_routes.cpp
    routes/user_routes.cpp
    services/device_service.cpp
    services/status_ingest.cpp
    services/user_service.cpp
)
target_include_directories(server_api_routes PUBLIC routes services)
target_link_libraries(server_api_routes PUBLIC httplib::httplib common::model server_auth
                                        PRIVATE persistency spdlog::spdlog sqlite_static)

if(BUILD_TESTING)
    add_executable(server_api_tests tests/routes_test.cpp tests/json_contract_test.cpp tests/status_ingest_test.cpp)
    target_link_libraries(server_api_tests PRIVATE server_api_routes persistency sqlite_static GTest::gtest_main)
    gtest_discover_tests(server_api_tests)
endif()
