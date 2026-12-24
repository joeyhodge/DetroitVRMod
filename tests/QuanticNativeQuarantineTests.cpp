#include "common/Log.hpp"
#include "engine/QuanticCoherentStereoBridge.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {
std::atomic_uint warnings{};
std::atomic_uint unexpected_logs{};
std::string last_message;

void require(bool value, const char* message) {
    if (!value) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}
} // namespace

namespace detroitvr::log {
// Link the actual activation gate without the game, SafetyHook, or a runtime.
void write(Level level, std::string_view message) {
    if (level != Level::Warning) {
        ++unexpected_logs;
    }
    if (warnings.fetch_add(1) == 0) {
        last_message = message;
    }
}
} // namespace detroitvr::log

int main() {
    detroitvr::QuanticCoherentStereoBridge bridge;
    require(!bridge.lifecycle_active() && !bridge.coherent(), "initial gate closed");
    for (int n = 0; n < 100; ++n) {
        bridge.configure(false);
    }
    require(warnings == 0, "disabled mode must not log or activate");

    std::vector<std::thread> callers;
    for (int t = 0; t < 16; ++t) {
        callers.emplace_back([&] {
            for (int n = 0; n < 100; ++n) {
                bridge.configure(true);
                require(!bridge.lifecycle_active(), "native activation stays blocked");
                require(!bridge.coherent(), "no false stereo-pair proof");
            }
        });
    }
    for (auto& caller : callers) {
        caller.join();
    }
    require(warnings == 1 && unexpected_logs == 0, "one warning, not per-frame spam");
    require(last_message.find("native-activation-blocked") != std::string::npos,
        "explicit quarantine status");
    require(last_message.find("engine_mutations=disabled hooks=disabled stereo_ready=0") != std::string::npos,
        "no misleading activation or stereo-ready claim");
    require(last_message.find("not stereoscopic gameplay") != std::string::npos,
        "mono fallback must not be advertised as working VR");
    bridge.configure(false);
    bridge.configure(true);
    require(warnings == 1 && !bridge.lifecycle_active() && !bridge.coherent(),
        "reconfiguration cannot bypass quarantine");
    std::cout << "Quantic native activation quarantine checks passed\n";
    return EXIT_SUCCESS;
}
