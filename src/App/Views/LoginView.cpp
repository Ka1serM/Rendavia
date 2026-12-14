#include "App/Views/LoginView.h"

namespace Rendavia::App {

LoginView::LoginView(const RmlKit::UI::Scope scope, RmlKit::UI::Router& router)
    : router(router), name(scope, "loginName", "login-name"), password(scope, "loginPassword"), loggingIn(scope, "loggingIn"), loggingOut(scope, "loggingOut"),
      oldPassword(scope, "oldPassword"), newPassword(scope, "newPassword"), repeatedPassword(scope, "repeatedPassword"),
      passwordProblem(scope, "passwordProblem",
                      [this]() -> Rml::String {
                          if (newPassword().empty())
                              return "Type a new password.";
                          if (newPassword() != repeatedPassword())
                              return "The two new passwords are not the same.";
                          if (newPassword() == oldPassword())
                              return "The new password must not be the current password.";
                          return "";
                      }),
      changingPassword(scope, "changingPassword") {
    RmlKit::UI::Model& model = scope.getModel();
    model.on("logIn", [this] {
        if (name().empty() || password().empty())
            return;
        loggingIn.run(name(), password(), [this] {
            password = "";
        });
    });
    //! Enter in a text field sends a change event with the parameter linebreak.
    model.on("logInOnEnter", [this](const bool enter) {
        if (enter && !loggingIn().pending && !name().empty() && !password().empty())
            loggingIn.run(name(), password(), [this] {
                password = "";
            });
    });
    model.on("changePasswordOnEnter", [this](const bool enter) {
        if (enter && !changingPassword().pending)
            changePassword();
    });
    model.on("logOut", [this] {
        loggingOut.run();
    });
    model.on("changePassword", [this] {
        changePassword();
    });
}

void LoginView::changePassword() {
    if (!passwordProblem().empty())
        return;
    changingPassword.run(oldPassword(), newPassword(), [this] {
        oldPassword = "";
        newPassword = "";
        repeatedPassword = "";
        router.show("home");
    });
}

}
