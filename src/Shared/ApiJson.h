#pragma once

#include <glaze/glaze.hpp>

#include "Shared/Api.h"

template <>
struct glz::meta<Rendavia::Engine> {
    using enum Rendavia::Engine;
    static constexpr auto value = glz::enumerate(Cycles, Eevee, Workbench, NoorRay, Other);
};

template <>
struct glz::meta<Rendavia::Device> {
    using enum Rendavia::Device;
    static constexpr auto value = glz::enumerate(Optix, Cuda, Hip, Cpu);
};

template <>
struct glz::meta<Rendavia::JobStatus> {
    using enum Rendavia::JobStatus;
    static constexpr auto value = glz::enumerate(Inspecting, NeedsFix, Waiting, Rendering, Packing, Done, Failed, Cancelled);
};

template <>
struct glz::meta<Rendavia::TaskStatus> {
    using enum Rendavia::TaskStatus;
    static constexpr auto value = glz::enumerate(Queued, Leased, Done, Failed);
};

template <>
struct glz::meta<Rendavia::Renderers> {
    using enum Rendavia::Renderers;
    static constexpr auto value = glz::enumerate(AdminOnly, Trusted, Chosen);
};

template <>
struct glz::meta<Rendavia::NodeState> {
    using enum Rendavia::NodeState;
    static constexpr auto value = glz::enumerate(Pending, Approved, Disabled);
};
