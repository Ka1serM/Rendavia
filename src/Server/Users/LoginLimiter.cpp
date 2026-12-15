#include "Server/Users/LoginLimiter.h"

#include <algorithm>

namespace Rendavia::Server {

bool LoginLimiter::allows(std::string_view key, Clock::time_point now) const {
    const auto found = failures.find(key);
    return found == failures.end() || now - found->second.start >= window || found->second.count < limit;
}

void LoginLimiter::recordFailure(std::string_view key, Clock::time_point now) {
    if (failures.size() >= pruneSize) {
        std::erase_if(failures, [&](const auto& entry) {
            return now - entry.second.start >= window;
        });
        pruneSize = std::max(minimumPruneSize, failures.size() * 2);
    }
    auto [found, added] = failures.try_emplace(std::string(key), Failures{.start = now});
    Failures& entry = found->second;
    if (now - entry.start >= window)
        entry = {.start = now};
    ++entry.count;
}

void LoginLimiter::clear(std::string_view key) {
    if (const auto found = failures.find(key); found != failures.end())
        failures.erase(found);
}

}
