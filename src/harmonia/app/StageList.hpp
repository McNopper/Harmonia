#ifndef HARMONIA_APP_STAGELIST_HPP
#define HARMONIA_APP_STAGELIST_HPP

#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "harmonia/pipeline/IRenderPass.hpp"

namespace harmonia::app {

/// The names of a stage list joined with " -> ", for the "Scene stages:" and
/// "Display stages:" lines of a stage rebuild; "none" when the list is empty.
[[nodiscard]] inline std::string stageList(const std::vector<std::unique_ptr<pipeline::IRenderPass>>& stages) {
    if (stages.empty()) {
        return "none";
    }
    std::ostringstream out;
    for (std::size_t i = 0; i < stages.size(); ++i) {
        if (i > 0) {
            out << " -> ";
        }
        out << stages[i]->name();
    }
    return out.str();
}

} // namespace harmonia::app

#endif // HARMONIA_APP_STAGELIST_HPP
