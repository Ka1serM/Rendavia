#include "App/Views/AdminView.h"

#include <algorithm>
#include <format>
#include <ranges>

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/SystemInterface.h>

namespace Rendavia::App {

namespace {

UserRow toUserRow(const UserInfo& user) {
    const bool admin = user.role == Role::Admin;
    return {
        .name = user.name,
        .role = admin ? "Admin" : "User",
        .admin = admin,
        .disabled = user.disabled,
        .mustChange = user.mustChange,
    };
}

struct StateLook {
    const char* label;
    const char* tone;
};

StateLook look(const NodeState state) {
    switch (state) {
    case NodeState::Pending:
        return {"Pending", "warning"};
    case NodeState::Approved:
        return {"Approved", "success"};
    case NodeState::Disabled:
        return {"Disabled", "outline"};
    }
    return {"Unknown", "danger"};
}

NodeRow toNodeRow(const NodeInfo& node) {
    const StateLook state = look(node.state);
    constexpr double gibibyte = 1024.0 * 1024.0 * 1024.0;
    return {
        .id = node.id,
        .name = node.name,
        .owner = node.owner,
        .hardware = std::format("{}, {:.0f} GB", node.gpu, static_cast<double>(node.vramBytes) / gibibyte),
        .state = state.label,
        .tone = state.tone,
        .approved = node.state == NodeState::Approved,
        .trusted = node.trusted,
        .online = node.online,
        .paused = node.paused,
    };
}

AdminJobRow toAdminJobRow(const JobSummary& job) {
    return {.owner = job.owner, .job = toRow(job)};
}

}

AdminView::AdminView(const RmlKit::UI::Scope scope)
    : users(scope, "users"), userRows(scope, "userRows",
                                      [this] {
                                          return users().data | std::views::transform(toUserRow) | std::ranges::to<std::vector>();
                                      }),
      newUserName(scope, "newUserName"), generatedPassword(scope, "generatedPassword"), addingUser(scope, "addingUser"),
      resettingPassword(scope, "resettingPassword"), disablingUser(scope, "disablingUser"), nodes(scope, "nodes"),
      nodeRows(scope, "nodeRows",
               [this] {
                   return nodes().data | std::views::transform(toNodeRow) | std::ranges::to<std::vector>();
               }),
      settingNodeState(scope, "settingNodeState"), settingNodeTrust(scope, "settingNodeTrust"), allJobs(scope, "allJobs"),
      allJobRows(scope, "allJobRows", [this] {
          return allJobs().data | std::views::transform(toAdminJobRow) | std::ranges::to<std::vector>();
      }) {
    nodes.follow<nodesChanged>();
    scope.getClient().onSession([this] {
        generatedPassword = GeneratedPassword{};
    });
    scope.getClient().on<jobChanged>([this](const JobSummary& changed) {
        applyJob(changed);
    });
    RmlKit::UI::Model& model = scope.getModel();
    model.on("addUser", [this] {
        const Rml::String name = newUserName();
        addingUser.run(name, [this, name](const std::string& password) {
            newUserName = "";
            showPassword(name, password);
            users.refetch();
        });
    });
    model.on("resetUserPassword", [this](const Rml::String& name) {
        resettingPassword.run(name, [this, name](const std::string& password) {
            showPassword(name, password);
            users.refetch();
        });
    });
    model.on("setUserDisabled", [this](const Rml::String& name, const bool disabled) {
        disablingUser.run(name, disabled, [this] {
            users.refetch();
        });
    });
    model.on("copyPassword", [this] {
        copyPassword();
    });
    model.on("hidePassword", [this] {
        generatedPassword = GeneratedPassword{};
    });
    model.on("approveNode", [this](const std::int64_t id) {
        settingNodeState.run(id, NodeState::Approved);
    });
    model.on("disableNode", [this](const std::int64_t id) {
        settingNodeState.run(id, NodeState::Disabled);
    });
}

void AdminView::showPassword(const Rml::String& user, const Rml::String& password) {
    generatedPassword = GeneratedPassword{.user = user, .password = password};
}

void AdminView::copyPassword() {
    Rml::GetSystemInterface()->SetClipboardText(generatedPassword().password);
    generatedPassword.update([](GeneratedPassword& shown) {
        shown.copied = true;
    });
}

void AdminView::applyJob(const JobSummary& changed) {
    allJobs.update([&](std::vector<JobSummary>& list) {
        const auto found = std::ranges::find(list, changed.id, &JobSummary::id);
        if (found == list.end())
            list.insert(list.begin(), changed);
        else
            *found = changed;
    });
}

}
