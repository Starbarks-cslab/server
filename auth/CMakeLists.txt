add_library(server_auth STATIC src/authorizer.cpp)
target_include_directories(server_auth PUBLIC include)
target_link_libraries(server_auth PUBLIC httplib::httplib PRIVATE persistency common::model spdlog::spdlog)
