#pragma once

namespace httplib {
class Server;
}

class ReadingStore;

void register_device_routes(httplib::Server& server, ReadingStore& store);
