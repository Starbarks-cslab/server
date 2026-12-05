#pragma once

namespace httplib {
class Server;
}

class ReadingStore;

void register_user_routes(httplib::Server& server, ReadingStore& store);
