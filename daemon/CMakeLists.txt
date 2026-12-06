add_executable(auth_server
    src/main.cpp
)
target_include_directories(auth_server PRIVATE include)
target_link_libraries(auth_server PRIVATE server_config server_api_routes persistency mqtt_publishers spdlog::spdlog Threads::Threads)
target_compile_definitions(auth_server PRIVATE LOG_PATH="logs/auth_server.log")