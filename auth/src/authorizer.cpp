#include "authorizer.h"

#include "common/json.h"
#include "reading_store.h"

#include <spdlog/spdlog.h>

#include <stdexcept>

namespace {

constexpr const char* card_header = "X-Card-Identifier";
constexpr const char* principal_key = "auth.principal";

bool deny(httplib::Response& response, int status, const char* error) {
    response.status = status;
    response.set_content(nlohmann::json(common::api::ErrorResponse{error}).dump(), "application/json");
    return false;
}

} // namespace

namespace auth {

Authorizer::Authorizer(ReadingStore& store) : store_(store) {}

bool Authorizer::authorize(const httplib::Request& request, httplib::Response& response, Permission permission) const {

    response.user_data.erase(principal_key);
    if (request.get_header_value_count(card_header) != 1) {
        return deny(response, 401, "authentication_required");
    }
    const auto card = request.get_header_value(card_header);
    if (card.empty()) return deny(response, 401, "authentication_required");

    std::optional<common::User> user;
    try {
        user = store_.findUserByCard(card);
    } catch (const PersistenceError& error) {
        spdlog::error("Authentication database lookup failed (SQLite code {})", error.code());
        return deny(response, 500, "internal_error");
    }
    if (!user || !user->is_active) return deny(response, 401, "invalid_card");
    if (permission == Permission::Admin && !user->is_admin) {
        return deny(response, 403, "permission_denied");
    }
    response.user_data.set(principal_key, Principal{user->id, user->is_admin});
    return true;
}

const Principal& current_user(const httplib::Response& response) {
    const auto* principal = response.user_data.get<Principal>(principal_key);
    if (!principal) throw std::logic_error("Route requires authentication before accessing the current user");
    return *principal;
}

} // namespace auth
