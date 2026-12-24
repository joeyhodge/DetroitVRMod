#include "common/QuanticCameraPacket.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr::stereo;

namespace {
using Bytes = std::vector<std::byte>;
void require(bool value, const char* message) {
    if (!value) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}
void put(Bytes& bytes, std::size_t offset, const glm::mat4& value) {
    std::memcpy(bytes.data() + offset, glm::value_ptr(value), 64);
}
glm::mat4 get(const Bytes& bytes, std::size_t offset) {
    Matrix4 value{};
    std::memcpy(value.data(), bytes.data() + offset, 64);
    return glm::make_mat4(value.data());
}
Bytes packet_fixture() {
    Bytes packet(kQuanticCameraPacketSize);
    const auto v = glm::inverse(glm::translate(glm::mat4{1}, {11.7f, 1.5f, 0.5f}) *
        glm::rotate(glm::mat4{1}, 0.4f, glm::vec3{0, 1, 0}));
    const auto pv = glm::inverse(glm::translate(glm::mat4{1}, {11.5f, 1.6f, 0.55f}) *
        glm::rotate(glm::mat4{1}, 0.38f, glm::vec3{0, 1, 0}));
    glm::mat4 p{0};
    p[0][0] = 1.428f; p[1][1] = 2.539f; p[2][3] = -1; p[3][2] = 0.1f;
    auto pp = p; pp[0][0] = 1.44f;
    auto jp = p; jp[2][0] = -0.004f; jp[2][1] = -0.007f;
    auto pjp = pp; pjp[2][0] = 0.003f; pjp[2][1] = -0.002f;
    for (const auto& [offset, value] : std::array<std::pair<std::size_t, glm::mat4>, 17>{{
        {0x50, p}, {0xD0, p}, {0x110, jp}, {0x190, pp}, {0x210, pjp}, {0x290, v}, {0x310, v},
        {0x350, pv}, {0x3D0, glm::mat4{1}}, {0x410, p * v}, {0x490, pp * pv},
        {0x510, glm::inverse(v)}, {0x590, glm::inverse(p * v)}, {0x610, jp * v},
        {0x690, glm::inverse(jp * v)}, {0x710, pjp * pv}, {0x2D0, glm::mat4{0}}}}) put(packet, offset, value);
    return packet;
}
Bytes pass_fixture(const Bytes& packet, bool jittered) {
    Bytes pass(4096, std::byte{0xCD});
    const std::pair<std::size_t, std::size_t> copies[]{{0, jittered ? 0x610U : 0x410U},
        {64, 0x410}, {128, 0x290}, {192, 0x510}, {256, 0x110},
        {640, jittered ? 0x710U : 0x490U}, {704, 0x490}, {768, 0x350}, {896, 0x210},
        {1280, jittered ? 0x110U : 0x50U}, {1408, 0x50}, {1536, jittered ? 0x690U : 0x590U}};
    for (const auto& [destination, source] : copies) put(pass, destination, get(packet, source));
    put(pass, 832, glm::inverse(get(packet, 0x350)));
    put(pass, 448, glm::mat4{0});
    auto direction = get(packet, 0x510)[2], position = get(packet, 0x510)[3];
    direction.w = 0; position.w = 1;
    std::memcpy(pass.data() + 1664, glm::value_ptr(direction), 16);
    std::memcpy(pass.data() + 1696, glm::value_ptr(position), 16);
    return pass;
}
Bytes viewport_fixture(const Bytes& packet, bool jittered) {
    Bytes viewport(kQuanticViewportStride, std::byte{0xCD});
    put(viewport, 0, get(packet, jittered ? 0x610 : 0x410));
    put(viewport, 128, get(packet, jittered ? 0x710 : 0x490));
    put(viewport, 256, get(packet, 0x290));
    put(viewport, 320, glm::mat4{0});
    return viewport;
}
bool equal(const AuthoredCamera& a, const AuthoredCamera& b) {
    return a.view == b.view && a.projection == b.projection && a.jitter_ndc == b.jitter_ndc;
}
Bytes read_exact(const std::filesystem::path& path, std::size_t size) {
    require(std::filesystem::file_size(path) == size, "oracle fixture extent");
    std::ifstream stream(path, std::ios::binary);
    Bytes data(size);
    require(static_cast<bool>(stream.read(reinterpret_cast<char*>(data.data()), size)), "oracle fixture read");
    return data;
}
void external_fixtures(const std::filesystem::path& root) {
    // This explicit offline input is not an automatic dependency on game files.
    std::ifstream cases(root / "cases.txt");
    require(cases.good(), "oracle case index");
    std::string name, line, extra;
    unsigned count{};
    int branch{};
    while (std::getline(cases, line)) {
        std::istringstream record(line);
        require(static_cast<bool>(record >> name >> branch) && !(record >> extra), "complete oracle case index row");
        require(++count <= 512 && name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") ==
            std::string::npos && (branch == 0 || branch == 1), "bounded oracle case name/branch");
        const auto packet = read_exact(root / (name + ".packet.bin"), kQuanticCameraPacketSize);
        const auto pass = read_exact(root / (name + ".pass.bin"), kQuanticPassCameraPrefix);
        const auto projection = branch ? QuanticPacketProjection::Jittered : QuanticPacketProjection::Unjittered;
        const auto result = match_quantic_packet_pass(packet, pass, projection);
        if (result != QuanticPacketResult::Matched) std::cerr << name << " result=" << static_cast<int>(result) << '\n';
        require(result == QuanticPacketResult::Matched, "original CPU packer output agrees with C++ packet decoder");
    }
    require(cases.eof() && count != 0, "complete nonempty oracle case index");
    std::cout << "Original CPU packer cases validated: " << count << '\n';
}
} // namespace

int main(int argc, char** argv) {
    const auto packet = packet_fixture();
    const auto original = packet;
    AuthoredCamera authored{};
    require(decode_quantic_camera_packet(packet, authored) == QuanticPacketResult::Matched, "coherent CPU packet decoded");
    {
        auto far=packet;
        const auto v=glm::translate(glm::mat4{1},{-240.0f,0.0f,0.0f});
        put(far,0x290,v);put(far,0x510,glm::inverse(v));
        for(const auto branch:{0u,1u}) {
            const auto p=get(far,branch ? 0x110 : 0x50);
            const auto vp=p*v;
            auto inv=glm::inverse(v)*glm::inverse(p);
            inv[2][0]=std::nextafter(inv[2][0],0.0f); // one float ULP in a cancelling term
            require(std::abs((vp*inv)[2][0])>0.0002f,"exercise translated inverse cancellation");
            put(far,branch ? 0x610 : 0x410,vp);
            put(far,branch ? 0x690 : 0x590,inv);
        }
        AuthoredCamera check{};
        require(decode_quantic_camera_packet(far,check)==QuanticPacketResult::Matched,
            "one ULP on a translated far camera must not discard the eye");
        auto wrong=get(far,0x690);
        wrong[0][0]+=0.0004f;
        put(far,0x690,wrong);
        require(decode_quantic_camera_packet(far,check)==QuanticPacketResult::Inconsistent,
            "large translation cannot widen unrelated inverse terms");
    }
    for (const bool jittered : {false, true}) {
        const auto projection = jittered ? QuanticPacketProjection::Jittered : QuanticPacketProjection::Unjittered;
        const auto other = jittered ? QuanticPacketProjection::Unjittered : QuanticPacketProjection::Jittered;
        const auto pass = pass_fixture(packet, jittered), viewport = viewport_fixture(packet, jittered);
        require(match_quantic_packet_pass(packet, pass, projection) == QuanticPacketResult::Matched, "S_PASS branch correspondence");
        require(match_quantic_packet_viewport(packet, viewport, projection) == QuanticPacketResult::Matched, "viewport branch correspondence");
        require(match_quantic_packet_pass(packet, pass, other) == QuanticPacketResult::WrongOutput, "reject wrong S_PASS branch");
        require(match_quantic_packet_viewport(packet, viewport, other) == QuanticPacketResult::WrongOutput, "reject wrong viewport branch");
        for (const auto offset : {0U, 64U, 128U, 192U, 256U, 448U, 640U, 704U, 768U, 832U, 896U, 1280U, 1408U, 1536U}) {
            auto wrong = pass;
            auto m = get(wrong, offset); m[0][0] += 0.05f; put(wrong, offset, m);
            require(match_quantic_packet_pass(packet, wrong, projection) == QuanticPacketResult::WrongOutput, "reject mismatched direct-pass camera/history");
        }
        for (const auto offset : {1664U, 1696U}) {
            auto wrong = pass;
            const float nan = std::numeric_limits<float>::quiet_NaN();
            std::memcpy(wrong.data() + offset, &nan, sizeof(nan));
            require(match_quantic_packet_pass(packet, wrong, projection) == QuanticPacketResult::WrongOutput, "reject invalid camera vector");
        }
        for (const auto offset : {0U, 128U, 256U, 320U}) {
            auto wrong = viewport;
            put(wrong, offset, glm::mat4{1});
            require(match_quantic_packet_viewport(packet, wrong, projection) == QuanticPacketResult::WrongOutput, "reject mismatched generated-camera record");
        }
        auto pass_padding = pass, viewport_padding = viewport;
        std::fill(pass_padding.begin() + 1712, pass_padding.end(), std::byte{0xA5});
        std::fill(viewport_padding.begin() + 384, viewport_padding.end(), std::byte{0xA5});
        require(match_quantic_packet_pass(packet, pass_padding, projection) == QuanticPacketResult::Matched &&
            match_quantic_packet_viewport(packet, viewport_padding, projection) == QuanticPacketResult::Matched,
            "unused bytes and non-camera tails do not become ownership evidence");
        require(match_quantic_packet_pass(packet, std::span(pass).first(1727), projection) == QuanticPacketResult::InvalidExtent &&
            match_quantic_packet_viewport(packet, std::span(viewport).first(399), projection) == QuanticPacketResult::InvalidExtent,
            "reject truncated GPU blocks");
        require(match_quantic_packet_pass(packet, pass, static_cast<QuanticPacketProjection>(2)) == QuanticPacketResult::Unsupported,
            "reject unknown producer branch");
    }
    for (const auto offset : {0x50U, 0x110U, 0x190U, 0x210U, 0x290U, 0x350U, 0x410U, 0x490U, 0x510U, 0x590U, 0x610U, 0x690U, 0x710U}) {
        auto wrong = packet;
        auto m = get(wrong, offset); m[0][0] += 0.2f; put(wrong, offset, m);
        auto sentinel = authored;
        require(decode_quantic_camera_packet(wrong, sentinel) == QuanticPacketResult::Inconsistent && equal(sentinel, authored),
            "reject inconsistent packet atomically");
        m[0][0] = std::numeric_limits<float>::quiet_NaN(); put(wrong, offset, m);
        require(decode_quantic_camera_packet(wrong, sentinel) == QuanticPacketResult::Inconsistent && equal(sentinel, authored),
            "reject non-finite packet atomically");
    }
    auto bad = packet;
    bad[0x4B] = std::byte{1};
    auto sentinel = authored;
    require(decode_quantic_camera_packet(bad, sentinel) == QuanticPacketResult::Dirty && equal(sentinel, authored), "do not accept unresolved derived matrices");
    for (const auto offset : {0x2D0U, 0x3D0U}) {
        bad = packet; put(bad, offset, glm::mat4{2});
        require(decode_quantic_camera_packet(bad, sentinel) == QuanticPacketResult::Unsupported && equal(sentinel, authored), "reject unproven stereo/postprojection packet");
    }
    require(decode_quantic_camera_packet(std::span(packet).first(packet.size() - 1), sentinel) == QuanticPacketResult::InvalidExtent &&
        equal(sentinel, authored), "reject short packet without publishing");
    bad = packet; bad.push_back(std::byte{0});
    require(decode_quantic_camera_packet(bad, sentinel) == QuanticPacketResult::InvalidExtent, "reject guessed packet extent");
    require(packet == original, "all packet validation is read-only");
    QuanticPacketSource source{}, copied{};
    require(decode_quantic_packet_source(packet, source) == QuanticPacketResult::Matched,
        "named frontend source decoded");
    auto deferred = packet;
    deferred[0x4B] = std::byte{1};
    // Reused arena bytes need not contain current derived matrices yet.
    for (const auto at : {0x410U, 0x490U, 0x510U, 0x590U, 0x610U, 0x690U, 0x710U})
        put(deferred, at, glm::mat4{std::numeric_limits<float>::quiet_NaN()});
    deferred[0x20] = std::byte{0xCC}; // Different per-packet timing is not a different camera.
    require(decode_quantic_packet_source(deferred, copied) == QuanticPacketResult::Matched &&
        same_quantic_packet_source(source, copied), "lazy caches do not break source continuity");
    require(decode_quantic_camera_packet(deferred, authored) == QuanticPacketResult::Dirty,
        "source continuity never admits dirty derived output");
    auto other_frame = deferred; other_frame[0x28] = std::byte{1};
    require(decode_quantic_packet_source(other_frame, copied) == QuanticPacketResult::Matched &&
        !same_quantic_packet_source(source, copied), "stationary camera on another CPU frame is not the same source");
    for (const auto at : {0x50U, 0x110U, 0x190U, 0x210U, 0x290U, 0x350U}) {
        auto corrupt = deferred;
        auto m = get(corrupt, at); m[0][0] = std::numeric_limits<float>::quiet_NaN(); put(corrupt, at, m);
        copied = source;
        require(decode_quantic_packet_source(corrupt, copied) == QuanticPacketResult::Inconsistent &&
            same_quantic_packet_source(source, copied), "invalid authored input rejects atomically");
    }
    deferred[0x4B] = std::byte{2};
    require(decode_quantic_packet_source(deferred, copied) == QuanticPacketResult::Unsupported,
        "unknown dirty flag is not a lazy-source exception");
    if (argc == 2) external_fixtures(argv[1]);
    else require(argc == 1, "usage: QuanticCameraPacketTests [ORACLE_FIXTURE_DIR]");
    std::cout << "CPU packet layout, branches, corruption and atomic rejection tests passed\n";
}
