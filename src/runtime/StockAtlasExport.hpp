#pragma once
#include <windows.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>

namespace detroitvr {
// Simulator diagnostics only. Enqueue/close run on the frame owner. Each
// callback has a private snapshot; it never touches a mapped WSI slot or
// needs a Vulkan, frame or transfer lock. Skip a sample rather than wait.
class StockAtlasExport {
    static constexpr size_t limit=32u<<20;
    struct Slot {
        std::atomic_bool busy{};
        PTP_WORK work{};
        std::filesystem::path file;
        std::unique_ptr<std::byte[]> pixels;
        size_t size{},capacity{};
        unsigned saved{},failed{};
        static void CALLBACK write(PTP_CALLBACK_INSTANCE,void* ctx,PTP_WORK) noexcept {
            auto& s=*static_cast<Slot*>(ctx);
            bool ok=false;
            try {
                std::ofstream stream(s.file,std::ios::binary);
                stream.write(reinterpret_cast<const char*>(s.pixels.get()),s.size);
                stream.close();
                ok=bool(stream);
            } catch(...) {}
            if(ok) ++s.saved;else ++s.failed;
            s.busy.store(false,std::memory_order_release);
        }
    };
    std::array<Slot,2> slots;
    unsigned skipped{};
public:
    ~StockAtlasExport() {close();}
    bool enqueue(std::filesystem::path file,const std::byte* data,size_t bytes) noexcept {
        if(data && bytes && bytes<=limit) for(auto& s:slots) {
            if(s.busy.load(std::memory_order_acquire)) continue;
            if(!s.work) s.work=CreateThreadpoolWork(Slot::write,&s,nullptr);
            if(!s.work) continue;
            try {
                if(bytes>s.capacity) {
                    s.pixels=std::make_unique_for_overwrite<std::byte[]>(bytes);
                    s.capacity=bytes;
                }
                s.file=std::move(file);
                s.size=bytes;
                std::memcpy(s.pixels.get(),data,bytes);
                s.busy.store(true,std::memory_order_release);
                SubmitThreadpoolWork(s.work);
                return true;
            } catch(...) {break;}
        }
        ++skipped;
        return false;
    }
    struct Result {unsigned saved{},failed{},skipped{};};
    Result close() noexcept {
        Result totals{0,0,skipped};
        skipped=0;
        for(auto& s:slots) if(s.work) {
            WaitForThreadpoolWorkCallbacks(s.work,FALSE);
            CloseThreadpoolWork(s.work);
            s.work=nullptr;
            s.pixels.reset();s.size=s.capacity=0;
            totals.saved+=s.saved;totals.failed+=s.failed;
            s.saved=s.failed=0;
        }
        return totals;
    }
};
} // namespace detroitvr
