#include "runtime/DeferredRuntimeStartup.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <latch>
#include <thread>

using detroitvr::DeferredRuntimeStartup;
using Phase = DeferredRuntimeStartup::Phase;

namespace {
bool handoff(bool succeeds) {
    DeferredRuntimeStartup gate;
    if (gate.ready() || gate.phase() != Phase::Idle) return false;

    std::atomic_uint claims{};
    {
        std::array<std::jthread, 8> presents;
        for (auto& present : presents) {
            present = std::jthread([&] { if (gate.try_begin()) ++claims; });
        }
    }
    if (claims != 1 || gate.phase() != Phase::Starting) return false;

    std::latch may_complete{1};
    unsigned initialized_handle{};
    std::jthread worker([&] {
        may_complete.wait();
        initialized_handle = 42;
        gate.complete(succeeds);
    });
    bool desktop_continued = true;
    for (unsigned present = 0; present < 256; ++present) {
        if (gate.ready() || gate.try_begin()) {
            desktop_continued = false;
            break;
        }
    }
    may_complete.count_down();
    while (gate.phase() == Phase::Starting) std::this_thread::yield();
    const auto expected = succeeds ? Phase::Ready : Phase::Failed;
    const bool safe_to_use = !gate.ready() || initialized_handle == 42;
    gate.complete(!succeeds); // A late completion cannot replace a terminal outcome.
    return desktop_continued && safe_to_use && gate.phase() == expected && !gate.try_begin();
}
}

int main() {
    if (!handoff(true) || !handoff(false)) return 1;
    std::puts("One startup worker, non-waiting desktop polls, and release/acquire runtime publication verified.");
    return 0;
}
