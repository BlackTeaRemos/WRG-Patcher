#pragma once

#include <cstdint>
#include <string>

namespace wrg::ndf {

struct OverlayRecord {
public:
    std::string family;
    std::string member;
    std::string carrier;
    std::uint32_t offset;
    std::uint32_t payloadSize;
    std::uint32_t provenanceSize;
};

}
