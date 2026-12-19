#pragma once

#include <stdexcept>
#include <string>
#include <vector>

namespace wrg::ndf::composition {

class CompositionConflict final : public std::runtime_error {
public:
    explicit CompositionConflict(std::vector<std::string> details)
        : std::runtime_error(Summary(details)), _details(std::move(details)) {}

    const std::vector<std::string> &Details() const noexcept { return _details; }

private:
    static std::string Summary(const std::vector<std::string> &details) {
        std::string result = "NDF composition rejected " + std::to_string(details.size()) + " incompatible edits";
        if (!details.empty()) {
            result += ": " + details.front().substr(0, 768);
        }
        return result;
    }

    std::vector<std::string> _details;
};

}
