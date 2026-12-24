#pragma once

#include "shaders/generated/QuanticIndexedMatrixReaders.hpp"

#include <array>

namespace detroitvr {

// Steam RenderDoc frame 9501, checked by VerifyDetroitGeometryReaders.py
// with indexed_abi and SPIR-V validation. Never extend the production list
// on the strength of a geometry-only comparison.
inline constexpr QuanticIndexedMatrixPin kStockGeometrySteamPins[]{
    {12492, "5f4c99fec7fde2eefb4a1beba6ff2b2acbac576f6b4e37126e3f0c7e08045ebd"},
    {13408, "635d28fe90872995809c2feaeba0891653342930e566add4e473d99b09146ebe"},
    {13600, "3007d3bdff4f8475ba88d49a0ae73a31bf2d2cb9eb986cb6c2838bc03f920bf9"},
    {14628, "49eb44353d19093501ef7fbf441d32bd597acc2d55bf401647b8e700ec7c87aa"},
    {15520, "8007029bf776a190d049b818ba878c3d1b1138f86addeafbe706ffc2a4018fbc"},
    {15520, "aa2368e170d7f2df9fb47fbf708a508ccacb5547b2bb92115bbb2f6fde2f9dfc"},
    {15572, "0380dc06910b1659af022a145018efdd97f19d0fecfc471a25d9b4aa10cee6f1"},
    {15672, "827ddd9a818672fcb957480b0f3ce4106cb49255bb6a7a60c12faa95b890f801"},
    {15704, "97398be5fddcaec7461c1af6465db1293f8a5a3cb67b7b04bcaf7a4205a263c9"},
    {15816, "e951d387d9f00ee54b4aad7423d64b2e2c9afa4e9978f1b9319e23d0fa029ec0"},
    {15836, "2113fc21e1254371e1cfeb318554001aa0d26fa4f276b7636998cdb24db22687"},
    {15856, "19ccf258dcbf940102087953fba40c7b0330909536ef3b84c04a6e2ae15eddf6"},
    {15864, "1b76d720648743c7dcdd6448dc75bb44ab1057ad0f4982be161658d86eefeefe"},
    {15952, "04a59287d98a449be0851604891b4f8d529d3c55a3b486a1a0bcc0fa8fb2a437"},
    {16000, "914415bec7f447423a39166e9c3c90345763fd1c5c6b36618402e75e46fe8cd9"},
    {16028, "09267d47c0d4828b03b700b2ed43c33e87bdcbcde1abb604686a2118a3170e1b"},
    {16056, "4fe4320ef9e42890795431c48636f79f4d17552c39cb8990aabea06929b33fca"},
    {16068, "313db1baeba2b50e8682ae4c31391a38a60da1b42e0d47e389682614ad28cf98"},
    {16104, "c8e864ca5f334f429a3819cc6090c4c1e66b6033a63878508c118484f23073da"},
    {16188, "4e2795e0057ad9b186d4eb020c407d61a97205e9dada6881033a8c488f724a66"},
    {16192, "54585b405f13bdf98f12442b97d468d9066e884d16c534a54930decc50abd6fd"},
    {16240, "3bae3bac30e88d7ec4ae73c5c0d209de62a69dfc9e0b60ca42012cff6daeca0f"},
    {16248, "3cf60627ae2b6d31b8dee5bb8ca4c7b5422e19223a3316af08eae5231a28cad3"},
    {16364, "6e563c98d81dcaff1f5260f761bbf62e81a4401e9d65d84256db1c33fc9b30c2"},
    {16452, "92d58e5f4017e962b02de2802c43bd29845531354ab1c8ae06172f4856637653"},
    {16468, "1fe218d1619d06be100aae786f5d86c6d0c78e429b645086e6e585fccb55cc90"},
    {16476, "7d333a9c4ee94945a08b2dc8c8e647dc187897c2b50ceb8adf241dae4eb74a48"},
    {16508, "922c3d4564a9a4b0e84ab7204efd96272b5eda93d92935270d69db76777074fe"},
    {16620, "7b403cfb70ce96ad6ee6a6647f508a3a69f0812baa20472cfe5e67e58b7da3bb"},
    {17016, "7c29e288434091d57d2e722ff71e97f6e53d8d8d13b2ad9d00ca997016f5172c"},
    {17188, "ebc7a1b3c35244ba90ed4719538a73e9da5fc63b9234f3399f8b105a57b733cd"},
};

// Submitted in The Hostage, verified against Steam ShaderCode.bin.
// Excludes the later B13 lighting variants: their control flow does not
// pass SPIR-V validation, even though the Position dataflow looks similar.
inline constexpr QuanticIndexedMatrixPin kStockHallwayClothPins[]{
    {12300, "b971f475e149e2ba6c81c6286aa983a2b6c6964262dee02215673a1b5eb61970"},
    {12564, "b219724f1aef89cbc042f48b8fb7b8a0165d6a7a92b7784f72267e5b17f2e80b"},
    {13148, "fddd6d19463dba79402f0107c6295a56f722f92a6e380748770ea4f053d20c94"},
    {13308, "f1d70d6ff6657ca1c528a875f22b9de7bfb4579ba08bb97ecc17908ddfccd6c5"},
};

constexpr bool stock_geometry_pin(const auto& pins,size_t bytes,const std::array<unsigned char,32>& digest) {
    constexpr std::string_view hex="0123456789abcdef";
    for(const auto& pin:pins) {
        if(pin.bytes>bytes) break;
        if(pin.bytes!=bytes || pin.sha256.size()!=64) continue;
        size_t i{};
        for(;i<digest.size();++i)
            if(pin.sha256[2*i]!=hex[digest[i]>>4] || pin.sha256[2*i+1]!=hex[digest[i]&15]) break;
        if(i==digest.size()) return true;
    }
    return false;
}

constexpr bool stock_geometry_steam_module(size_t bytes,const std::array<unsigned char,32>& digest) {
    return stock_geometry_pin(kStockGeometrySteamPins,bytes,digest);
}

} // namespace detroitvr
