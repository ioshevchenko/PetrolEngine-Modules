#include "ScriptDataXml.hpp"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace core::xml {

    using package::ScriptDataValue;
    using package::SDQuaternion;
    using package::SDTable;
    using package::SDVector;

    namespace {

        // Diesel writes whole numbers as floats. Printing "1.000000" where the XML said "1" would be
        // read back differently by anything comparing the attribute as a string, so collapse the
        // integral case. Non-integral values keep a trimmed decimal form.
        std::string floatToString(float f) {
            constexpr float integerLimit = 0x1p63f;
            if (f >= -integerLimit && f < integerLimit && std::trunc(f) == f)
                return std::to_string(static_cast<long long>(f));
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%g", static_cast<double>(f));
            return buf;
        }

        bool isTable(const ScriptDataValue& v) { return std::holds_alternative<SDTable>(v.v); }

        // One entry of a node's child list: the name it answers to, plus the value itself.
        struct ChildRef {
            std::string name;
            std::shared_ptr<ScriptDataValue> value;
        };
        using ChildList = std::vector<ChildRef>;

        // A node is "the element at index i of this sibling list". Holding the shared list (rather
        // than a parent pointer) keeps every ancestor alive and makes nextSibling() a bump of the
        // index, which is what the XmlNode iterator expects.
        class ScriptDataNode final : public INodeImpl {
        public:
            ScriptDataNode(std::shared_ptr<const ChildList> siblings, size_t index)
                : m_siblings(std::move(siblings)), m_index(index) {}

            std::string name() const override { return self().name; }
            std::string text() const override { return {}; }

            bool hasAttribute(const std::string& key) const override {
                return findAttribute(key) != nullptr;
            }

            std::string attribute(const std::string& key) const override {
                const ScriptDataValue* v = findAttribute(key);
                return v ? scriptDataToAttributeString(*v) : std::string{};
            }

            std::optional<std::string> attributeOpt(const std::string& key) const override {
                const ScriptDataValue* v = findAttribute(key);
                if (!v) return std::nullopt;
                return scriptDataToAttributeString(*v);
            }

            std::optional<std::string> stringAttribute(const std::string& key) const override {
                if (const auto* v = findAttribute(key)) {
                    if (const auto* text = std::get_if<std::string>(&v->v)) return *text;
                }
                return std::nullopt;
            }

            std::optional<float> floatAttribute(const std::string& key) const override {
                if (const auto* v = findAttribute(key)) {
                    if (const auto* number = std::get_if<float>(&v->v)) return *number;
                }
                return INodeImpl::floatAttribute(key);
            }

            bool hasChild(const std::string& name) const override {
                const auto& kids = children();
                for (const auto& c : kids)
                    if (c.name == name) return true;
                return false;
            }

            std::shared_ptr<INodeImpl> child(const std::string& name) const override {
                const auto kids = childrenShared();
                for (size_t i = 0; i < kids->size(); ++i)
                    if ((*kids)[i].name == name)
                        return std::make_shared<ScriptDataNode>(kids, i);
                return nullptr;
            }

            // Both of these must hand back a NULL pointer when there is nothing there: XmlNode's
            // end() iterator is a null impl, so returning an "invalid" node instead would never
            // compare equal to end() and every range-for over a node would run off the list.
            std::shared_ptr<INodeImpl> firstChild() const override {
                const auto kids = childrenShared();
                if (kids->empty()) return nullptr;
                return std::make_shared<ScriptDataNode>(kids, 0);
            }

            std::shared_ptr<INodeImpl> nextSibling() const override {
                if (!m_siblings || m_index + 1 >= m_siblings->size()) return nullptr;
                return std::make_shared<ScriptDataNode>(m_siblings, m_index + 1);
            }

            bool valid() const override {
                return m_siblings && m_index < m_siblings->size() && self().value != nullptr;
            }

        private:
            const ChildRef& self() const { return (*m_siblings)[m_index]; }

            const SDTable* table() const {
                if (!valid()) return nullptr;
                const ScriptDataValue& v = *self().value;
                return isTable(v) ? &std::get<SDTable>(v.v) : nullptr;
            }

            const ScriptDataValue* findAttribute(const std::string& key) const {
                const SDTable* t = table();
                if (!t) return nullptr;
                for (const auto& [k, v] : t->entries)
                    if (k == key && v && !isTable(*v)) return v.get();
                return nullptr;
            }

            // Built lazily and cached: child() / firstChild() / hasChild() all walk the same list,
            // and a node is re-created on every iterator step.
            std::shared_ptr<const ChildList> childrenShared() const {
                if (m_children) return m_children;
                auto kids = std::make_shared<ChildList>();
                if (const SDTable* t = table()) {
                    for (const auto& [k, v] : t->entries) {
                        if (!v || !isTable(*v)) continue;
                        const SDTable& ct = std::get<SDTable>(v->v);
                        kids->push_back({ct.meta.empty() ? k : ct.meta, v});
                    }
                }
                m_children = kids;
                return m_children;
            }

            const ChildList& children() const { return *childrenShared(); }

            std::shared_ptr<const ChildList> m_siblings;
            size_t m_index = 0;
            mutable std::shared_ptr<const ChildList> m_children;
        };

    } // namespace

    std::string scriptDataToAttributeString(const ScriptDataValue& value) {
        return std::visit(
            [](const auto& v) -> std::string {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, std::nullptr_t>) return {};
                else if constexpr (std::is_same_v<T, bool>) return v ? "true" : "false";
                else if constexpr (std::is_same_v<T, float>) return floatToString(v);
                else if constexpr (std::is_same_v<T, std::string>) return v;
                else if constexpr (std::is_same_v<T, uint64_t>) return std::to_string(v);
                else if constexpr (std::is_same_v<T, SDVector>)
                    return floatToString(v.x) + " " + floatToString(v.y) + " " + floatToString(v.z);
                else if constexpr (std::is_same_v<T, SDQuaternion>)
                    return floatToString(v.x) + " " + floatToString(v.y) + " " +
                           floatToString(v.z) + " " + floatToString(v.w);
                else return {};  // a table has no attribute form
            },
            value.v);
    }

    XmlNode makeScriptDataNode(const std::shared_ptr<ScriptDataValue>& root) {
        if (!root || !isTable(*root)) return XmlNode{};
        // The root is its own one-element sibling list, so it shares the node implementation.
        auto siblings = std::make_shared<ChildList>();
        const SDTable& rt = std::get<SDTable>(root->v);
        siblings->push_back({rt.meta, root});
        return XmlNode(std::make_shared<ScriptDataNode>(std::move(siblings), 0));
    }

    XmlNode decodeScriptDataXml(std::span<const uint8_t> bytes) {
        try {
            return makeScriptDataNode(package::parseScriptData(bytes));
        } catch (const std::exception&) {
            return {};
        }
    }

} // namespace core::xml
