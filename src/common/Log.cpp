#include "common/Log.hpp"
#include "common/StockGeometryWriter.hpp"

#include <Windows.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <utility>

namespace detroitvr::log {
namespace {

std::mutex g_log_mutex;

const char* level_name(Level level) {
    switch (level) {
    case Level::Info: return "info";
    case Level::Warning: return "warning";
    case Level::Error: return "error";
    }
    return "unknown";
}

std::filesystem::path get_log_path() {
    if (const auto size = GetEnvironmentVariableW(L"DETROITVR_LOG_PATH", nullptr, 0); size > 1) {
        std::wstring value(size, L'\0');
        const auto length = GetEnvironmentVariableW(L"DETROITVR_LOG_PATH", value.data(), size);
        if (length > 0 && length < size) {
            value.resize(length);
            std::filesystem::path path{value};
            if (path.is_absolute()) return path;
        }
    }
    wchar_t local_app_data[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data, MAX_PATH);
    const auto root = length > 0 && length < MAX_PATH ? std::filesystem::path{local_app_data} : std::filesystem::temp_directory_path();
    return root / L"DetroitVR" / L"detroitvr.log";
}

using Clock = std::chrono::system_clock;
void write_now(Level level, std::string_view message, Clock::time_point stamp) {
    std::scoped_lock lock{g_log_mutex};
    const auto path = get_log_path();
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);

    std::ofstream file{path, std::ios::app};
    if (!file) {
        return;
    }

    const auto time = Clock::to_time_t(stamp);
    std::tm local_time{};
    localtime_s(&local_time, &time);
    file << std::put_time(&local_time, "%Y-%m-%d %H:%M:%S") << " [" << level_name(level) << "] " << message << '\n';
}

// Neither the Vulkan ledger nor the XR worker can afford to wait for a
// file open. A diagnostic can queue one owned, bounded pixel snapshot too.
struct LogEntry {
    Level level{};
    Clock::time_point stamp{};
    std::string text;
    uint64_t pair{};
    std::vector<uint32_t> pixels;
};
struct StockWriter {
    std::mutex mutex;
    std::condition_variable changed;
    std::array<LogEntry,256> ring;
    size_t head{}, count{}, dropped{};
    bool active{}, stopping{}, geometry_pending{};
} stock;

bool save_geometry(const LogEntry& entry) {
    const auto path=get_log_path().parent_path() / ("geometry-"+std::to_string(entry.pair)+".pair");
    HANDLE f=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(f==INVALID_HANDLE_VALUE) return false;
    const auto bytes=DWORD(entry.pixels.size()*sizeof(uint32_t));
    DWORD written{};
    const bool ok=WriteFile(f,entry.pixels.data(),bytes,&written,nullptr) && written==bytes;
    return CloseHandle(f) && ok;
}

void CALLBACK drain(PTP_CALLBACK_INSTANCE callback, void* context) noexcept {
    FreeLibraryWhenCallbackReturns(callback, static_cast<HMODULE>(context));
    (void)CallbackMayRunLong(callback);
    std::unique_lock lock(stock.mutex);
    for (;;) {
        stock.changed.wait(lock, [] { return stock.count || stock.stopping; });
        if (!stock.count) break;
        auto entry = std::move(stock.ring[stock.head]);
        stock.head = (stock.head+1) % stock.ring.size();
        --stock.count;
        const auto lost = std::exchange(stock.dropped, 0u);
        lock.unlock();
        try {
            if(entry.pair) entry.text+=save_geometry(entry) ? " transportFixture=1" : " transportFixture=0";
            write_now(entry.level, entry.text, entry.stamp);
            if (lost) write_now(Level::Warning, "Stock log overflow: dropped=" + std::to_string(lost), Clock::now());
        } catch (...) {}
        lock.lock();
        if(entry.pair) stock.geometry_pending=false;
    }
    stock.active = stock.stopping = false;
    stock.changed.notify_all();
}

} // namespace

bool queue_geometry(uint64_t pair, std::vector<uint32_t> pixels, std::string receipt) {
    if(!pair || pixels.size()<4 || pixels.size()>2+2*512*288 || !pixels[0] || !pixels[1] ||
       pixels[0]>512 || pixels[1]>288 || pixels.size()!=2+2*pixels[0]*pixels[1]) return false;
    std::lock_guard lock(stock.mutex);
    if(!stock.active || stock.stopping || stock.geometry_pending || stock.count==stock.ring.size()) return false;
    stock.ring[(stock.head+stock.count)%stock.ring.size()]=
        {Level::Info,Clock::now(),std::move(receipt),pair,std::move(pixels)};
    stock.geometry_pending=true;
    if(++stock.count==1) stock.changed.notify_one();
    return true;
}

bool start_stock_writer() noexcept {
    std::lock_guard lock(stock.mutex);
    if (stock.active) return !stock.stopping;
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&stock), &module)) return false;
    if (!TrySubmitThreadpoolCallback(drain, module, nullptr)) {
        FreeLibrary(module);
        return false;
    }
    stock.active = true;
    return true;
}

bool stop_stock_writer() noexcept {
    std::unique_lock lock(stock.mutex);
    if (!stock.active) return true;
    stock.stopping = true;
    stock.changed.notify_all();
    // Only device teardown waits. A slow disk must not hang Detroit on exit.
    return stock.changed.wait_for(lock, std::chrono::seconds(2), [] { return !stock.active; });
}

void write(Level level, std::string_view message) {
    const auto stamp = Clock::now();
    {
        std::lock_guard lock(stock.mutex);
        if (stock.active && !stock.stopping) {
            if (stock.count == stock.ring.size()) {
                ++stock.dropped;
                return;
            }
            auto& entry = stock.ring[(stock.head+stock.count) % stock.ring.size()];
            entry = {level, stamp, std::string(message)};
            ++stock.count;
            if (stock.count == 1) stock.changed.notify_one();
            return;
        }
    }
    write_now(level, message, stamp);
}

} // namespace detroitvr::log
