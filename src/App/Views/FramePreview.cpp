#include "App/Views/FramePreview.h"

#include <format>
#include <string>
#include <utility>

#include <RmlUi/Core/Core.h>

#include "RmlKit/UI/Backend/Dispatcher.h"
#include "RmlKit/UI/Backend/Download.h"
#include "Shared/Api.h"

namespace Rendavia::App {

namespace {

using RmlKit::Core::Error;
using RmlKit::UI::DecodedImage;
using RmlKit::UI::Dispatcher;

constexpr std::string_view prefix = "preview:";

std::expected<DecodedImage, Error> decode(const std::string& file) {
    std::optional<DecodedImage> image = RmlKit::UI::decodeImage(file);
    if (!image)
        return RmlKit::Core::fail("preview", "The frame is not a PNG or JPEG file.");
    return std::move(*image);
}

}

FramePreview::FramePreview(const RmlKit::UI::Scope scope, RmlKit::UI::Renderer& renderer)
    : client(scope.getClient()), renderer(renderer), source(scope, "framePreview"), width(scope, "framePreviewWidth"), height(scope, "framePreviewHeight"),
      error(scope, "framePreviewError") {
    renderer.setExternalTextureReader(prefix, this);
}

FramePreview::~FramePreview() {
    renderer.setExternalTextureReader({}, nullptr);
}

void FramePreview::show(const std::int64_t shownJob, const Rml::String& shownFile) {
    if (shownJob == job && shownFile == file)
        return;
    const bool otherJob = shownJob != job;
    job = shownJob;
    file = shownFile;
    const std::uint64_t number = ++requested;
    error = "";
    if (otherJob || file.empty()) {
        source = "";
        image.reset();
        releaseShown();
    }
    if (file.empty())
        return;
    client.call<Rendavia::downloadLink>({job, file}, [weak = std::weak_ptr(self), number](RmlKit::Rpc::Result<std::string> url) {
        const auto preview = weak.lock();
        if (!preview)
            return;
        if (!url) {
            (*preview)->decoded(number, std::unexpected(std::move(url.error())));
            return;
        }
        (*preview)->load(number, *url);
    });
}

void FramePreview::load(const std::uint64_t number, const Rml::String& url) {
    Dispatcher::run([weak = std::weak_ptr(self), number, url](const std::stop_token& stop) {
        std::expected<DecodedImage, Error> result = RmlKit::UI::downloadToMemory(url, stop).and_then(decode);
        if (!result && result.error().isCancelled())
            return;
        Dispatcher::postUi([weak, number, result = std::move(result)]() mutable {
            if (const auto preview = weak.lock())
                (*preview)->decoded(number, std::move(result));
        });
    });
}

void FramePreview::decoded(const std::uint64_t number, std::expected<DecodedImage, Error> result) {
    if (number != requested)
        return;
    if (!result) {
        error = result.error().message;
        return;
    }
    image = std::move(*result);
    width = image->dimensions.x;
    height = image->dimensions.y;
    error = "";
    source = std::format("{}{}", prefix, number);
}

void FramePreview::read(const Rml::String& key) {
    Dispatcher::postUi([weak = std::weak_ptr(self), key] {
        if (const auto preview = weak.lock())
            (*preview)->upload(key);
    });
}

void FramePreview::upload(const Rml::String& key) {
    if (!image || key != std::to_string(requested)) {
        renderer.failExternalTexture(key);
        return;
    }
    renderer.addExternalTexture(key, renderer.GenerateTexture(image->pixels, image->dimensions), image->dimensions);
    Rml::String added = std::format("{}{}", prefix, key);
    if (added == shown)
        return;
    releaseShown();
    shown = std::move(added);
}

void FramePreview::releaseShown() {
    if (shown.empty())
        return;
    Rml::ReleaseTexture(shown, &renderer);
    shown.clear();
}

}
