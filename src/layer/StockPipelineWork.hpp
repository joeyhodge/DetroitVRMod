#pragma once
#include <windows.h>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace detroitvr::atlas::prewarm {

// The compiler gate serializes lookups. Jobs, not this index, own pipeline
// lifetimes. When full, reclaim one expired key with bounded work rather
// than dropping every warm lookup in the middle of a camera change.
template<class Job,size_t Capacity=16384> class JobIndex {
    std::unordered_map<std::string,std::weak_ptr<Job>> slots;
    size_t cursor{};
public:
    std::shared_ptr<Job> find(const std::string& key) const {
        const auto i=slots.find(key);
        return i==slots.end() ? nullptr : i->second.lock();
    }
    void remember(std::string key,const std::shared_ptr<Job>& job) {
        if(slots.size()>=Capacity) {
            if(auto i=slots.find(key);i!=slots.end()) {
                if(i->second.expired()) i->second=job;
                return;
            }
            const auto buckets=slots.bucket_count();
            for(size_t n=0;n<8 && n<buckets;++n) {
                const auto b=cursor++%buckets;
                auto i=slots.begin(b);
                if(i!=slots.end(b) && i->second.expired()) {
                    slots.erase(i->first);
                    break;
                }
            }
            if(slots.size()>=Capacity) return; // The new job can still run unindexed.
        }
        slots.insert_or_assign(std::move(key),job);
    }
};

// A first bind can claim a queued recipe without draining the queue. A
// background callback encountering an already claimed recipe never waits.
enum class Start { Worker, Demand, Joined, Ready };
class Once {
    enum Phase : unsigned { Idle, Running, Done };
    std::atomic<unsigned> phase{Idle};
public:
    template<class Build> Start run(bool demand,Build&& build) noexcept {
        unsigned expected=Idle;
        if(phase.compare_exchange_strong(expected,Running)) {
            build();
            phase.store(Done,std::memory_order_release);
            phase.notify_all();
            return demand ? Start::Demand : Start::Worker;
        }
        if(demand && expected==Running) {
            phase.wait(Running,std::memory_order_acquire);
            return Start::Joined;
        }
        return Start::Ready;
    }
};

// Weak entries cancel unneeded work when the last original pipeline goes
// away. No callback uses the atlas mutex, even when releasing a dead job.
template<class Task,size_t Capacity=4096> class Queue {
    static_assert(Capacity>0);
    std::array<std::weak_ptr<Task>,Capacity> pending;
    std::mutex mutex;
    size_t head{},count{};
    unsigned active{},limit;
    PTP_WORK work{};
    static void CALLBACK consume(PTP_CALLBACK_INSTANCE,void* ctx,PTP_WORK) noexcept {
        auto& q=*static_cast<Queue*>(ctx);
        for(;;) {
            std::weak_ptr<Task> item;
            {
                std::lock_guard lock(q.mutex);
                if(!q.count) {--q.active;return;}
                item=std::move(q.pending[q.head]);
                q.head=(q.head+1)%Capacity;
                --q.count;
            }
            if(auto task=item.lock()) task->run(false);
        }
    }
public:
    explicit Queue(unsigned workers=2) :limit(workers) {
        if(limit) work=CreateThreadpoolWork(consume,this,nullptr);
    }
    ~Queue() {stop();}
    // A lone compile starts immediately. Launch a second worker only when
    // enough outstanding work can absorb the cost of driver contention.
    bool submit(const std::shared_ptr<Task>& task,size_t threshold=1,bool* helper=nullptr) noexcept {
        std::lock_guard lock(mutex);
        if(helper) *helper=false;
        if(!work || count==Capacity || !task) return false;
        pending[(head+count)%Capacity]=task;
        ++count;
        if(active<limit && (!active || count>=threshold)) {
            if(helper) *helper=active!=0;
            ++active;
            SubmitThreadpoolWork(work);
        }
        return true;
    }
    void stop() noexcept {
        PTP_WORK w{};
        {
            std::lock_guard lock(mutex);
            w=work;
            work=nullptr;
            count=0;
        }
        if(w) {
            WaitForThreadpoolWorkCallbacks(w,TRUE);
            CloseThreadpoolWork(w);
        }
    }
};
} // namespace detroitvr::atlas::prewarm
