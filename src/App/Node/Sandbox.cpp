#include "App/Node/Sandbox.h"

namespace Rendavia::Node {

void LineSplitter::add(const std::string_view bytes) {
    pending.append(bytes);
    std::size_t start = 0;
    for (std::size_t end = pending.find_first_of("\r\n"); end != std::string::npos; end = pending.find_first_of("\r\n", start)) {
        if (end > start)
            lines(std::string_view(pending).substr(start, end - start));
        start = end + 1;
    }
    pending.erase(0, start);
}

void LineSplitter::flush() {
    if (!pending.empty())
        lines(pending);
    pending.clear();
}

}
