add_library(server_api_routes
    routes/routes.cpp
)
target_include_directories(server_api_routes PUBLIC routes)
target_link_libraries(server_api_routes PUBLIC httplib::httplib common::model server_auth)

if(BUILD_TESTING)
    add_executable(server_api_tests tests/routes_test.cpp tests/json_contract_test.cpp)
    target_link_libraries(server_api_tests PRIVATE server_api_routes persistency GTest::gtest_main)
    gtest_discover_tests(server_api_tests)
endif()
