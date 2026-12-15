#pragma once

#include <cstdint>
#include <vector>

#include <RmlUi/Core/Types.h>

#include "App/Views/JobsView.h"
#include "RmlKit/UI/Models/Query.h"
#include "RmlKit/UI/Models/State.h"
#include "Shared/Api.h"

namespace Rendavia::App {

struct UserRow {
    Rml::String name;
    Rml::String initials;
    Rml::String detail;
    Rml::String role;
    bool admin = false;
    bool disabled = false;
    bool mustChange = false;

    bool operator==(const UserRow&) const = default;
};

struct NodeRow {
    std::int64_t id = 0;
    Rml::String name;
    Rml::String owner;
    Rml::String hardware;
    Rml::String state;
    Rml::String tone;
    bool approved = false;
    bool trusted = false;
    bool online = false;
    bool paused = false;
    bool busy = false;

    bool operator==(const NodeRow&) const = default;
};

struct AdminJobRow {
    Rml::String owner;
    JobRow job;

    bool operator==(const AdminJobRow&) const = default;
};

struct GeneratedPassword {
    Rml::String user;
    Rml::String password;
    bool copied = false;

    bool operator==(const GeneratedPassword&) const = default;
};

class AdminView final {
public:
    explicit AdminView(RmlKit::UI::Scope scope);

private:
    void showPassword(const Rml::String& user, const Rml::String& password);
    void copyPassword();
    void applyJob(const JobSummary& changed);

    RmlKit::UI::Query<Rendavia::users> users;
    RmlKit::UI::Derived<std::vector<UserRow>> userRows;
    RmlKit::UI::State<Rml::String> newUserName;
    RmlKit::UI::State<GeneratedPassword> generatedPassword;
    RmlKit::UI::Action<Rendavia::addUser> addingUser;
    RmlKit::UI::Action<Rendavia::resetPassword> resettingPassword;
    RmlKit::UI::Action<Rendavia::setDisabled> disablingUser;
    RmlKit::UI::State<Rml::String> userToDelete;
    RmlKit::UI::Action<Rendavia::deleteUser> deletingUser;
    RmlKit::UI::Query<Rendavia::nodes> nodes;
    RmlKit::UI::Derived<std::vector<NodeRow>> nodeRows;
    RmlKit::UI::Derived<int> onlineNodeCount;
    RmlKit::UI::Action<Rendavia::setNodeState> settingNodeState;
    RmlKit::UI::Action<Rendavia::setNodeTrusted> settingNodeTrust;
    RmlKit::UI::Query<Rendavia::allJobs> allJobs;
    RmlKit::UI::Derived<std::vector<AdminJobRow>> allJobRows;
};

}
