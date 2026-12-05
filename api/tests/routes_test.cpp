#include "routes.h"
#include "authorizer.h"
#include "common/json.h"
#include "reading_store.h"

#include <httplib.h>
#include <gtest/gtest.h>

#include <stdexcept>
#include <thread>

namespace {

class RunningApiServer {
public:
    RunningApiServer() {
        store_.bootstrap();
        store_.createUser({"disabled", "Disabled Admin", "DISABLED-CARD", 0, true, false});
        register_api_routes(server_, authorizer_);
        server_.Get("/api/v1/users/me/budget", [](const httplib::Request&, httplib::Response& response) {
            response.set_content(nlohmann::json{{"userId", auth::current_user(response).user_id}}.dump(),
                                 "application/json");
        });
        server_.Get("/api/v1/users", [](const httplib::Request&, httplib::Response& response) {
            response.set_content(auth::current_user(response).user_id, "text/plain");
        });
        port_ = server_.bind_to_any_port("127.0.0.1");
        if (port_ <= 0) {
            throw std::runtime_error("Unable to bind API test server");
        }
        thread_ = std::thread([this] { server_.listen_after_bind(); });
    }

    ~RunningApiServer() {
        server_.stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    int port() const {
        return port_;
    }

private:
    ReadingStore store_{":memory:"};
    auth::Authorizer authorizer_{store_};
    httplib::Server server_;
    int port_ = 0;
    std::thread thread_;
};

}  // namespace

TEST(ApiRoutes, ExposesHealthOpenApiAndSwaggerUi) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());

    const auto health = client.Get("/health");
    ASSERT_TRUE(health);
    EXPECT_EQ(501, health->status);
    EXPECT_EQ(R"({"error":"not_implemented"})", health->body);

    const auto openapi = client.Get("/openapi.json");
    ASSERT_TRUE(openapi);
    EXPECT_EQ(200, openapi->status);
    EXPECT_NE(std::string::npos, openapi->body.find("\"openapi\": \"3.0.3\""));
    EXPECT_NE(std::string::npos, openapi->body.find("\"/health\""));

    const auto docs = client.Get("/docs");
    ASSERT_TRUE(docs);
    EXPECT_EQ(200, docs->status);
    EXPECT_NE(std::string::npos, docs->body.find("swagger-ui-bundle.js"));
    EXPECT_NE(std::string::npos, docs->body.find("/openapi.json"));
}

TEST(ApiRoutes, RejectsMissingUnknownInactiveAndAmbiguousCards) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const auto missing = client.Get("/api/v1/users/me/budget");
    ASSERT_TRUE(missing);
    EXPECT_EQ(missing->status, 401);
    EXPECT_EQ(missing->body, R"({"error":"authentication_required"})");
    for (const auto& card : {"", "UNKNOWN-CARD", "DISABLED-CARD"}) {
        const auto result = client.Get("/api/v1/users/me/budget", httplib::Headers{{"X-Card-Identifier", card}});
        ASSERT_TRUE(result);
        EXPECT_EQ(result->status, 401);
        EXPECT_EQ(result->body.find(card[0] ? card : "X-Card-Identifier"), std::string::npos);
    }
    const auto duplicate = client.Get("/api/v1/users/me/budget",
                                     httplib::Headers{{"X-Card-Identifier", "DEMO-ADMIN-CARD"},
                                                      {"X-Card-Identifier", "DEMO-USER-CARD"}});
    ASSERT_TRUE(duplicate);
    EXPECT_EQ(duplicate->status, 401);
}

TEST(ApiRoutes, DerivesIdentityFromCardAndEnforcesAdminPermission) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers user{{"X-Card-Identifier", "DEMO-USER-CARD"}};
    const auto budget = client.Get("/api/v1/users/me/budget?userId=demo-admin", user);
    ASSERT_TRUE(budget);
    EXPECT_EQ(budget->status, 200);
    EXPECT_EQ(nlohmann::json::parse(budget->body).at("userId"), "demo-user");

    const auto forbidden = client.Get("/api/v1/users", user);
    ASSERT_TRUE(forbidden);
    EXPECT_EQ(forbidden->status, 403);
    EXPECT_EQ(forbidden->body, R"({"error":"permission_denied"})");

    const auto admin = client.Get("/api/v1/users", httplib::Headers{{"x-card-identifier", "DEMO-ADMIN-CARD"}});
    ASSERT_TRUE(admin);
    EXPECT_EQ(admin->status, 200);
    EXPECT_EQ(admin->body, "demo-admin");

    const auto unknown_path = client.Get("/api/v1/future-route", user);
    ASSERT_TRUE(unknown_path);
    EXPECT_EQ(unknown_path->status, 403);
    const auto wrong_method = client.Post("/api/v1/users/me/budget", user, "", "application/json");
    ASSERT_TRUE(wrong_method);
    EXPECT_EQ(wrong_method->status, 403);
}

TEST(ApiRoutes, RechecksPermissionsAndClearsIdentityWhenAuthorizationFails) {
    ReadingStore store(":memory:");
    store.bootstrap();
    auth::Authorizer authorizer(store);
    httplib::Request request;
    request.set_header("X-Card-Identifier", "DEMO-ADMIN-CARD");
    httplib::Response response;
    ASSERT_TRUE(authorizer.authorize(request, response, auth::Permission::Admin));
    EXPECT_EQ(auth::current_user(response).user_id, "demo-admin");

    auto user = *store.findUser("demo-admin");
    user.is_admin = false;
    ASSERT_TRUE(store.updateUser(user));
    EXPECT_FALSE(authorizer.authorize(request, response, auth::Permission::Admin));
    EXPECT_EQ(response.status, 403);
    EXPECT_THROW(auth::current_user(response), std::logic_error);

    user.is_active = false;
    ASSERT_TRUE(store.updateUser(user));
    EXPECT_FALSE(authorizer.authorize(request, response, auth::Permission::User));
    EXPECT_EQ(response.status, 401);
}
