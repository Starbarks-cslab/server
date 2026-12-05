#pragma once

#include "common/contracts.h"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

class ReadingStore;

class BudgetBelowReservations : public std::runtime_error {
public:
    BudgetBelowReservations();
};

struct CreateUserRequest {
    std::string name;
    std::string card_identifier;
    bool is_admin = false;
};

struct UpdateUserRequest {
    std::optional<std::string> name;
    std::optional<std::string> card_identifier;
    std::optional<bool> is_admin;
    std::optional<bool> is_active;
};

class UserService {
public:
    explicit UserService(ReadingStore& store);

    common::api::ItemsResponse<common::api::UserResponse> list() const;
    std::optional<common::api::UserResponse> get(const std::string& id) const;
    common::api::UserResponse create(const CreateUserRequest& request) const;
    std::optional<common::api::UserResponse> update(const std::string& id, const UpdateUserRequest& request) const;
    bool remove(const std::string& id) const;
    std::optional<common::api::BudgetResponse> budget(const std::string& id) const;
    std::optional<common::api::UserBudgetResponse> setBudget(const std::string& id, std::int64_t budget) const;

private:
    ReadingStore& store_;
};
