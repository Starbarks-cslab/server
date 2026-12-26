#include "user_routes.h"

#include "authorizer.h"
#include "common/json.h"
#include "reading_store.h"
#include "user_service.h"

#include <httplib.h>
#include <spdlog/spdlog.h>
#include <sqlite3.h>

#include <algorithm>
#include <initializer_list>
#include <string_view>

namespace {

void validateFields(const nlohmann::json& body, std::initializer_list<std::string_view> allowed) {
    if (!body.is_object()) throw std::invalid_argument("Expected a JSON object");
    for (const auto& item : body.items()) {
        if (std::find(allowed.begin(), allowed.end(), item.key()) == allowed.end()) {
            throw std::invalid_argument("Unexpected user field");
        }
    }
}

CreateUserRequest parseCreateUser(const std::string& input) {
    const auto body = nlohmann::json::parse(input);
    validateFields(body, {"name", "cardIdentifier", "isAdmin"});
    CreateUserRequest request{body.at("name").get<std::string>(),
                              body.at("cardIdentifier").get<std::string>()};
    if (body.contains("isAdmin")) request.is_admin = body.at("isAdmin").get<bool>();
    return request;
}

UpdateUserRequest parseUpdateUser(const std::string& input) {
    const auto body = nlohmann::json::parse(input);
    validateFields(body, {"name", "cardIdentifier", "isAdmin", "isActive"});
    UpdateUserRequest request;
    if (body.contains("name")) request.name = body.at("name").get<std::string>();
    if (body.contains("cardIdentifier")) request.card_identifier = body.at("cardIdentifier").get<std::string>();
    if (body.contains("isAdmin")) request.is_admin = body.at("isAdmin").get<bool>();
    if (body.contains("isActive")) request.is_active = body.at("isActive").get<bool>();
    return request;
}

void errorResponse(httplib::Response& response, int status, const char* error) {
    response.status = status;
    response.set_content(nlohmann::json(common::api::ErrorResponse{error}).dump(), "application/json");
}

template <typename T>
void jsonResponse(httplib::Response& response, const T& value, int status = 200) {
    response.status = status;
    response.set_content(nlohmann::json(value).dump(), "application/json");
}

template <typename Handler>
void handle(httplib::Response& response, Handler&& handler) {
    try {
        handler();
    } catch (const nlohmann::json::exception&) {
        errorResponse(response, 400, "invalid_request");
    } catch (const std::invalid_argument&) {
        errorResponse(response, 400, "invalid_request");
    } catch (const PersistenceError& error) {
        if (error.code() == SQLITE_CONSTRAINT_UNIQUE || error.code() == SQLITE_CONSTRAINT_PRIMARYKEY) {
            errorResponse(response, 409, "user_conflict");
        } else if (error.code() == SQLITE_CONSTRAINT_FOREIGNKEY) {
            errorResponse(response, 409, "user_has_references");
        } else {
            spdlog::error("User operation database failure (SQLite code {})", error.code());
            errorResponse(response, 500, "internal_error");
        }
    } catch (const std::runtime_error& error) {
        spdlog::error("User operation failed: {}", error.what());
        errorResponse(response, 500, "internal_error");
    }
}

template <typename T>
void optionalResponse(httplib::Response& response, const std::optional<T>& result) {
    if (result) jsonResponse(response, *result);
    else errorResponse(response, 404, "user_not_found");
}

} // namespace

void register_user_routes(httplib::Server& server, ReadingStore& store) {
    const UserService service(store);

    server.Get("/api/v1/users/me", [service](const httplib::Request&, httplib::Response& response) {
        handle(response, [&] {
            response.set_header("Cache-Control", "no-store");
            optionalResponse(response, service.get(auth::current_user(response).user_id));
        });
    });
    server.Get("/api/v1/users/me/budget", [service](const httplib::Request&, httplib::Response& response) {
        handle(response, [&] { 
            optionalResponse(response, service.budget(auth::current_user(response).user_id)); 
        });
    });
    server.Get("/api/v1/users", [service](const httplib::Request&, httplib::Response& response) {
        handle(response, [&] { 
            jsonResponse(response, service.list()); 
        });
    });
    server.Post("/api/v1/users", [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            jsonResponse(response, service.create(parseCreateUser(request.body)), 201);
        });
    });
    server.Get("/api/v1/users/:userId", [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] { 
            optionalResponse(response, service.get(request.path_params.at("userId"))); 
        });
    });
    server.Put("/api/v1/users/:userId", [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            optionalResponse(response, service.update(request.path_params.at("userId"), parseUpdateUser(request.body)));
        });
    });
    server.Delete("/api/v1/users/:userId", [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            if (service.remove(request.path_params.at("userId"))) response.status = 204;
            else errorResponse(response, 404, "user_not_found");
        });
    });
    server.Put("/api/v1/users/:userId/budget", [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::api::SetBudgetRequest>();
            optionalResponse(response, service.setBudget(request.path_params.at("userId"), body.capsule_budget));
        });
    });
}
