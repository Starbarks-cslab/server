#pragma once

#include <chrono>
#include <functional>
#include <string>

namespace httplib {
class Server;
}

class ReadingStore;

namespace auth {
class Authorizer;
}

void register_api_routes(httplib::Server& server, const auth::Authorizer& authorizer,
                         ReadingStore& store, std::chrono::steady_clock::time_point started_at,
                         std::function<void(const std::string&)> device_changed = {});
