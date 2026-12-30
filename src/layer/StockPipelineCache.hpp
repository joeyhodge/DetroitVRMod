#pragma once
#include <windows.h>
#include <vulkan/vulkan.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

namespace detroitvr::atlas {

// Only driver-produced data belongs here. Never deserialize Vulkan handles,
// shader source, game object pointers or the game's own VkPipelineCache.bin.
struct PipelineSeed {
    static constexpr uint32_t maxBytes=48u<<20;
    struct Header {
        uint32_t magic=0x44565231,version=1,driver{},bytes{};
        uint64_t checksum{};
    };
    static_assert(sizeof(Header)==24);
    static uint64_t checksum(std::span<const uint8_t> data) noexcept {
        uint64_t value=14695981039346656037ull;
        for(auto b:data) value=(value^b)*1099511628211ull;
        return value;
    }
    static bool compatible(const VkPhysicalDeviceProperties& p,std::span<const uint8_t> data) noexcept {
        VkPipelineCacheHeaderVersionOne h{};
        if(data.size()<=sizeof h || data.size()>maxBytes) return false;
        std::memcpy(&h,data.data(),sizeof h);
        return h.headerSize==sizeof h && h.headerVersion==VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
            h.vendorID==p.vendorID && h.deviceID==p.deviceID &&
            !std::memcmp(h.pipelineCacheUUID,p.pipelineCacheUUID,VK_UUID_SIZE);
    }
    static std::vector<uint8_t> load(const std::filesystem::path& path,const VkPhysicalDeviceProperties& p) {
        Header h{};
        std::ifstream in(path,std::ios::binary|std::ios::ate);
        const auto size=in.tellg();
        if(size<=std::streamoff(sizeof h) || size>std::streamoff(maxBytes+sizeof h) ||
           !in.seekg(0).read(reinterpret_cast<char*>(&h),sizeof h) ||
           h.magic!=Header{}.magic || h.version!=Header{}.version || h.driver!=p.driverVersion ||
           size!=std::streamoff(sizeof h+h.bytes)) return {};
        std::vector<uint8_t> data(h.bytes);
        if(!in.read(reinterpret_cast<char*>(data.data()),h.bytes) ||
           !compatible(p,data) || checksum(data)!=h.checksum) return {};
        return data;
    }
    static bool save(const std::filesystem::path& path,const VkPhysicalDeviceProperties& p,
                     std::span<const uint8_t> data) {
        if(!compatible(p,data)) return false;
        Header h;
        h.driver=p.driverVersion;h.bytes=uint32_t(data.size());h.checksum=checksum(data);
        std::filesystem::create_directories(path.parent_path());
        auto tmp=path;
        tmp+=L"."+std::to_wstring(GetCurrentProcessId())+L".tmp";
        std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
        if(!out) return false;
        out.write(reinterpret_cast<const char*>(&h),sizeof h);
        out.write(reinterpret_cast<const char*>(data.data()),data.size());
        out.close();
        if(out && MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING)) return true;
        DeleteFileW(tmp.c_str());
        return false;
    }
};

// Device lifetime is owned by atlas::open/shutdown. Flags zero allow concurrent
// compiler calls. Persist on a quiet timer, never from the draw or present path.
class PipelineCache {
    VkDevice device{};
    VkPhysicalDeviceProperties properties{};
    PFN_vkDestroyPipelineCache destroy{};
    PFN_vkGetPipelineCacheData get{};
    PTP_TIMER timer{};
    std::filesystem::path path;
    std::atomic_uint revisions{};
    std::atomic_flag busy{};
    unsigned stalls{},consecutiveMisses{};
    uint64_t retryAfter{};
    std::atomic_uint64_t lastUse{};
    std::atomic_bool armed{};
    static void CALLBACK snapshot(PTP_CALLBACK_INSTANCE,void* self,PTP_TIMER) noexcept {
        auto& s=*static_cast<PipelineCache*>(self);
        const auto now=GetTickCount64();
        const auto last=s.lastUse.load();
        if(now<last || now-last<3500 || s.busy.test_and_set()) return;
        s.flush();
        s.busy.clear();
    }
public:
    VkPipelineCache handle{};
    unsigned loaded{};
    std::atomic_uint persisted{};
    std::atomic_uint serviced{},bypassed{};
    bool onlyReady{};
    std::atomic_uint ready{},missing{};
    std::atomic_uint cooldowns{};
    std::atomic_bool expensive{};
    void open(VkDevice d,PFN_vkGetDeviceProcAddr proc,const VkPhysicalDeviceProperties& props,
              std::filesystem::path file) noexcept try {
        if(!d || handle || !proc) return;
        const auto create=reinterpret_cast<PFN_vkCreatePipelineCache>(proc(d,"vkCreatePipelineCache"));
        get=reinterpret_cast<PFN_vkGetPipelineCacheData>(proc(d,"vkGetPipelineCacheData"));
        destroy=reinterpret_cast<PFN_vkDestroyPipelineCache>(proc(d,"vkDestroyPipelineCache"));
        if(!create || !get || !destroy) return;
        device=d;properties=props;path=std::move(file);
        std::vector<uint8_t> seed;
        if(!path.empty()) try {
            seed=PipelineSeed::load(path,properties);
            if(seed.empty() && path.filename()==L"native-v2.cache")
                seed=PipelineSeed::load(path.parent_path()/L"native-v1.cache",properties);
        } catch(...) {}
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        ci.initialDataSize=seed.size();ci.pInitialData=seed.empty()?nullptr:seed.data();
        VkPipelineCache created{};
        auto result=create(device,&ci,nullptr,&created);
        if(result!=VK_SUCCESS && !seed.empty() && result!=VK_ERROR_DEVICE_LOST) {
            created={};ci.initialDataSize=0;ci.pInitialData=nullptr;
            result=create(device,&ci,nullptr,&created);
        }
        if(result!=VK_SUCCESS) return;
        handle=created;loaded=unsigned(ci.initialDataSize);
        if(!path.empty()) timer=CreateThreadpoolTimer(snapshot,this,nullptr);
    } catch(...) {}
    // A private cache can serialize otherwise independent compiler workers.
    // Never queue behind another worker or a disk snapshot. Fall back to the
    // driver's usual path if populating an empty cache costs frame time.
    VkPipelineCache try_begin(uint64_t now=GetTickCount64()) noexcept {
        if(!handle) return {};
        if(expensive.load() || busy.test_and_set()) {++bypassed;return {};}
        if(now<retryAfter) {
            busy.clear();
            ++bypassed;
            return {};
        }
        return handle;
    }
    // A miss on the worker that acquired busy may populate this same cache.
    // The caller then owns busy through filled(); render threads still bypass.
    void probed(unsigned hits,unsigned requested,uint64_t us,uint64_t now=GetTickCount64(),
                bool filling=false,bool background=false) noexcept {
        ready+=hits;
        missing+=requested-hits;
        consecutiveMisses=hits ? 0 : consecutiveMisses+1;
        // A background hit includes time spent waiting on unrelated driver
        // work. Don't drop a warm cache for two seconds on that evidence.
        // Foreground stalls and sustained misses still trip the breaker.
        if(us>=4000 && !(background && hits==requested)) stalls+=4;
        else if(stalls) --stalls;
        if(consecutiveMisses>=64 || stalls>=20) {
            retryAfter=now+2000;
            consecutiveMisses=stalls=0;
            ++cooldowns;
        }
        ++serviced;
        if(filling) return;
        busy.clear();
    }
    void filled(bool success) noexcept {
        if(success) used();
        busy.clear();
    }
    void finish(bool success,uint64_t us) noexcept {
        if(success) {
            ++serviced;
            if(us>=4000 && ++stalls>=4) expensive=true;
            used();
        }
        busy.clear();
    }
    void used() noexcept {
        if(!handle || path.empty()) return;
        ++revisions;
        const auto now=GetTickCount64();
        lastUse=now;
        if(!timer || armed.exchange(true)) return;
        ULARGE_INTEGER due{};
        due.QuadPart=uint64_t(-50'000'000ll); // five seconds, relative
        FILETIME delay{due.LowPart,due.HighPart};
        SetThreadpoolTimer(timer,&delay,5000,250);
    }
    void flush() noexcept try {
        if(!handle || path.empty() || !revisions.exchange(0)) return;
        size_t size{};
        if(get(device,handle,&size,nullptr)!=VK_SUCCESS || size<=sizeof(VkPipelineCacheHeaderVersionOne)) return;
        if(size>PipelineSeed::maxBytes) {expensive=true;return;}
        std::vector<uint8_t> bytes(size);
        if(get(device,handle,&size,bytes.data())!=VK_SUCCESS || size!=bytes.size()) return;
        if(PipelineSeed::save(path,properties,bytes)) persisted=unsigned(size);
    } catch(...) {}
    void close() noexcept {
        if(timer) {
            SetThreadpoolTimer(timer,nullptr,0,0);
            WaitForThreadpoolTimerCallbacks(timer,TRUE);
            CloseThreadpoolTimer(timer);
            timer=nullptr;
        }
        if(handle) {
            flush();
            destroy(device,handle,nullptr);
        }
        handle={};device={};loaded=0;persisted=0;lastUse=0;revisions=0;armed=false;path.clear();
        busy.clear();serviced=0;bypassed=0;stalls=0;expensive=false;
        onlyReady=false;ready=0;missing=0;consecutiveMisses=0;retryAfter=0;cooldowns=0;
    }
};
} // namespace detroitvr::atlas
