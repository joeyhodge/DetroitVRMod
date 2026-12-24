#pragma once

#include "PrivateCameraResources.hpp"

#include <functional>

namespace detroitvr {

// Opt-in audit and simulator queue experiment. No queue is submitted by the layer: it
// appends a signal to the game's own release and waits in its own stitch.
class StockTextureHandoff {
    using R=PrivateCameraResources;
    struct Ticket { R::ImageSlice image; VkQueue producer{}; uint32_t seed_mips{}; VkSemaphore signal{}; };
public:
    struct Counters {
        uint64_t submits{},unknown{},nonindependent{},seed_matches{},seed_blocked{},release_matches{},
            release_blocked{},missing_seed{},signals_planned{},waits_planned{},accepted_waits{},failed{};
        bool poisoned{};
    };
    struct Plan {
        std::optional<Ticket> seed, release;
        std::vector<VkSemaphore> used;
        std::vector<VkSubmitInfo> headers;
        std::vector<R::SubmitBatch> synchronization;
        const VkSubmitInfo* data(const VkSubmitInfo* original) const noexcept {
            return headers.empty() ? original : headers.data();
        }
        void use_synchronization(R::Submission&) noexcept;
    };

    Plan prepare(const R::Submission*,VkQueue,std::span<const VkSubmitInfo>,
        const std::function<VkSemaphore()>& create);
    void complete(const Plan&,bool accepted) noexcept;
    void retire(const std::function<void(VkSemaphore)>& destroy) noexcept;
    void unrelated_queue_operation(VkQueue);
    Counters counters() const noexcept { auto out=m_counters;out.poisoned=m_poisoned;return out; }

private:
    static bool texture(const R::ImageSlice&);
    static bool same(const R::ImageSlice&,const R::ImageSlice&);
    static std::optional<Ticket> seed(const R::Submission&);
    static std::optional<R::ImageSlice> release(const R::Submission&);
    static const R::ImageSlice* stitch(const R::Submission&,size_t ordinal,uint32_t seed_mips);
    std::map<VkImage,Ticket> m_tickets;
    std::map<VkQueue,bool> m_wait_free;
    // Never recycle a possibly in-flight semaphore. The game's device
    // teardown already requires all uses of these app submissions to finish.
    std::array<VkSemaphore,4096> m_owned{};
    size_t m_owned_count{};
    bool m_poisoned{};
    Counters m_counters{};
};

} // namespace detroitvr
