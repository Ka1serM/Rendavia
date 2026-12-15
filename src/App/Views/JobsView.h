#pragma once

#include <cstdint>
#include <vector>

#include <RmlUi/Core/Types.h>
#include <SDL3/SDL_video.h>

#include "App/Views/FramePreview.h"
#include "RmlKit/UI/Backend/Renderer.h"
#include "RmlKit/UI/Backend/Router.h"
#include "RmlKit/UI/Models/Query.h"
#include "RmlKit/UI/Models/State.h"
#include "Shared/Api.h"

namespace Rendavia::App {

struct JobRow {
    std::int64_t id = 0;
    Rml::String name;
    Rml::String status;
    Rml::String tone;
    Rml::String frames;
    Rml::String created;
    float progress = 0.0f;
    bool active = false;

    bool operator==(const JobRow&) const = default;
};

JobRow toRow(const JobSummary& job);

struct PcOfferRow {
    std::int64_t nodeId = 0;
    std::int64_t jobId = 0;
    Rml::String owner;
    Rml::String name;
    Rml::String frames;
    Rml::String node;

    bool operator==(const PcOfferRow&) const = default;
};

PcOfferRow toOfferRow(const NodeOffer& offer);

class JobsView final {
public:
    JobsView(RmlKit::UI::Scope scope, RmlKit::UI::Router& router, SDL_Window* window, RmlKit::UI::Renderer& renderer);

    void open(std::int64_t id);
    void refresh();

private:
    void apply(const JobSummary& changed);
    void save(std::int64_t id, const Rml::String& file, const Rml::String& fileName);

    RmlKit::UI::Router& router;
    RmlKit::Rpc::Client& client;
    SDL_Window* window;
    RmlKit::UI::Query<Rendavia::myJobs> jobs;
    RmlKit::UI::Derived<std::vector<JobRow>> jobRows;
    RmlKit::UI::State<std::int64_t> selected;
    RmlKit::UI::Query<Rendavia::job> detail;
    RmlKit::UI::Derived<JobRow> current;
    RmlKit::UI::Action<Rendavia::cancelJob> cancelling;
    RmlKit::UI::Action<Rendavia::resubmitJob> resubmitting;
    RmlKit::UI::Action<Rendavia::renderAnyway> forcing;
    RmlKit::UI::Action<Rendavia::downloadLink> linking;
    RmlKit::UI::Query<Rendavia::myNodeOffers> pcOffers;
    RmlKit::UI::Derived<std::vector<PcOfferRow>> pcOfferRows;
    RmlKit::UI::Action<Rendavia::acceptJobOn> accepting;
    RmlKit::UI::Action<Rendavia::declineJobOn> declining;
    RmlKit::UI::State<Rml::String> downloadError;
    FramePreview preview;
    RmlKit::UI::Derived<Rml::String> previewFile;
    RmlKit::UI::Effect showPreview;
};

}
