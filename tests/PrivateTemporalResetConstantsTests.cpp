#include "common/PrivateTemporalResetConstants.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
using namespace detroitvr;
using E = PrivateTemporalResetConstantsError;
using D = PrivateTemporalResetDimensions;
using Bytes = std::array<std::byte, 496>;
unsigned checks = 0;
#define CHECK(x)                                                               \
  do {                                                                         \
    ++checks;                                                                  \
    if (!(x)) {                                                                \
      std::cerr << "line " << __LINE__ << " failed: " << #x << "\n";           \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)
template <class T> void put(Bytes &b, size_t at, T v) {
  std::memcpy(b.data() + at, &v, sizeof(v));
}
D dims(uint32_t w = 8, uint32_t h = 8) {
  D d;
  d.color = d.depth = d.motion = d.flags = {w, h};
  d.luminance = {1, 1};
  d.color_output = d.depth_output = d.speed_output = {w, h};
  d.contours_output = {(w + 1) / 2, (h + 1) / 2};
  d.groups = {(w + 7) / 8, (h + 7) / 8, 1};
  return d;
}
Bytes bytes(uint32_t w = 8, uint32_t h = 8, uint32_t x = 0, uint32_t y = 0,
            uint32_t rw = 0, uint32_t rh = 0) {
  if (!rw)
    rw = w;
  if (!rh)
    rh = h;
  Bytes b{};
  for (auto at : {272, 288})
    put(b, at, std::array<float, 4>{float(rw), float(rh), 1.f / rw, 1.f / rh});
  put(b, 304,
      std::array<int32_t, 4>{int32_t(x), int32_t(y), int32_t(w), int32_t(h)});
  put(b, 320, std::array<int32_t, 2>{int32_t(x + w - 1), int32_t(y + h - 1)});
  put(b, 336,
      std::array<float, 4>{float(x), float(y), float(x + w), float(y + h)});
  put(b, 416, 1.f);
  put(b, 420, .01f);
  put(b, 440, 1.f);
  put(b, 444, 1.f);
  return b;
}
int main() {
  auto b = bytes();
  auto d = dims();
  CHECK(validate_private_temporal_reset_constants(b, d));
  CHECK(validate_private_temporal_reset_constants(std::span{b}.first(495), d)
            .error == E::Size);
  for (auto at : {272, 276, 280, 284, 288, 292, 296, 300, 336, 340, 344, 348,
                  416, 420, 440, 444})
    for (auto value : {std::numeric_limits<float>::quiet_NaN(),
                       std::numeric_limits<float>::infinity(),
                       -std::numeric_limits<float>::infinity()}) {
      auto bad = b;
      put(bad, at, value);
      CHECK(!validate_private_temporal_reset_constants(bad, d));
    }
  for (auto at : {416, 420})
    for (float value : {0.f, -1.f}) {
      auto bad = b;
      put(bad, at, value);
      CHECK(!validate_private_temporal_reset_constants(bad, d));
    }
  for (auto at : {440, 444}) {
    auto bad = b;
    put(bad, at, 2.f);
    CHECK(validate_private_temporal_reset_constants(bad, d).error == E::Scale);
  }
  for (uint32_t w = 1; w <= 25; ++w)
    for (uint32_t h = 1; h <= 11; ++h) {
      auto r =
          validate_private_temporal_reset_constants(bytes(w, h), dims(w, h));
      CHECK(r);
      CHECK(r.covers_full_outputs);
    }
  for (auto lum :
       {PrivateTemporalResetExtent{0, 1}, PrivateTemporalResetExtent{1, 0},
        PrivateTemporalResetExtent{2, 1}, PrivateTemporalResetExtent{1, 2}}) {
    auto bad = d;
    bad.luminance = lum;
    CHECK(validate_private_temporal_reset_constants(b, bad).error ==
          E::Luminance);
  }
  {
    auto bad = d;
    bad.motion.width = 7;
    CHECK(!validate_private_temporal_reset_constants(b, bad));
    bad = d;
    bad.flags.height = 7;
    CHECK(!validate_private_temporal_reset_constants(b, bad));
  }
  for (auto field : {&D::color_output, &D::depth_output, &D::speed_output,
                     &D::contours_output}) {
    auto bad = d;
    (bad.*field).width = 1;
    CHECK(!validate_private_temporal_reset_constants(b, bad));
  }
  {
    auto bad = d;
    bad.groups[0] = 2;
    CHECK(validate_private_temporal_reset_constants(b, bad).error ==
          E::Dispatch);
    bad = d;
    bad.max_groups[0] = 0;
    CHECK(validate_private_temporal_reset_constants(b, bad).error ==
          E::Dispatch);
  }
  {
    auto crop = bytes(10, 8, 2, 0, 16, 8);
    auto cd = dims(16, 8);
    cd.groups = {2, 1, 1};
    CHECK(validate_private_temporal_reset_constants(crop, cd).error ==
          E::IncompleteImages);
    auto v = validate_private_temporal_reset_constants(
        crop, cd, PrivateTemporalResetCoverage::ViewportOnly);
    CHECK(v);
    CHECK(!v.covers_full_outputs);
    CHECK(v.width == 10 && v.x == 2);
  }
  for (auto v :
       {std::array<int32_t, 4>{-2, 0, 8, 8}, std::array<int32_t, 4>{1, 0, 6, 8},
        std::array<int32_t, 4>{0, 0, 0, 8}, std::array<int32_t, 4>{0, 0, 9, 8},
        std::array<int32_t, 4>{2147483646, 0, 8, 8}}) {
    auto bad = b;
    put(bad, 304, v);
    CHECK(!validate_private_temporal_reset_constants(bad, d));
  }
  {
    auto bad = b;
    put(bad, 320, int32_t(6));
    CHECK(validate_private_temporal_reset_constants(bad, d).error == E::Crop);
    bad = b;
    put(bad, 416, 2147483648.f);
    CHECK(validate_private_temporal_reset_constants(bad, d).error ==
          E::ContourThreshold);
  }
  {
    auto bad = b;
    for (auto at :
         {0,   64,  128, 192, 256, 328, 332, 352, 356, 360, 364, 368, 384, 400,
          424, 428, 432, 436, 448, 464, 468, 472, 476, 480, 484, 488, 492})
      put(bad, at, std::numeric_limits<float>::quiet_NaN());
    CHECK(validate_private_temporal_reset_constants(bad, d));
  }
  std::cout << checks << " constants checks passed; CPU only\n";
}
