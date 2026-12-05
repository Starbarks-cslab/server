#pragma once

namespace httplib {
class Server;
}

namespace auth {
class Authorizer;
}

void register_api_routes(httplib::Server& server, const auth::Authorizer& authorizer);
