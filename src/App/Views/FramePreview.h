#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>

#include <RmlUi/Core/Types.h>

#include "RmlKit/Core/Error.h"
#include "RmlKit/Rpc/Client.h"
#include "RmlKit/UI/Backend/Renderer.h"
#include "RmlKit/UI/Models/State.h"

namespace Rendavia::App {

class FramePreview final : public RmlKit::UI::ExternalTextureReader {
public:
    FramePreview(RmlKit::UI::Scope scope, RmlKit::UI::Renderer& renderer);
    ~FramePreview();
    FramePreview(const FramePreview&) = delete;
    FramePreview& operator=(const FramePreview&) = delete;

    void show(std::int64_t job, const Rml::String& file);
    void read(const Rml::String& key) override;

private:
    void load(std::uint64_t number, const Rml::String& url);
    void decoded(std::uint64_t number, std::expected<RmlKit::UI::DecodedImage, RmlKit::Core::Error> result);
    void upload(const Rml::String& key);
    void releaseShown();

    RmlKit::Rpc::Client& client;
    RmlKit::UI::Renderer& renderer;
    RmlKit::UI::State<Rml::String> source;
    RmlKit::UI::State<int> width;
    RmlKit::UI::State<int> height;
    RmlKit::UI::State<Rml::String> error;
    std::int64_t job = 0;
    Rml::String file;
    std::uint64_t requested = 0;
    std::optional<RmlKit::UI::DecodedImage> image;
    Rml::String shown;
    std::shared_ptr<FramePreview*> self = std::make_shared<FramePreview*>(this);
};

}
