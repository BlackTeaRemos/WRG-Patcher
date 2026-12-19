#pragma once

#include "LayerDelta.h"
#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <utility>

namespace wrg::ndf::composition {

class PropertyValues final {
public:
    using Values = std::map<LayerDelta::Property, PortableValue>;
    using Order = std::vector<const Values::value_type*>;

    PropertyValues() = default;
    PropertyValues(std::initializer_list<Values::value_type> values) {
        for (const auto& entry : values) { emplace(entry); }
    }

    const Values& Read() const {
        static const Values empty;
        return _storage ? _storage->values : empty;
    }

    const Order& WireOrder() const {
        static const Order empty;
        return _storage ? _storage->order : empty;
    }

    template<typename Function>
    void EditValues(Function&& edit) {
        if (empty()) { return; }
        for (auto& [key, value] : Edit().values) { edit(value); }
    }

    auto begin() const { return Read().begin(); }
    auto end() const { return Read().end(); }
    auto find(const LayerDelta::Property& key) const { return Read().find(key); }
    bool contains(const LayerDelta::Property& key) const { return Read().contains(key); }
    bool empty() const { return Read().empty(); }
    std::size_t size() const { return Read().size(); }
    const PortableValue& at(const LayerDelta::Property& key) const { return Read().at(key); }
    PortableValue& at(const LayerDelta::Property& key) { return Edit().values.at(key); }

    template<typename... Arguments>
    std::pair<Values::iterator, bool> emplace(Arguments&&... arguments) {
        auto& storage = Edit();
        const auto result = storage.values.emplace(std::forward<Arguments>(arguments)...);
        if (result.second) { storage.InsertInWireOrder(result.first); }
        return result;
    }

    auto insert_or_assign(const LayerDelta::Property& key, PortableValue value, const PropertyValues* initial = nullptr) {
        auto& storage = Edit();
        const auto result = storage.values.insert_or_assign(key, std::move(value));
        if (result.second) { storage.InsertInWireOrder(result.first, initial); }
        return result;
    }

    std::size_t erase(const LayerDelta::Property& key) {
        if (!contains(key)) { return 0; }
        auto& storage = Edit();
        const auto found = storage.values.find(key);
        std::erase(storage.order, &*found);
        storage.values.erase(found);
        return 1;
    }

    void clear() { _storage.reset(); }
    bool SharesStorage(const PropertyValues& other) const { return _storage == other._storage; }

    bool operator==(const PropertyValues& other) const {
        return SharesStorage(other) || Read() == other.Read();
    }

    auto operator<=>(const PropertyValues& other) const {
        return SharesStorage(other) ? std::strong_ordering::equal : Read() <=> other.Read();
    }

private:
    struct Storage {
        Values values;
        Order order;

        Storage() = default;
        Storage(const Storage& other) : values(other.values) {
            order.reserve(other.order.size());
            for (const auto* entry : other.order) { order.push_back(&*values.find(entry->first)); }
        }

        Storage& operator=(const Storage&) = delete;

        void InsertInWireOrder(Values::iterator entry, const PropertyValues* initial = nullptr) {
            auto position = order.end();
            if (initial && initial->contains(entry->first)) {
                auto predecessor = values.end();
                for (const auto* field : initial->WireOrder()) {
                    if (field->first == entry->first) { break; }
                    auto found = values.find(field->first);
                    if (found != values.end()) { predecessor = found; }
                }
                position = predecessor == values.end() ? order.begin()
                    : std::next(std::find(order.begin(), order.end(), &*predecessor));
            }
            try {
                order.insert(position, &*entry);
            } catch (...) {
                values.erase(entry);
                throw;
            }
        }
    };

    Storage& Edit() {
        if (!_storage) {
            _storage = std::make_shared<Storage>();
        } else if (_storage.use_count() != 1) {
            _storage = std::make_shared<Storage>(*_storage);
        }
        return *_storage;
    }

    std::shared_ptr<Storage> _storage;
};

}
