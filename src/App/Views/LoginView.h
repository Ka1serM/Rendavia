#pragma once

#include <RmlUi/Core/Types.h>

#include "RmlKit/UI/Backend/Router.h"
#include "RmlKit/UI/Models/Persisted.h"
#include "RmlKit/UI/Models/Query.h"
#include "RmlKit/UI/Models/State.h"
#include "Shared/Api.h"

namespace Rendavia::App {

class LoginView final {
public:
    LoginView(RmlKit::UI::Scope scope, RmlKit::UI::Router& router);

private:
    void changePassword();

    RmlKit::UI::Router& router;
    RmlKit::UI::Persisted<Rml::String> name;
    RmlKit::UI::State<Rml::String> password;
    RmlKit::UI::Action<Rendavia::logIn> loggingIn;
    RmlKit::UI::Action<Rendavia::logOut> loggingOut;
    RmlKit::UI::State<Rml::String> oldPassword;
    RmlKit::UI::State<Rml::String> newPassword;
    RmlKit::UI::State<Rml::String> repeatedPassword;
    RmlKit::UI::Derived<Rml::String> passwordProblem;
    RmlKit::UI::Action<Rendavia::changePassword> changingPassword;
};

}
