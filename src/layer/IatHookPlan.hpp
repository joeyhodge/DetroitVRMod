#pragma once

#include "layer/IatBridge.hpp"

#include <cstring>
#include <span>
#include <vector>

namespace detroitvr {

// The bridge installs once. Combine optional observers with the selected
// presentation path before changing any imports.
class IatHookPlan {
public:
    bool add(std::span<const IatHookBinding> bindings) {
        if (!m_valid) return false;
        for (const auto& binding : bindings) {
            if (!binding.import_name || !*binding.import_name || !binding.replacement) return fail();
            IatHookBinding* found{};
            for (auto& existing : m_bindings) {
                if (std::strcmp(existing.import_name, binding.import_name) == 0) {
                    found = &existing;
                    break;
                }
            }
            if (found) {
                if (found->replacement != binding.replacement) return fail();
                found->required |= binding.required;
            } else {
                if (m_bindings.size() >= 256) return fail();
                m_bindings.push_back(binding);
            }
        }
        return true;
    }

    bool valid() const { return m_valid && !m_bindings.empty(); }
    std::span<const IatHookBinding> bindings() const { return m_bindings; }

private:
    bool fail() { m_valid = false; return false; }
    bool m_valid{true};
    std::vector<IatHookBinding> m_bindings;
};

} // namespace detroitvr
