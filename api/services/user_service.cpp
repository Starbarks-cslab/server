#include "user_service.h"

#include "reading_store.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <random>
#include <stdexcept>

namespace {

std::string makeUserId() {
    std::random_device random;
    std::uniform_int_distribution<unsigned int> byte(0, 255);
    std::array<unsigned char, 16> bytes{};
    for (auto& value : bytes) value = static_cast<unsigned char>(byte(random));
    bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3f) | 0x80);
    constexpr char hex[] = "0123456789abcdef";
    std::string id;
    id.reserve(36);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) id += '-';
        id += hex[bytes[i] >> 4];
        id += hex[bytes[i] & 0x0f];
    }
    return id;
}

void validateCard(const std::string& card) {
    if (card.empty() || std::any_of(card.begin(), card.end(), [](unsigned char ch) {
            return ch < 0x20 || ch == 0x7f;
        })) {
        throw std::invalid_argument("Invalid card identifier");
    }
}

void validateName(const std::string& name) {
    if (name.empty() || name.find('\0') != std::string::npos) {
        throw std::invalid_argument("Invalid user name");
    }
}

common::api::UserResponse userResponse(const common::User& user) {
    return {user.id, user.name, user.nfc_key, user.capsule_budget, user.is_admin, user.is_active};
}

} // namespace

UserService::UserService(ReadingStore& store) : store_(store) {}

common::api::ItemsResponse<common::api::UserResponse> UserService::list() const {
    common::api::ItemsResponse<common::api::UserResponse> result;
    for (const auto& user : store_.listUsers()) result.items.push_back(userResponse(user));
    spdlog::debug("Listed {} users", result.items.size());
    return result;
}

std::optional<common::api::UserResponse> UserService::get(const std::string& id) const {
    const auto user = store_.findUser(id);
    if (!user) {
        spdlog::debug("User {} was not found", id);
        return std::nullopt;
    }
    spdlog::debug("Retrieved user {}", id);
    return userResponse(*user);
}

common::api::UserResponse UserService::create(const CreateUserRequest& request) const {
    validateName(request.name);
    validateCard(request.card_identifier);
    std::string id;
    try {
        id = makeUserId();
    } catch (const std::runtime_error&) {
        throw std::runtime_error("Failed to generate user ID");
    }
    const common::User user{id, request.name, request.card_identifier, 0, request.is_admin, true};
    store_.createUser(user);
    spdlog::info("Created user {}", id);
    return userResponse(user);
}

std::optional<common::api::UserResponse> UserService::update(const std::string& id, const UpdateUserRequest& request) const {
    if (!request.name && !request.card_identifier && !request.is_admin && !request.is_active) {
        throw std::invalid_argument("No user fields supplied");
    }
    if (request.name) validateName(*request.name);
    if (request.card_identifier) validateCard(*request.card_identifier);
    const auto user = store_.updateUserDetails(id, request.name, request.card_identifier,
                                               request.is_admin, request.is_active);
    if (!user) {
        spdlog::debug("Cannot update missing user {}", id);
        return std::nullopt;
    }
    spdlog::info("Updated user {}", id);
    return userResponse(*user);
}

bool UserService::remove(const std::string& id) const {
    const bool removed = store_.deleteUser(id);
    if (removed) spdlog::info("Deleted user {}", id);
    else spdlog::debug("Cannot delete missing user {}", id);
    return removed;
}

std::optional<common::api::BudgetResponse> UserService::budget(const std::string& id) const {
    const auto user = store_.findUser(id);
    if (!user) {
        spdlog::debug("Cannot read budget for missing user {}", id);
        return std::nullopt;
    }
    spdlog::debug("Read budget for user {}", id);
    return common::api::BudgetResponse{user->capsule_budget};
}

std::optional<common::api::UserBudgetResponse> UserService::setBudget(const std::string& id, std::int64_t budget) const {
    if (budget < 0) throw std::invalid_argument("Invalid budget");
    const auto user = store_.setUserBudget(id, budget);
    if (user) {
        spdlog::info("Updated budget for user {} to {}", id, user->capsule_budget);
        return common::api::UserBudgetResponse{user->id, user->capsule_budget};
    }
    spdlog::debug("Cannot update budget for missing user {}", id);
    return std::nullopt;
}
