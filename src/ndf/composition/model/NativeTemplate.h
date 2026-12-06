#pragma once

#include <map>
#include <string>
#include <vector>
#include <cstdint>

namespace wrg::ndf::composition {

struct NativeTemplate {
    std::vector<std::uint8_t> header;
    std::vector<std::string> sectionOrder;
    std::map<std::string, std::vector<std::uint8_t>> opaqueSections;
};

}
