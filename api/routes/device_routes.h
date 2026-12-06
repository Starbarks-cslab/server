#pragma once

#include <functional>
#include <string>

namespace httplib {
class Server;
}

class ReadingStore;

void register_device_routes(httplib::Server& server, ReadingStore& store, std::function<void(const std::string&)> device_changed = {});
