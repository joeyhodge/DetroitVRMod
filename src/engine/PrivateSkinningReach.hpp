#pragma once

#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <optional>
#include <string_view>

namespace detroitvr::PrivateSkinningReach {

struct Pin {size_t bytes;std::string_view hash;};
inline constexpr std::array<Pin,6> pins{{
    {12584,"9fb7303f29209653e4d54615aa217a34f13bb379be30de66f286f00058a5f4ac"},
    {14220,"bbcc5a08f9b82c486a0fa11ae1e9ac7dc901cfd7410955c5239df3176cdb7fb5"},
    {16260,"422bda8be628ea9d685435ae3a4052f60bfc5cba025dc224dfe2126a559dc90f"},
    {16324,"8ab480cd5c1a62b249cd304bf3c7251ebb896bffef8e9333c6a371befbea7f9a"},
    {17960,"cbfe3dd048904af723f8990976b12cace6927fac3039df2a4f78806ffbde12ff"},
    {20000,"8debfd79b7af00c0c6c310887a4a824652ff6ae7452061fbdb0c09097c98821d"}
}};
using Group=std::array<uint32_t,4>;
using Row=std::array<uint32_t,16>;
inline constexpr uint32_t max_dispatch_groups=16384;

// Monotonic membership for the lifetime of a diagnostic device. A collision
// only takes the normal locked observer path; it cannot drop a tracked write.
class SetFilter {
    static constexpr uint32_t mask=(1u<<16)-1;
    std::array<std::atomic_uint64_t,(mask+1)/64> words{};
    static uint64_t mix(uint64_t v) noexcept {
        v=(v^(v>>30))*0xbf58476d1ce4e5b9ull;
        v=(v^(v>>27))*0x94d049bb133111ebull;
        return v^(v>>31);
    }
public:
    void reset() noexcept {for(auto& word:words) word.store(0,std::memory_order_relaxed);}
    void add(uint64_t handle) noexcept {
        const auto hash=mix(handle);
        for(const auto bit:{uint32_t(hash)&mask,uint32_t(hash>>32)&mask})
            words[bit/64].fetch_or(uint64_t{1}<<(bit%64),std::memory_order_release);
    }
    bool could_contain(uint64_t handle) const noexcept {
        const auto hash=mix(handle);
        for(const auto bit:{uint32_t(hash)&mask,uint32_t(hash>>32)&mask})
            if(!(words[bit/64].load(std::memory_order_acquire)&(uint64_t{1}<<(bit%64)))) return false;
        return true;
    }
};
struct Result {
    std::bitset<1000> required_b25,possible_b25;
    uint32_t active_groups{},rows{};
};

// Bounds derived from sh490-sh495, not a generic bindless declaration.
// B29[x].x packs the B24 row and first group; .w is the live vertex count.
// B25 is selected by row fields 0, 3 and 7. The chunk choice for field 7
// depends on other inputs, so the optional slots form a conservative superset.
template<class ReadGroup,class ReadRow>
std::optional<Result> inspect(uint32_t groups,ReadGroup read_group,ReadRow read_row) {
    if(!groups || groups>max_dispatch_groups) return {};
    std::bitset<4096> visited;
    Result result;
    for(uint32_t group_index{};group_index<groups;++group_index) {
        Group group{};
        if(!read_group(group_index,group)) return {};
        const auto first=group[0]&0xfffffu;
        if(group_index<first) return {};
        if((group_index-first)*64>=group[3]) continue;
        ++result.active_groups;
        const auto row_index=group[0]>>20;
        if(visited.test(row_index)) continue;
        visited.set(row_index);
        Row row{};
        if(!read_row(row_index,row) || row[0]>=result.required_b25.size()) return {};
        ++result.rows;
        result.required_b25.set(row[0]);result.possible_b25.set(row[0]);
        if(row[10]) {
            if(row[3]>=result.possible_b25.size() || row[7]>=result.possible_b25.size()) return {};
            result.possible_b25.set(row[3]);result.possible_b25.set(row[7]);
        }
    }
    return result;
}
}
