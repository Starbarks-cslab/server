#include "routes.h"
#include "authorizer.h"
#include "device_routes.h"
#include "reading_store.h"
#include "user_routes.h"

#include "common/json.h"
#include <httplib.h>
#include <spdlog/spdlog.h>

#include <optional>
#include <string>
#include <string_view>

namespace {

std::optional<std::string> machineDeviceId(const httplib::Request& request) {
    if (request.method != "GET" && request.method != "POST") return std::nullopt;
    constexpr std::string_view prefix = "/api/v1/realtime/devices/";
    if (!request.path.starts_with(prefix)) return std::nullopt;

    const auto device_end = request.path.find('/', prefix.size());
    if (device_end == std::string::npos || device_end == prefix.size()) return std::nullopt;
    const auto endpoint = request.path.substr(device_end);
    if (endpoint == "/status" || (request.method == "POST" && endpoint == "/events")) {
        return request.path.substr(prefix.size(), device_end - prefix.size());
    }
    if (request.method == "POST" && endpoint.starts_with("/modules/")) {
        const auto module_start = device_end + std::string_view("/modules/").size();
        const auto module_end = request.path.find('/', module_start);
        if (module_end != std::string::npos && module_end > module_start &&
            request.path.substr(module_end) == "/status") {
            return request.path.substr(prefix.size(), device_end - prefix.size());
        }
    }
    return std::nullopt;
}

constexpr char kOpenApiDocument[] = R"json({
  "openapi": "3.0.3",
  "info": {
    "title": "Smart Coffee Capsules Dispenser API",
    "version": "1.0.0"
  },
  "servers": [
    { "url": "/" }
  ],
  "tags": [
    { "name": "System", "description": "Health and service readiness." },
    { "name": "Users", "description": "User records, authentication identity, and capsule budgets." },
    { "name": "Devices", "description": "Device records, warnings, and module configuration." },
    { "name": "Realtime", "description": "REST transport for device observations and immutable operation outcomes" },
    { "name": "Machines", "description": "Machine endpoints authenticated with a per-device key" }
  ],
  "components": {
    "securitySchemes": {
      "CardIdentifier": {
        "type": "apiKey",
        "in": "header",
        "name": "X-Card-Identifier",
        "description": "Prototype card identifier authentication. Requires HTTPS; possession of an identifier permits impersonation."
      },
      "DeviceKey": {
        "type": "apiKey",
        "in": "header",
        "name": "X-Device-Key",
        "description": "Per-device key configured by an administrator. Requires HTTPS."
      }
    },
    "schemas": {
      "RealtimeResult": {
        "type": "object",
        "required": ["result"],
        "properties": { "result": { "type": "string", "enum": ["applied", "stale", "duplicate"] } }
      },
      "MainStatus": {
        "type": "object", "additionalProperties": false,
        "required": ["dispenserId", "timestamp", "connection", "fault"],
        "properties": {
          "dispenserId": { "type": "string" },
          "timestamp": { "type": "string", "format": "date-time" },
          "connection": { "type": "string", "enum": ["primary", "fallback", "offline"] },
          "fault": { "type": "string", "minLength": 1, "description": "none or a main fault code" }
        }
      },
      "ModuleStatus": {
        "type": "object", "additionalProperties": false,
        "required": ["dispenserId", "moduleId", "timestamp", "flavorId", "weightGrams", "state"],
        "properties": {
          "dispenserId": { "type": "string" }, "moduleId": { "type": "string" },
          "timestamp": { "type": "string", "format": "date-time" },
          "flavorId": { "type": "string" },
          "weightGrams": { "type": "number", "minimum": 0 },
          "state": { "type": "string", "enum": ["idle", "dispensing", "fault"] },
          "fault": { "type": "string", "description": "Required only when state is fault" }
        }
      },
      "OperationEvent": {
        "type": "object", "additionalProperties": false,
        "required": ["eventId", "dispenserId", "moduleId", "timestamp", "kind", "flavorId", "quantity"],
        "properties": {
          "eventId": { "type": "string", "description": "Immutable deduplication ID; reuse unchanged on retry" },
          "dispenserId": { "type": "string" }, "moduleId": { "type": "string" },
          "timestamp": { "type": "string", "format": "date-time" },
          "kind": { "type": "string", "enum": ["dispenseSucceeded", "dispenseFailed", "refillConfirmed", "faultRaised", "faultCleared"] },
          "cardIdentifier": { "type": "string", "description": "Required for dispense outcomes only" },
          "flavorId": { "type": "string" },
          "quantity": { "type": "integer", "minimum": 0, "description": "1 for success, positive refill count, otherwise 0" },
          "fault": { "type": "string" }
        }
      },
      "StoredEvent": {
        "type": "object",
        "required": ["eventId", "dispenserId", "moduleId", "timestamp", "kind", "flavorId", "quantity"],
        "properties": {
          "eventId": { "type": "string" }, "dispenserId": { "type": "string" },
          "moduleId": { "type": "string" }, "timestamp": { "type": "string", "format": "date-time" },
          "kind": { "type": "string" }, "flavorId": { "type": "string" },
          "quantity": { "type": "integer" }, "fault": { "type": "string" },
          "userId": { "type": "string", "description": "Resolved user, for dispense outcomes only." }
        }
      },
      "WarningTransition": {
        "type": "object",
        "required": ["id", "warningId", "deviceId", "type", "status", "message", "timestamp"],
        "properties": {
          "id": { "type": "integer" }, "warningId": { "type": "string" }, "deviceId": { "type": "string" },
          "moduleId": { "type": "string" }, "type": { "type": "string" },
          "status": { "type": "string", "enum": ["active", "resolved"] },
          "message": { "type": "string" }, "timestamp": { "type": "string", "format": "date-time" }
        }
      },
      "RealtimeSnapshot": {
        "type": "object", "required": ["device", "modules"],
        "properties": {
          "device": {
            "allOf": [{ "$ref": "#/components/schemas/Device" }, {
              "type": "object",
              "properties": {
                "connection": { "type": "string" }, "fault": { "type": "string" },
                "lastStatus": { "type": "string", "format": "date-time" },
                "serviceState": { "type": "string", "enum": ["enabled", "disabled"] }
              }
            }]
          },
          "modules": { "type": "array", "items": {
            "type": "object",
            "required": ["moduleId", "flavorId", "unitWeight", "sensorTolerance", "lowStockThreshold", "verificationIntervalSeconds", "retryLimit", "stockState", "state"],
            "properties": {
              "moduleId": { "type": "string" }, "flavorId": { "type": "string" },
              "unitWeight": { "type": "number" }, "sensorTolerance": { "type": "number" },
              "lowStockThreshold": { "type": "integer" }, "verificationIntervalSeconds": { "type": "integer" },
              "retryLimit": { "type": "integer" }, "stockState": { "type": "string" },
              "state": { "type": "string" }, "fault": { "type": "string" },
              "weightGrams": { "type": "number" },
              "weightObservedAt": { "type": "string", "format": "date-time" },
              "lastStatus": { "type": "string", "format": "date-time" }
            }
          }}
        }
      },
      "Health": {
        "type": "object",
        "required": ["up", "ready", "uptime_seconds", "checks"],
        "properties": {
          "up": { "type": "boolean", "description": "The server is responding." },
          "ready": { "type": "boolean", "description": "The database read succeeded." },
          "uptime_seconds": { "type": "integer", "format": "int64", "minimum": 0, "description": "Whole seconds since process startup." },
          "checks": {
            "type": "object",
            "required": ["database"],
            "properties": {
              "database": { "type": "string", "enum": ["up", "down"] }
            }
          }
        }
      },
      "User": {
        "type": "object",
        "required": ["userId", "name", "cardIdentifier", "capsuleBudget", "isAdmin", "isActive"],
        "properties": {
          "userId": { "type": "string" },
          "name": { "type": "string" },
          "cardIdentifier": { "type": "string" },
          "capsuleBudget": { "type": "integer", "format": "int64", "minimum": 0 },
          "isAdmin": { "type": "boolean" },
          "isActive": { "type": "boolean" }
        }
      },
      "Device": {
        "type": "object",
        "required": ["deviceId", "name"],
        "properties": {
          "deviceId": { "type": "string", "minLength": 1 },
          "name": { "type": "string", "minLength": 1 }
        }
      },
      "DeviceRequest": {
        "type": "object",
        "additionalProperties": false,
        "required": ["deviceId", "name", "deviceKey"],
        "properties": {
          "deviceId": { "type": "string", "minLength": 1 },
          "name": { "type": "string", "minLength": 1 },
          "deviceKey": {
            "type": "string", "minLength": 32, "maxLength": 256, "writeOnly": true,
            "description": "Admin-supplied machine key. Save it for the device; only a salted hash is stored."
          }
        }
      },
      "UpdateDeviceRequest": {
        "type": "object",
        "additionalProperties": false,
        "required": ["name"],
        "properties": {
          "name": { "type": "string", "minLength": 1 },
          "deviceKey": {
            "type": "string", "minLength": 32, "maxLength": 256, "writeOnly": true,
            "description": "Optional machine key rotation; save the new key for the device."
          }
        }
      },
      "ModuleThresholds": {
        "type": "object",
        "required": ["lowStockThreshold", "sensorTolerance", "verificationIntervalSeconds"],
        "properties": {
          "lowStockThreshold": { "type": "integer", "format": "int64", "minimum": 0 },
          "sensorTolerance": { "type": "number", "minimum": 0 },
          "verificationIntervalSeconds": { "type": "integer", "format": "int64", "minimum": 1 }
        }
      },
      "Warning": {
        "type": "object",
        "required": ["type", "status", "message"],
        "properties": {
          "type": { "type": "string" },
          "status": { "type": "string", "enum": ["ACTIVE", "RESOLVED"] },
          "message": { "type": "string" }
        }
      },
      "CreateUserRequest": {
        "type": "object",
        "additionalProperties": false,
        "required": ["name", "cardIdentifier"],
        "properties": {
          "name": { "type": "string", "minLength": 1 },
          "cardIdentifier": { "type": "string", "minLength": 1, "description": "Must not contain control characters." },
          "isAdmin": { "type": "boolean", "default": false }
        }
      },
      "UpdateUserRequest": {
        "type": "object",
        "additionalProperties": false,
        "minProperties": 1,
        "properties": {
          "name": { "type": "string", "minLength": 1 },
          "cardIdentifier": { "type": "string", "minLength": 1, "description": "Must not contain control characters." },
          "isAdmin": { "type": "boolean" },
          "isActive": { "type": "boolean" }
        }
      },
      "SetBudgetRequest": {
        "type": "object",
        "additionalProperties": false,
        "required": ["capsuleBudget"],
        "properties": { "capsuleBudget": { "type": "integer", "format": "int64", "minimum": 0 } }
      },
      "Budget": {
        "type": "object",
        "required": ["remainingCapsules"],
        "properties": { "remainingCapsules": { "type": "integer", "format": "int64", "minimum": 0 } }
      },
      "UserBudget": {
        "type": "object",
        "required": ["userId", "remainingCapsules"],
        "properties": {
          "userId": { "type": "string" },
          "remainingCapsules": { "type": "integer", "format": "int64", "minimum": 0 }
        }
      },
      "Error": {
        "type": "object",
        "required": ["error"],
        "properties": { "error": { "type": "string" } }
      }
    },
    "parameters": {
      "UserId": { "name": "userId", "in": "path", "required": true, "schema": { "type": "string" } },
      "DeviceId": { "name": "deviceId", "in": "path", "required": true, "schema": { "type": "string" } },
      "ModuleId": { "name": "moduleId", "in": "path", "required": true, "schema": { "type": "string" } }
    },
    "requestBodies": {
      "CreateUser": {
        "required": true,
        "content": { "application/json": { "schema": { "$ref": "#/components/schemas/CreateUserRequest" } } }
      },
      "UpdateUser": {
        "required": true,
        "content": { "application/json": { "schema": { "$ref": "#/components/schemas/UpdateUserRequest" } } }
      },
      "SetBudget": {
        "required": true,
        "content": { "application/json": { "schema": { "$ref": "#/components/schemas/SetBudgetRequest" } } }
      }
    },
    "responses": {
      "BadRequest": { "description": "The request is invalid or violates a resource constraint.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Error" } } } },
      "Unauthorized": { "description": "Authentication required or invalid card/device key.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Error" } } } },
      "Forbidden": { "description": "The caller lacks the required permission.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Error" } } } },
      "NotFound": { "description": "Requested resource not found.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Error" } } } },
      "Conflict": { "description": "The resource conflicts with existing data or references.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Error" } } } },
      "InternalError": { "description": "Internal server error.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Error" } } } }
    }
  },
  "paths": {
    "/api/v1/realtime/devices/{deviceId}/status": {
      "parameters": [{ "$ref": "#/components/parameters/DeviceId" }],
      "get": {
        "summary": "Read device state and module configuration", "tags": ["Realtime", "Machines"],
        "security": [{ "DeviceKey": [] }, { "CardIdentifier": [] }],
        "responses": {
          "200": { "description": "Latest persisted observations; stock is derived from module weight, not stored as a counter.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/RealtimeSnapshot" } } } },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      },
      "post": {
        "summary": "Publish main controller status", "tags": ["Realtime", "Machines"],
        "description": "Requires a registered device and matching dispenserId. Only strictly newer observations are applied. A main fault disables service; none enables it.",
        "security": [{ "DeviceKey": [] }],
        "requestBody": { "required": true, "content": { "application/json": { "schema": { "$ref": "#/components/schemas/MainStatus" } } } },
        "responses": {
          "200": { "description": "Applied or stale observation.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/RealtimeResult" } } } },
          "400": { "$ref": "#/components/responses/BadRequest" },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/realtime/devices/{deviceId}/modules/{moduleId}/status": {
      "parameters": [{ "$ref": "#/components/parameters/DeviceId" }, { "$ref": "#/components/parameters/ModuleId" }],
      "post": {
        "summary": "Publish module weight and health", "tags": ["Realtime", "Machines"],
        "description": "IDs and flavor must match a registered attachment. Stock is floor(max(0, weightGrams - sensorTolerance) / unitWeight). Only observations newer than previous weights and operation events are applied; low-stock warnings are reconciled.",
        "security": [{ "DeviceKey": [] }],
        "requestBody": { "required": true, "content": { "application/json": { "schema": { "$ref": "#/components/schemas/ModuleStatus" } } } },
        "responses": {
          "200": { "description": "Applied or stale observation.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/RealtimeResult" } } } },
          "400": { "$ref": "#/components/responses/BadRequest" },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/realtime/devices/{deviceId}/events": {
      "parameters": [{ "$ref": "#/components/parameters/DeviceId" }],
      "post": {
        "summary": "Report a confirmed machine operation", "tags": ["Realtime", "Machines"],
        "description": "The server does not authorize or command dispensing. Successful outcomes decrement the resolved user's budget once; failures never charge. Refill events never increment measured stock. Retries with identical event IDs/data are deduplicated; changed data is rejected. Publish a newer weight observation after the event.",
        "security": [{ "DeviceKey": [] }],
        "requestBody": { "required": true, "content": { "application/json": { "schema": { "$ref": "#/components/schemas/OperationEvent" } } } },
        "responses": {
          "200": { "description": "Applied or duplicate event.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/RealtimeResult" } } } },
          "400": { "$ref": "#/components/responses/BadRequest" },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/devices/{deviceId}/events": {
      "parameters": [{ "$ref": "#/components/parameters/DeviceId" }],
      "get": {
        "summary": "List stored device events (admin)", "tags": ["Devices"],
        "security": [{ "CardIdentifier": [] }],
        "responses": {
          "200": { "description": "Stored events without card identifiers.", "content": { "application/json": {
            "schema": { "type": "object", "required": ["items"], "properties": {
              "items": { "type": "array", "items": { "$ref": "#/components/schemas/StoredEvent" } }
            } }
          } } },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/devices/{deviceId}/warning-history": {
      "parameters": [{ "$ref": "#/components/parameters/DeviceId" }],
      "get": {
        "summary": "List recorded warning transitions (admin)", "tags": ["Devices"],
        "description": "Transitions are recorded from the installation of this feature; earlier changes cannot be reconstructed.",
        "security": [{ "CardIdentifier": [] }],
        "responses": {
          "200": { "description": "Recorded transitions.", "content": { "application/json": {
            "schema": { "type": "object", "required": ["items"], "properties": {
              "items": { "type": "array", "items": { "$ref": "#/components/schemas/WarningTransition" } }
            } }
          } } },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/health": {
      "get": {
        "summary": "Check API health",
        "tags": ["System"],
        "description": "Reports process uptime and readiness based on a lightweight read from the users table. This does not verify writes or database integrity.",
        "responses": {
          "200": {
            "description": "Server is ready.",
            "content": {
              "application/json": {
                "schema": { "$ref": "#/components/schemas/Health" },
                "example": { "up": true, "ready": true, "uptime_seconds": 42, "checks": { "database": "up" } }
              }
            }
          },
          "503": {
            "description": "Server is running but the database readiness check failed.",
            "content": {
              "application/json": {
                "schema": { "$ref": "#/components/schemas/Health" },
                "example": { "up": true, "ready": false, "uptime_seconds": 42, "checks": { "database": "down" } }
              }
            }
          }
        }
      }
    },
    "/api/v1/users": {
      "get": {
        "summary": "List users (admin)",
        "tags": ["Users"],
        "security": [{ "CardIdentifier": [] }],
        "responses": {
          "200": { "description": "Users returned.", "content": { "application/json": { "schema": { "type": "object", "required": ["items"], "properties": { "items": { "type": "array", "items": { "$ref": "#/components/schemas/User" } } } } } } },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      },
      "post": {
        "summary": "Create a user (admin)",
        "tags": ["Users"],
        "description": "Creates an active user with a generated UUID and zero budget. The admin role defaults to false.",
        "security": [{ "CardIdentifier": [] }],
        "requestBody": { "$ref": "#/components/requestBodies/CreateUser" },
        "responses": {
          "201": { "description": "User created.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/User" } } } },
          "400": { "$ref": "#/components/responses/BadRequest" },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "409": { "$ref": "#/components/responses/Conflict" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/users/{userId}": {
      "parameters": [{ "$ref": "#/components/parameters/UserId" }],
      "get": {
        "summary": "Retrieve a user (admin)",
        "tags": ["Users"],
        "security": [{ "CardIdentifier": [] }],
        "responses": {
          "200": { "description": "User returned.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/User" } } } },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      },
      "put": {
        "summary": "Update user details (admin)",
        "tags": ["Users"],
        "description": "Updates the supplied fields only. An administrator may demote or deactivate the last active administrator.",
        "security": [{ "CardIdentifier": [] }],
        "requestBody": { "$ref": "#/components/requestBodies/UpdateUser" },
        "responses": {
          "200": { "description": "User updated.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/User" } } } },
          "400": { "$ref": "#/components/responses/BadRequest" },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "409": { "$ref": "#/components/responses/Conflict" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      },
      "delete": {
        "summary": "Delete a user (admin)",
        "tags": ["Users"],
        "description": "Deletion is rejected if the user has referenced history.",
        "security": [{ "CardIdentifier": [] }],
        "responses": {
          "204": { "description": "User deleted." },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "409": { "$ref": "#/components/responses/Conflict" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/users/me": {
      "get": {
        "summary": "Read the authenticated user's profile",
        "tags": ["Users"],
        "description": "Identity is derived from the badge, never from a query parameter.",
        "security": [{ "CardIdentifier": [] }],
        "responses": {
          "200": { "description": "Own profile.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/User" } } } },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/users/me/budget": {
      "get": {
        "summary": "Read the authenticated user's budget",
        "tags": ["Users"],
        "security": [{ "CardIdentifier": [] }],
        "responses": {
          "200": { "description": "Remaining budget.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Budget" } } } },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/users/{userId}/budget": {
      "parameters": [{ "$ref": "#/components/parameters/UserId" }],
      "put": {
        "summary": "Set a user's budget (admin)",
        "tags": ["Users"],
        "description": "Update the user's remaining capsule budget.",
        "security": [{ "CardIdentifier": [] }],
        "requestBody": { "$ref": "#/components/requestBodies/SetBudget" },
        "responses": {
          "200": { "description": "Budget updated.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/UserBudget" } } } },
          "400": { "$ref": "#/components/responses/BadRequest" },
          "401": { "$ref": "#/components/responses/Unauthorized" },
          "403": { "$ref": "#/components/responses/Forbidden" },
          "404": { "$ref": "#/components/responses/NotFound" },
          "500": { "$ref": "#/components/responses/InternalError" }
        }
      }
    },
    "/api/v1/flavors": {
      "get": {
        "summary": "List flavors", "tags": ["Devices"],
        "responses": { "200": { "description": "Flavors returned." } }
      },
      "post": {
        "summary": "Create a flavor (admin)", "tags": ["Devices"], "security": [{ "CardIdentifier": [] }],
        "requestBody": { "required": true, "content": { "application/json": { "schema": { "type": "object", "required": ["flavorId", "name"], "properties": { "flavorId": { "type": "string" }, "name": { "type": "string" } } } } } },
        "responses": { "201": { "description": "Flavor created." }, "400": { "$ref": "#/components/responses/BadRequest" }, "409": { "$ref": "#/components/responses/Conflict" } }
      }
    },
    "/api/v1/flavors/{flavorId}": {
      "parameters": [{ "name": "flavorId", "in": "path", "required": true, "schema": { "type": "string" } }],
      "put": {
        "summary": "Update a flavor (admin)", "description": "A flavor cannot be deactivated while assigned modules have stock or uncertain inventory.", "tags": ["Devices"], "security": [{ "CardIdentifier": [] }],
        "requestBody": { "required": true, "content": { "application/json": { "schema": { "type": "object", "required": ["name", "isActive"], "properties": { "name": { "type": "string" }, "isActive": { "type": "boolean" } } } } } },
        "responses": { "200": { "description": "Flavor updated." }, "400": { "$ref": "#/components/responses/BadRequest" }, "404": { "$ref": "#/components/responses/NotFound" }, "409": { "$ref": "#/components/responses/Conflict" } }
      }
    },
    "/api/v1/devices/{deviceId}/modules": {
      "parameters": [{ "$ref": "#/components/parameters/DeviceId" }],
      "post": {
        "summary": "Create and attach a module (admin)", "description": "Module IDs are globally unique and the flavor must be active.", "tags": ["Devices"], "security": [{ "CardIdentifier": [] }],
        "requestBody": { "required": true, "content": { "application/json": { "schema": { "type": "object", "required": ["moduleId", "flavorId", "unitWeight", "lowStockThreshold", "sensorTolerance", "verificationIntervalSeconds", "retryLimit"], "properties": {
          "moduleId": { "type": "string" }, "flavorId": { "type": "string" }, "unitWeight": { "type": "number", "exclusiveMinimum": true, "minimum": 0 },
          "lowStockThreshold": { "type": "integer", "minimum": 0 }, "sensorTolerance": { "type": "number", "minimum": 0 },
          "verificationIntervalSeconds": { "type": "integer", "minimum": 1 }, "retryLimit": { "type": "integer", "minimum": 0 }
        } } } } },
        "responses": { "201": { "description": "Module created." }, "400": { "$ref": "#/components/responses/BadRequest" }, "404": { "$ref": "#/components/responses/NotFound" }, "409": { "$ref": "#/components/responses/Conflict" } }
      }
    },
    "/api/v1/devices/{deviceId}/modules/{moduleId}/flavor": {
      "parameters": [{ "$ref": "#/components/parameters/DeviceId" }, { "$ref": "#/components/parameters/ModuleId" }],
      "put": {
        "summary": "Assign a flavor (admin)", "description": "Changing flavor marks stock uncertain until a newer observation.", "tags": ["Devices"], "security": [{ "CardIdentifier": [] }],
        "requestBody": { "required": true, "content": { "application/json": { "schema": { "type": "object", "required": ["flavorId"], "properties": { "flavorId": { "type": "string" } } } } } },
        "responses": { "200": { "description": "Module returned." }, "400": { "$ref": "#/components/responses/BadRequest" }, "404": { "$ref": "#/components/responses/NotFound" }, "409": { "$ref": "#/components/responses/Conflict" } }
      }
    },
    "/api/v1/devices": {
        "get": {
          "summary": "List devices (admin)",
          "tags": ["Devices"],
          "security": [{ "CardIdentifier": [] }],
          "responses": {
            "200": { "description": "Devices returned.", "content": { "application/json": { "schema": { "type": "object", "required": ["items"], "properties": { "items": { "type": "array", "items": { "$ref": "#/components/schemas/Device" } } } } } } },
            "401": { "$ref": "#/components/responses/Unauthorized" },
            "403": { "$ref": "#/components/responses/Forbidden" },
            "500": { "$ref": "#/components/responses/InternalError" }
          }
        },
        "post": {
          "summary": "Register a device and machine key (admin)",
          "description": "The response never returns the key. Store the supplied deviceKey in the machine configuration.",
          "tags": ["Devices"],
          "security": [{ "CardIdentifier": [] }],
          "requestBody": { "required": true, "content": { "application/json": { "schema": { "$ref": "#/components/schemas/DeviceRequest" } } } },
          "responses": {
            "201": { "description": "Device created.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Device" } } } },
            "400": { "$ref": "#/components/responses/BadRequest" },
            "401": { "$ref": "#/components/responses/Unauthorized" },
            "403": { "$ref": "#/components/responses/Forbidden" },
            "409": { "$ref": "#/components/responses/Conflict" },
            "500": { "$ref": "#/components/responses/InternalError" }
          }
        }
      },
      "/api/v1/devices/{deviceId}": {
        "parameters": [{ "$ref": "#/components/parameters/DeviceId" }],
        "get": {
          "summary": "Retrieve a device (admin)",
          "tags": ["Devices"],
          "security": [{ "CardIdentifier": [] }],
          "responses": {
            "200": { "description": "Device returned.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Device" } } } },
            "401": { "$ref": "#/components/responses/Unauthorized" },
            "403": { "$ref": "#/components/responses/Forbidden" },
            "404": { "$ref": "#/components/responses/NotFound" },
            "500": { "$ref": "#/components/responses/InternalError" }
          }
        },
        "put": {
          "summary": "Update a device name or rotate its machine key (admin)",
          "tags": ["Devices"],
          "security": [{ "CardIdentifier": [] }],
          "requestBody": { "required": true, "content": { "application/json": { "schema": { "$ref": "#/components/schemas/UpdateDeviceRequest" } } } },
          "responses": {
            "200": { "description": "Device updated.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/Device" } } } },
            "400": { "$ref": "#/components/responses/BadRequest" },
            "401": { "$ref": "#/components/responses/Unauthorized" },
            "403": { "$ref": "#/components/responses/Forbidden" },
            "404": { "$ref": "#/components/responses/NotFound" },
            "500": { "$ref": "#/components/responses/InternalError" }
          }
        },
        "delete": {
          "summary": "Delete a device (admin)",
          "tags": ["Devices"],
          "security": [{ "CardIdentifier": [] }],
          "responses": {
            "204": { "description": "Device deleted." },
            "401": { "$ref": "#/components/responses/Unauthorized" },
            "403": { "$ref": "#/components/responses/Forbidden" },
            "404": { "$ref": "#/components/responses/NotFound" },
            "409": { "$ref": "#/components/responses/Conflict" },
            "500": { "$ref": "#/components/responses/InternalError" }
          }
        }
      },
      "/api/v1/devices/{deviceId}/warnings": {
        "parameters": [{ "$ref": "#/components/parameters/DeviceId" }],
        "get": {
          "summary": "List device warnings",
          "tags": ["Devices"],
          "description": "Available to authenticated users.",
          "security": [{ "CardIdentifier": [] }],
          "responses": {
            "200": { "description": "Warnings returned.", "content": { "application/json": { "schema": { "type": "object", "required": ["items"], "properties": { "items": { "type": "array", "items": { "$ref": "#/components/schemas/Warning" } } } } } } },
            "401": { "$ref": "#/components/responses/Unauthorized" },
            "403": { "$ref": "#/components/responses/Forbidden" },
            "404": { "$ref": "#/components/responses/NotFound" },
            "500": { "$ref": "#/components/responses/InternalError" }
          }
        }
      },
      "/api/v1/devices/{deviceId}/modules/{moduleId}/thresholds": {
        "parameters": [
          { "$ref": "#/components/parameters/DeviceId" },
          { "$ref": "#/components/parameters/ModuleId" }
        ],
        "get": {
          "summary": "Read device module thresholds (admin)",
          "tags": ["Devices"],
          "security": [{ "CardIdentifier": [] }],
          "responses": {
            "200": { "description": "Module thresholds returned.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/ModuleThresholds" } } } },
            "401": { "$ref": "#/components/responses/Unauthorized" },
            "403": { "$ref": "#/components/responses/Forbidden" },
            "404": { "$ref": "#/components/responses/NotFound" },
            "500": { "$ref": "#/components/responses/InternalError" }
          }
        },
        "put": {
          "summary": "Update device module thresholds (admin)",
          "tags": ["Devices"],
          "security": [{ "CardIdentifier": [] }],
          "requestBody": { "required": true, "content": { "application/json": { "schema": { "$ref": "#/components/schemas/ModuleThresholds" } } } },
          "responses": {
            "200": { "description": "Module thresholds updated.", "content": { "application/json": { "schema": { "$ref": "#/components/schemas/ModuleThresholds" } } } },
            "400": { "$ref": "#/components/responses/BadRequest" },
            "401": { "$ref": "#/components/responses/Unauthorized" },
            "403": { "$ref": "#/components/responses/Forbidden" },
            "404": { "$ref": "#/components/responses/NotFound" },
            "500": { "$ref": "#/components/responses/InternalError" }
          }
        }
      }
  }
})json";

constexpr char kSwaggerUiPage[] = R"html(<!doctype html>
<html lang="en">
  <head>
    <meta charset="utf-8">
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <title>Smart Coffee Capsules Dispenser API</title>
    <link rel="stylesheet" href="https://unpkg.com/swagger-ui-dist@5/swagger-ui.css">
  </head>
  <body>
    <div id="swagger-ui"></div>
    <script src="https://unpkg.com/swagger-ui-dist@5/swagger-ui-bundle.js"></script>
    <script>
      SwaggerUIBundle({
        url: "/openapi.json",
        dom_id: "#swagger-ui"
      });
    </script>
  </body>
</html>)html";

}  // namespace

void register_api_routes(httplib::Server& server, const auth::Authorizer& authorizer,
                         ReadingStore& store, std::chrono::steady_clock::time_point started_at,
                         std::function<void(const std::string&)> device_changed) {
    server.set_pre_routing_handler([&authorizer, &store](const httplib::Request& request, httplib::Response& response) {
        
        if (request.path != "/api/v1" && !request.path.starts_with("/api/v1/")) {
            return httplib::Server::HandlerResponse::Unhandled;
        }

        if (request.method == "GET" && request.path == "/api/v1/flavors") {
            return httplib::Server::HandlerResponse::Unhandled;
        }
        if (const auto device_id = machineDeviceId(request)) {
            bool valid_key = false;
            if (request.get_header_value_count("X-Device-Key") == 1) {
                try {
                    valid_key = store.verifyDeviceKey(*device_id, request.get_header_value("X-Device-Key"));
                } catch (const PersistenceError& error) {
                    spdlog::error("Device authentication database failure (SQLite code {})", error.code());
                    response.status = 500;
                    response.set_content(nlohmann::json(common::api::ErrorResponse{"internal_error"}).dump(),
                                         "application/json");
                    return httplib::Server::HandlerResponse::Handled;
                } catch (const std::runtime_error& error) {
                    spdlog::error("Device key verification failed: {}", error.what());
                    response.status = 500;
                    response.set_content(nlohmann::json(common::api::ErrorResponse{"internal_error"}).dump(),
                                         "application/json");
                    return httplib::Server::HandlerResponse::Handled;
                }
            }
            if (!valid_key) {
                if (request.method == "GET") {
                    return authorizer.authorize(request, response, auth::Permission::Admin)
                        ? httplib::Server::HandlerResponse::Unhandled
                        : httplib::Server::HandlerResponse::Handled;
                }
                response.status = 401;
                response.set_content(
                    nlohmann::json(common::api::ErrorResponse{"device_authentication_required"}).dump(),
                    "application/json");
                return httplib::Server::HandlerResponse::Handled;
            }
            return httplib::Server::HandlerResponse::Unhandled;
        }

        const bool own_profile = request.method == "GET" &&
            (request.path == "/api/v1/users/me" || request.path == "/api/v1/users/me/budget");
        const bool device_warnings = request.method == "GET" &&
            request.path.starts_with("/api/v1/devices/") && request.path.ends_with("/warnings");
        const auto permission = own_profile || device_warnings ? auth::Permission::User : auth::Permission::Admin;
        return authorizer.authorize(request, response, permission)
            ? httplib::Server::HandlerResponse::Unhandled
            : httplib::Server::HandlerResponse::Handled;
    });

    register_user_routes(server, store);
    register_device_routes(server, store, std::move(device_changed));

    server.Get("/health", [&store, started_at](const httplib::Request&, httplib::Response& response) {
        
        bool ready = true;  
        try {
            store.checkHealth();
        } catch (const PersistenceError& error) {
            spdlog::error("Health database check failed (SQLite code {})", error.code());
            ready = false;
        }
        
        const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_at).count();
        response.status = ready ? 200 : 503;

        response.set_content(nlohmann::json{
            {"up", true},
            {"ready", ready},
            {"uptime_seconds", uptime},
            {"checks", {{"database", ready ? "up" : "down"}}}
        }.dump(), "application/json");

        response.set_header("Cache-Control", "no-store");
    });

    server.Get("/openapi.json", [](const httplib::Request&, httplib::Response& response) {
        response.set_content(kOpenApiDocument, "application/json");
    });

    server.Get("/docs", [](const httplib::Request&, httplib::Response& response) {
        response.set_content(kSwaggerUiPage, "text/html; charset=utf-8");
    });
}
