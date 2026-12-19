#pragma once

#include <stdexcept>

namespace wrg::ndf::composition {

class PreconditionError final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

}
