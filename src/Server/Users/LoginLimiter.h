#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Rendavia::Server {

class LoginLimiter final {
public:
    using Clock = std::chrono::steady_clock;

    LoginLimiter(std::uint32_t limit, Clock::duration window) : limit(limit), window(window) {}

    bool allows(std::string_view key, Clock::time_point now) const;
    void recordFailure(std::string_view key, Clock::time_point now);
    void clear(std::string_view key);

private:
    struct Failures {
        Clock::time_point start;
        std::uint32_t count = 0;
    };

    struct Hash {
        using is_transparent = void;
        std::size_t operator()(std::string_view key) const { return std::hash<std::string_view>{}(key); }
    };

    static constexpr std::size_t minimumPruneSize = 4096;

    std::uint32_t limit;
    Clock::duration window;
    std::size_t pruneSize = minimumPruneSize;
    std::unordered_map<std::string, Failures, Hash, std::equal_to<>> failures;
};

}
