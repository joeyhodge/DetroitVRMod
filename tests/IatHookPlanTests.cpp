#include "layer/IatHookPlan.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace detroitvr;
void check(bool value) { if (!value) std::abort(); }
int main() {
    auto* a = reinterpret_cast<void*>(1);
    auto* b = reinterpret_cast<void*>(2);
    IatHookPlan plan;
    check(!plan.valid());
    const std::array optional{IatHookBinding{"vkQueuePresentKHR", a, false}, IatHookBinding{"vkCreateBuffer", b, false}};
    const std::array baseline{IatHookBinding{"vkQueuePresentKHR", a, true}, IatHookBinding{"vkAcquireNextImageKHR", b, true}};
    check(plan.add(optional) && plan.add(baseline) && plan.valid());
    check(plan.bindings().size() == 3 && plan.bindings()[0].required && !plan.bindings()[1].required);
    check(plan.add(optional) && plan.bindings()[0].required);
    const IatHookBinding conflicting{"vkQueuePresentKHR", b, false};
    check(!plan.add({&conflicting, 1}) && !plan.valid() && !plan.add(baseline));
    for (const IatHookBinding invalid : {IatHookBinding{nullptr, a}, IatHookBinding{"", a}, IatHookBinding{"vkMissing", nullptr}}) {
        IatHookPlan rejected;
        check(!rejected.add({&invalid, 1}) && !rejected.valid());
    }
    IatHookPlan bounded;
    std::array<std::string, 257> names;
    for (size_t i = 0; i < names.size(); ++i) {
        names[i] = "vkTest" + std::to_string(i);
        const IatHookBinding binding{names[i].c_str(), a};
        check(bounded.add({&binding, 1}) == (i < 256));
    }
    check(!bounded.valid());
    std::cout << "IAT hook plan: merge, required coverage, conflicts and bounds passed\n";
}
