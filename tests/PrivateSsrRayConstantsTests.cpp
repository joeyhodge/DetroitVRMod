#include "common/PrivateSsrRayConstants.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>

using namespace detroitvr;
using stereo::Matrix4;
using Block = PrivateSsrRayConstants;

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while (0)

template<typename T> void put(Block& b, size_t at, const T& value) {
    std::memcpy(b.data() + at, &value, sizeof(T));
}
template<typename T> T get(const Block& b, size_t at) {
    T value{};
    std::memcpy(&value, b.data() + at, sizeof(T));
    return value;
}

constexpr Matrix4 identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

void check_inverse(const Matrix4& p, const Matrix4& inv) {
    for (int c{}; c < 4; ++c) for (int r{}; r < 4; ++r) {
        double v{};
        for (int k{}; k < 4; ++k) v += double(p[k*4+r]) * inv[c*4+k];
        CHECK(std::abs(v - double(r == c)) < 2e-6);
    }
}

Block make_source() {
    Block source{};
    source.fill(std::byte{0x7b});
    put(source, 0, Matrix4{2,0,0,0, 0,4,0,0, .25f,-.5f,.001f,-1, 0,0,.25f,0});
    put(source, 256, Matrix4{.5f,0,0,0, 0,.25f,0,0, 0,0,0,4, .125f,-.125f,-1,.004f});
    put(source, 808, std::array{0u,0u});
    put(source, 816, std::array{1920u,1080u});
    put(source, 832, std::array{960u,540u});
    put(source, 872, std::array{960u,540u});
    for (auto at : {856,928}) put(source, at, 1u);
    for (auto at : {972,984}) put(source, at, 0u);
    return source;
}

int main(int argc, char** argv) {
    Block source = make_source();
    if (argc > 1) {
        CHECK(argc == 2 || argc == 4 || argc == 5);
        std::ifstream input(argv[1], std::ios::binary);
        CHECK(input.read(reinterpret_cast<char*>(source.data()), source.size()));
        CHECK(input.peek() == std::char_traits<char>::eof());
    }
    auto p = get<Matrix4>(source, 0);
    auto eye = p;
    eye[0] *= .85f; eye[5] *= 1.05f; eye[8] -= .1f; eye[9] += .08f;
    Block reset{};
    CHECK(prepare_private_ssr_ray_reset(source, p, eye, reset));
    for (auto at : {0,128,640}) CHECK(get<Matrix4>(reset, at) == eye);
    CHECK(get<Matrix4>(reset, 512) == identity);
    CHECK(get<Matrix4>(reset, 256) == get<Matrix4>(reset, 384));
    check_inverse(eye, get<Matrix4>(reset, 256));
    for (size_t i{}; i < source.size(); ++i)
        if (i >= 768 || i % 128 >= 64) CHECK(source[i] == reset[i]);
    auto stale = source;
    for (auto at : {128,384,512,640}) {
        auto previous = identity;
        previous[12] = -1.f;
        put(stale, at, previous);
    }
    Block rebuilt{};
    CHECK(prepare_private_ssr_ray_reset(stale, p, eye, rebuilt));
    CHECK(rebuilt == reset);
    if (argc >= 4) {
        auto save = [](const char* filename, const Block& bytes) {
            std::ofstream file(filename, std::ios::binary);
            CHECK(file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        };
        save(argv[2], reset);
        eye[8] += .2f;
        CHECK(prepare_private_ssr_ray_reset(source, p, eye, rebuilt));
        save(argv[3], rebuilt);
        if (argc == 5) {
            CHECK(prepare_private_ssr_ray_reset(source, p, p, rebuilt));
            save(argv[4], rebuilt);
        }
    }
    const auto reject = [&](auto bytes, auto authored, auto applied) {
        auto out = reset;
        CHECK(!prepare_private_ssr_ray_reset(bytes, authored, applied, out));
        CHECK(out == reset);
    };
    reject(std::span{source}.first(1007), p, eye);
    for (auto at : {808,816,832,856,872,928,972,984}) {
        auto bad = source;
        put(bad, at, 2u);
        reject(std::span{bad}, p, eye);
    }
    auto bad = source;
    put(bad, 256, 0.f);
    reject(std::span{bad}, p, eye);
    auto other = p;
    other[8] += .001f;
    reject(std::span{source}, other, eye);
    for (const auto index : {2,10,11,12,14}) {
        auto wrong = eye;
        wrong[index] += .01f;
        reject(std::span{source}, p, wrong);
    }
    for (auto scale : {-1.f, 0.f, std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::quiet_NaN()}) {
        auto wrong = eye;
        wrong[5] = scale;
        reject(std::span{source}, p, wrong);
    }
}
