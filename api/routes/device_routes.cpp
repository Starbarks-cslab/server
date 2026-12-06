#include "device_routes.h"

#include "common/json.h"
#include "device_service.h"
#include "reading_store.h"

#include <httplib.h>
#include <spdlog/spdlog.h>
#include <sqlite3.h>

#include <optional>

namespace {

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
            errorResponse(response, 409, "device_conflict");
        } else if (error.code() == SQLITE_CONSTRAINT_FOREIGNKEY) {
            errorResponse(response, 409, "device_has_references");
        } else {
            spdlog::error("Device operation database failure (SQLite code {})", error.code());
            errorResponse(response, 500, "internal_error");
        }
    } catch (const std::runtime_error& error) {
        spdlog::error("Device operation failed: {}", error.what());
        errorResponse(response, 500, "internal_error");
    }
}

template <typename T>
void optionalResponse(httplib::Response& response, const std::optional<T>& result, const char* error) {
    if (result) jsonResponse(response, *result);
    else errorResponse(response, 404, error);
}

} // namespace

void register_device_routes(httplib::Server& server, ReadingStore& store) {
    const DeviceService service(store);

    server.Get("/api/v1/devices", [service](const httplib::Request&, httplib::Response& response) {
        handle(response, [&] {
            jsonResponse(response, service.list());
        });
    });

    server.Post("/api/v1/devices", [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::api::DeviceRequest>();
            jsonResponse(response, service.create(body), 201);
        });
    });

    server.Get("/api/v1/devices/:deviceId",
               [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            optionalResponse(response, service.get(request.path_params.at("deviceId")), "device_not_found");
        });
    });

    server.Put("/api/v1/devices/:deviceId",
               [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::api::UpdateDeviceRequest>();
            optionalResponse(response, service.update(request.path_params.at("deviceId"), body), "device_not_found");
        });
    });

    server.Delete("/api/v1/devices/:deviceId",
                  [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            if (service.remove(request.path_params.at("deviceId"))) response.status = 204;
            else errorResponse(response, 404, "device_not_found");
        });
    });

    server.Get("/api/v1/devices/:deviceId/warnings",
               [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            optionalResponse(response, service.warnings(request.path_params.at("deviceId")), "device_not_found");
        });
    });

    server.Get("/api/v1/devices/:deviceId/modules/:moduleId/thresholds",
               [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            optionalResponse(response,
                service.thresholds(request.path_params.at("deviceId"), request.path_params.at("moduleId")),
                "module_not_found");
        });
    });

    server.Put("/api/v1/devices/:deviceId/modules/:moduleId/thresholds",
               [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::api::ModuleThresholds>();
            optionalResponse(response,
                service.updateThresholds(request.path_params.at("deviceId"),
                                         request.path_params.at("moduleId"), body),
                "module_not_found");
        });
    });
}
