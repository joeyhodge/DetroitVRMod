#include "common/QuanticExecutableIdentity.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main() {
    using namespace detroitvr;
    static_assert(kQuanticExecutableHashes.size() == 2);
    static_assert(known_quantic_executable_hash(kQuanticExecutableHashes[0]));
    static_assert(known_quantic_executable_hash(kQuanticExecutableHashes[1]));
    for (const auto accepted : kQuanticExecutableHashes) {
        for (size_t i{}; i < accepted.size(); ++i) {
            auto changed = std::string(accepted);
            changed[i] = changed[i] == '0' ? '1' : '0';
            if (known_quantic_executable_hash(changed)) return EXIT_FAILURE;
        }
        if (known_quantic_executable_hash(accepted.substr(1)) ||
            known_quantic_executable_hash(std::string(accepted) + "0")) return EXIT_FAILURE;
    }
    if (known_quantic_executable_hash("") || known_quantic_executable_hash(std::string(64, '0')))
        return EXIT_FAILURE;
    std::cout << "Exact native executable identity allowlist passed (no hook/game execution).\n";
    return EXIT_SUCCESS;
}
