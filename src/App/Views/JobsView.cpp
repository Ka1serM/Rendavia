#include "App/Views/JobsView.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <ranges>

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/SystemInterface.h>

#include "RmlKit/UI/Backend/Download.h"

namespace Rendavia::App {

namespace {

struct StatusLook {
    const char* label;
    const char* tone;
};

StatusLook look(const JobStatus status) {
    switch (status) {
    case JobStatus::Inspecting:
        return {"Inspecting", "info"};
    case JobStatus::NeedsFix:
        return {"Needs a fix", "warning"};
    case JobStatus::Waiting:
        return {"Waiting", "outline"};
    case JobStatus::Rendering:
        return {"Rendering", "info"};
    case JobStatus::Packing:
        return {"Packing", "info"};
    case JobStatus::Done:
        return {"Done", "success"};
    case JobStatus::Failed:
        return {"Failed", "danger"};
    case JobStatus::Cancelled:
        return {"Cancelled", "outline"};
    }
    return {"Unknown", "danger"};
}

bool isActive(const JobStatus status) {
    return status == JobStatus::Inspecting || status == JobStatus::Waiting || status == JobStatus::Rendering || status == JobStatus::Packing;
}

}

JobRow toRow(const JobSummary& job) {
    const StatusLook status = look(job.status);
    const std::chrono::sys_seconds created{std::chrono::seconds(job.createdAt)};
    return {
        .id = job.id,
        .name = job.name,
        .status = status.label,
        .tone = status.tone,
        .frames = std::format("{} / {}", job.framesDone, job.framesTotal),
        .created = std::format("{:%Y-%m-%d %H:%M}", created),
        .progress = job.framesTotal > 0 ? static_cast<float>(job.framesDone) / static_cast<float>(job.framesTotal) : 0.0f,
        .active = isActive(job.status),
    };
}

PcOfferRow toOfferRow(const NodeOffer& offer) {
    const InspectReport& report = offer.offer.report;
    const std::int64_t count = report.frameStep > 0 ? (report.frameEnd - report.frameStart) / report.frameStep + 1 : 1;
    return {.nodeId = offer.nodeId,
            .jobId = offer.offer.jobId,
            .owner = offer.offer.owner,
            .name = offer.offer.name,
            .frames = report.video || count == 1 ? std::string("1 task") : std::format("{} frames", count),
            .node = offer.nodeName};
}

JobsView::JobsView(const RmlKit::UI::Scope scope, RmlKit::UI::Router& router, SDL_Window* window)
    : router(router), client(scope.getClient()), window(window), jobs(scope, "jobs"),
      jobRows(scope, "jobRows",
              [this] {
                  return jobs().data | std::views::transform(toRow) | std::ranges::to<std::vector>();
              }),
      selected(scope, "selectedJob"), detail(scope, "job",
                                             [this] {
                                                 return selected();
                                             }),
      current(scope, "currentJob",
              [this] {
                  return toRow(detail().data.summary);
              }),
      cancelling(scope, "cancelling"), resubmitting(scope, "resubmitting"), forcing(scope, "forcing"), linking(scope, "linking"),
      downloadError(scope, "downloadError"), pcOffers(scope, "pcOffers"),
      pcOfferRows(scope, "pcOfferRows",
                  [this] {
                      return pcOffers().data | std::views::transform(toOfferRow) | std::ranges::to<std::vector>();
                  }),
      accepting(scope, "acceptingOffer"), declining(scope, "decliningOffer") {
    scope.getClient().on<nodeOffersChanged>([this](const std::vector<NodeOffer>& next) {
        pcOffers.update([&](std::vector<NodeOffer>& list) {
            list = next;
        });
    });
    scope.getClient().on<jobChanged>([this](const JobSummary& changed) {
        apply(changed);
    });
    RmlKit::UI::Model& model = scope.getModel();
    model.on("openJob", [this](const std::int64_t id) {
        open(id);
    });
    model.on("showJobs", [this] {
        this->router.show("home");
    });
    model.on("cancelJob", [this] {
        cancelling.run(selected());
    });
    model.on("resubmitJob", [this] {
        resubmitting.run(selected(), [this] {
            detail.refetch();
        });
    });
    model.on("renderAnyway", [this](const std::int64_t id) {
        forcing.run(id, [this] {
            detail.refetch();
        });
    });
    model.on("retryJob", [this](const std::int64_t id) {
        resubmitting.run(id);
    });
    model.on("copyLog", [this] {
        Rml::GetSystemInterface()->SetClipboardText(detail().data.log);
    });
    model.on("downloadOutput", [this](const Rml::String& file) {
        save(selected(), file, file.empty() ? std::format("{}.zip", detail().data.summary.name) : file.substr(file.find_last_of('/') + 1));
    });
    model.on("downloadSource", [this] {
        save(selected(), "/sources", std::format("{} files.zip", detail().data.summary.name));
    });
    model.on("acceptPcOffer", [this](const std::int64_t nodeId, const std::int64_t jobId) {
        accepting.run(nodeId, jobId);
    });
    model.on("declinePcOffer", [this](const std::int64_t nodeId, const std::int64_t jobId) {
        declining.run(nodeId, jobId);
    });
    model.on("downloadZip", [this](const std::int64_t id) {
        const auto found = std::ranges::find(jobs().data, id, &JobSummary::id);
        if (found != jobs().data.end())
            save(id, "", std::format("{}.zip", found->name));
    });
}

void JobsView::apply(const JobSummary& changed) {
    //! An admin hears about the jobs of every user, but the list shows only the own ones.
    if (changed.owner != client.getUser())
        return;
    jobs.update([&](std::vector<JobSummary>& list) {
        const auto found = std::ranges::find(list, changed.id, &JobSummary::id);
        if (found == list.end())
            list.insert(list.begin(), changed);
        else
            *found = changed;
    });
    if (changed.id != selected() || !detail().ready)
        return;
    if (changed.status != detail().data.summary.status) {
        detail.refetch();
        return;
    }
    detail.update([&](JobDetail& shown) {
        shown.summary = changed;
    });
}

void JobsView::open(const std::int64_t id) {
    downloadError = "";
    selected = id;
    router.show("job");
}

void JobsView::refresh() {
    jobs.refetch();
    pcOffers.refetch();
}

void JobsView::save(const std::int64_t id, const Rml::String& file, const Rml::String& fileName) {
    downloadError = "";
    linking.run(id, file, [this, fileName](const std::string& url) {
        RmlKit::UI::download(window, url, fileName, [this](std::expected<std::filesystem::path, RmlKit::Core::Error> saved) {
            if (!saved)
                downloadError = saved.error().message;
        });
    });
}

}
