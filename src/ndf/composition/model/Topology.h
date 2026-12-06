#pragma once

#include "ObjectIdentity.h"
#include <algorithm>
#include <map>
#include <set>
#include <vector>

namespace wrg::ndf::composition {

class Topology final {
public:
    auto begin() const { return _order.begin(); }
    auto end() const { return _order.end(); }
    auto size() const { return _order.size(); }
    bool empty() const { return _order.empty(); }
    bool contains(const ObjectIdentity& identity) const { return _members.contains(identity); }

    void insert(const ObjectIdentity& identity) {
        if (_members.insert(identity).second) {
            _order.push_back(identity);
        }
    }

    void clear() {
        _order.clear();
        _members.clear();
    }

    void Apply(const std::map<ObjectIdentity, bool>& changes, const Topology& pristine) {
        bool removed = false;
        for (const auto& [identity, present] : changes) {
            if (present && !pristine.contains(identity)) {
                insert(identity);
            } else if (!present && pristine.contains(identity)) {
                if (_members.erase(identity)) {
                    removed = true;
                }
            }
        }
        if (removed) {
            std::erase_if(_order, [&](const auto& identity) { return !_members.contains(identity); });
        }
    }

private:
    std::vector<ObjectIdentity> _order;
    std::set<ObjectIdentity> _members;
};

}
