#include "routes.h"
#include "authorizer.h"

#include <httplib.h>

namespace {

constexpr char kOpenApiDocument[] = R"json({
  "openapi": "3.0.3",
  "info": {
    "title": "Smart Coffee Capsules Dispenser API",
    "version": "1.0.0"
  },
  "servers": [
    { "url": "/" }
  ],
  "components": {
    "securitySchemes": {
      "CardIdentifier": {
        "type": "apiKey",
        "in": "header",
        "name": "X-Card-Identifier",
        "description": "Prototype card identifier authentication. Requires HTTPS; possession of an identifier permits impersonation."
      }
    }
  },
  "paths": {
    "/health": {
      "get": {
        "summary": "Check API health",
        "responses": {
          "501": {
            "description": "Health check is not implemented yet.",
            "content": {
              "application/json": {
                "schema": {
                  "type": "object",
                  "properties": {
                    "error": { "type": "string", "example": "not_implemented" }
                  }
                }
              }
            }
          }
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

void register_api_routes(httplib::Server& server, const auth::Authorizer& authorizer) {
    server.set_pre_routing_handler([&authorizer](const httplib::Request& request, httplib::Response& response) {
        
        if (request.path != "/api/v1" && !request.path.starts_with("/api/v1/")) {
            return httplib::Server::HandlerResponse::Unhandled;
        }

        const bool own_budget = request.method == "GET" && request.path == "/api/v1/users/me/budget";
        const auto permission = own_budget ? auth::Permission::User : auth::Permission::Admin;
        return authorizer.authorize(request, response, permission)
            ? httplib::Server::HandlerResponse::Unhandled
            : httplib::Server::HandlerResponse::Handled;
    });

    server.Get("/health", [](const httplib::Request&, httplib::Response& response) {
        // TODO: Implement the health check.
        response.status = 501;
        response.set_content(R"({"error":"not_implemented"})", "application/json");
    });

    server.Get("/openapi.json", [](const httplib::Request&, httplib::Response& response) {
        response.set_content(kOpenApiDocument, "application/json");
    });

    server.Get("/docs", [](const httplib::Request&, httplib::Response& response) {
        response.set_content(kSwaggerUiPage, "text/html; charset=utf-8");
    });
}
