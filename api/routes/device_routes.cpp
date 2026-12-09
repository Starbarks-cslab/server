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
    } catch (const std::domain_error& error) {
        errorResponse(response, 409, error.what());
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

void register_device_routes(httplib::Server& server, ReadingStore& store,
                            std::function<void(const std::string&)> device_changed) {
    const DeviceService service(store);
    const auto notify = [device_changed](const std::string& id) {
        if (device_changed) device_changed(id);
    };

    server.Get("/api/v1/flavors", [&store](const httplib::Request&, httplib::Response& response) {
        handle(response, [&] {
            jsonResponse(response, nlohmann::json{{"items", store.listFlavors()}});
        });
    });

    server.Post("/api/v1/flavors", [&store](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body);
            const auto id = body.at("flavorId").get<std::string>();
            const auto name = body.at("name").get<std::string>();
            if (id.empty() || name.empty() || id.find('\0') != std::string::npos ||
                name.find('\0') != std::string::npos) throw std::invalid_argument("Invalid flavor");
            common::Flavor flavor{id, name, true};
            store.createFlavor(flavor);
            jsonResponse(response, flavor, 201);
        });
    });

    server.Put("/api/v1/flavors/:flavorId", [&store](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body);
            const auto name = body.at("name").get<std::string>();
            if (name.empty() || name.find('\0') != std::string::npos) throw std::invalid_argument("Invalid flavor");
            common::Flavor flavor{request.path_params.at("flavorId"), name, body.at("isActive").get<bool>()};
            try {
                if (!store.updateFlavor(flavor)) return errorResponse(response, 404, "flavor_not_found");
            } catch (const std::invalid_argument&) {
                return errorResponse(response, 409, "flavor_has_stock_or_uncertain_inventory");
            }
            jsonResponse(response, flavor);
        });
    });

    server.Post("/api/v1/devices/:deviceId/modules",
                [&store, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body);
            const nlohmann::json fields{{"moduleId", body.at("moduleId")}, {"flavorId", body.at("flavorId")},
                {"lowStockThreshold", body.at("lowStockThreshold")}, {"unitWeight", body.at("unitWeight")},
                {"sensorTolerance", body.at("sensorTolerance")},
                {"verificationIntervalSeconds", body.at("verificationIntervalSeconds")},
                {"retryLimit", body.at("retryLimit")}};
            const auto module = fields.get<common::Module>();
            if (module.module_id.find('\0') != std::string::npos || module.capsule_id.find('\0') != std::string::npos)
                throw std::invalid_argument("Invalid module ID or flavor ID");
            const auto& device = request.path_params.at("deviceId");
            if (!store.createAttachedModule(device, module)) return errorResponse(response, 404, "device_not_found");
            notify(device);
            jsonResponse(response, module, 201);
        });
    });

    server.Put("/api/v1/devices/:deviceId/modules/:moduleId/flavor",
               [&store, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto flavor = nlohmann::json::parse(request.body).at("flavorId").get<std::string>();
            if (flavor.empty() || flavor.find('\0') != std::string::npos) throw std::invalid_argument("Invalid flavor");
            const auto& device = request.path_params.at("deviceId");
            const auto result = store.assignModuleFlavor(device, request.path_params.at("moduleId"), flavor);
            if (result) notify(device);
            optionalResponse(response, result, "module_not_found");
        });
    });

    server.Get("/api/v1/realtime/devices/:deviceId/status",
               [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto snapshot = service.realtimeSnapshot(request.path_params.at("deviceId"));
            if (snapshot) response.set_header("Cache-Control", "no-store");
            optionalResponse(response, snapshot, "device_not_found");
        });
    });

    server.Post("/api/v1/realtime/devices/:deviceId/status",
                [service, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::MainStatus>();
            const auto result = service.reportMainStatus(request.path_params.at("deviceId"), body);
            if (result && result->result == "applied") notify(body.device_id);
            optionalResponse(response, result, "device_not_found");
        });
    });

    server.Post("/api/v1/realtime/devices/:deviceId/modules/:moduleId/status",
                [service, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::ModuleStatus>();
            const auto result = service.reportModuleStatus(request.path_params.at("deviceId"),
                                                           request.path_params.at("moduleId"), body);
            if (result.result == "applied") notify(body.device_id);
            jsonResponse(response, result);
        });
    });

    server.Post("/api/v1/realtime/devices/:deviceId/events",
                [service, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::DeviceEvent>();
            const auto result = service.reportEvent(request.path_params.at("deviceId"), body);
            if (result.result == "applied") notify(body.device_id);
            jsonResponse(response, result);
        });
    });

    server.Get("/api/v1/devices", [service](const httplib::Request&, httplib::Response& response) {
        handle(response, [&] {
            jsonResponse(response, service.list());
        });
    });

    server.Post("/api/v1/devices", [service, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::api::DeviceRequest>();
            const auto result = service.create(body);
            notify(result.device_id);
            jsonResponse(response, result, 201);
        });
    });

    server.Get("/api/v1/devices/:deviceId",
               [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            optionalResponse(response, service.get(request.path_params.at("deviceId")), "device_not_found");
        });
    });

    server.Put("/api/v1/devices/:deviceId",
               [service, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::api::UpdateDeviceRequest>();
            const auto result = service.update(request.path_params.at("deviceId"), body);
            if (result) notify(request.path_params.at("deviceId"));
            optionalResponse(response, result, "device_not_found");
        });
    });

    server.Delete("/api/v1/devices/:deviceId",
                  [service, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            if (service.remove(request.path_params.at("deviceId"))) {
                notify(request.path_params.at("deviceId"));
                response.status = 204;
            }
            else errorResponse(response, 404, "device_not_found");
        });
    });

    server.Get("/api/v1/devices/:deviceId/warnings",
               [service](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            optionalResponse(response, service.warnings(request.path_params.at("deviceId")), "device_not_found");
        });
    });

    server.Get("/api/v1/devices/:deviceId/events",
               [&store](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto& id = request.path_params.at("deviceId");
            if (!store.findDevice(id)) return errorResponse(response, 404, "device_not_found");
            auto items = nlohmann::json::array();
            for (const auto& event : store.listEvents(id)) {
                nlohmann::json item = event;
                if (event.user_id) item["userId"] = *event.user_id;
                items.push_back(std::move(item));
            }
            response.set_header("Cache-Control", "no-store");
            jsonResponse(response, nlohmann::json{{"items", std::move(items)}});
        });
    });

    server.Get("/api/v1/devices/:deviceId/warning-history",
               [&store](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto& id = request.path_params.at("deviceId");
            if (!store.findDevice(id)) return errorResponse(response, 404, "device_not_found");
            auto items = nlohmann::json::array();
            for (const auto& transition : store.listWarningTransitions(id)) {
                nlohmann::json item{{"id", transition.id}, {"warningId", transition.warning_id},
                    {"deviceId", transition.device_id}, {"type", transition.type},
                    {"status", transition.status}, {"message", transition.message},
                    {"timestamp", transition.timestamp}};
                if (transition.module_id) item["moduleId"] = *transition.module_id;
                items.push_back(std::move(item));
            }
            response.set_header("Cache-Control", "no-store");
            jsonResponse(response, nlohmann::json{{"items", std::move(items)}});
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
               [service, notify](const httplib::Request& request, httplib::Response& response) {
        handle(response, [&] {
            const auto body = nlohmann::json::parse(request.body).get<common::api::ModuleThresholds>();
            const auto result = service.updateThresholds(request.path_params.at("deviceId"),
                                                          request.path_params.at("moduleId"), body);
            if (result) notify(request.path_params.at("deviceId"));
            optionalResponse(response, result, "module_not_found");
        });
    });
}
