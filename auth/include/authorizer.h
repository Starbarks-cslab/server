#pragma once

#include <httplib.h>

#include <string>

class ReadingStore;

namespace auth {

enum class Permission { 
    User, 
    Admin 
};

struct Principal {
    std::string user_id;
    bool is_admin;
};

class Authorizer {
public:
    explicit Authorizer(ReadingStore& store);
    bool authorize(const httplib::Request& request, httplib::Response& response,
                   Permission permission) const;

private:
    ReadingStore& store_;
};

const Principal& current_user(const httplib::Response& response);

} // namespace auth
