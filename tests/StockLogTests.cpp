#include "common/Log.hpp"
#include "common/StockGeometryWriter.hpp"

#include <Windows.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

int main() {
    using namespace detroitvr::log;
    wchar_t dir[MAX_PATH]{}, file[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH,dir) || !GetTempFileNameW(dir,L"dvr",0,file)) return 1;
    struct Cleanup {
        const wchar_t* file;
        ~Cleanup() { stop_stock_writer(); DeleteFileW(file); }
    } cleanup{file};
    if (!SetEnvironmentVariableW(L"DETROITVR_LOG_PATH",file)) return 1;
    write(Level::Info,"startup");
    if (!start_stock_writer() || !start_stock_writer()) return 2;
    std::array<std::thread,4> producers;
    for (unsigned i=0; i<producers.size(); ++i)
        producers[i]=std::thread([i] {
            for (unsigned j=0; j<50; ++j) {
                auto row=std::to_string(i)+":"+std::to_string(j);
                write(Level::Info,row);
                row.assign(100,'x');
            }
        });
    for (auto& t:producers) t.join();
    const std::string interval(4000,'a');
    write(Level::Warning,interval);
    if (!stop_stock_writer() || !stop_stock_writer() || !start_stock_writer()) return 3;
    write(Level::Info,"restart");
    if (!stop_stock_writer()) return 4;
    write(Level::Info,"shutdown");

    std::ifstream stream{std::filesystem::path(file)};
    std::string line;
    if (!std::getline(stream,line) || !line.ends_with("[info] startup")) return 5;
    std::array<unsigned,4> next{};
    for (unsigned i=0;i<200;++i) {
        if (!std::getline(stream,line)) return 6;
        const auto pos=line.find("[info] ");
        if (pos==std::string::npos || line.size()<=pos+7) return 7;
        const unsigned owner=line[pos+7]-'0';
        if (owner>=next.size() || line.substr(pos+7)!=std::to_string(owner)+":"+std::to_string(next[owner]++))
            return 8;
    }
    if (!std::getline(stream,line) || !line.ends_with("[warning] "+interval) ||
        !std::getline(stream,line) || !line.ends_with("[info] restart") ||
        !std::getline(stream,line) || !line.ends_with("[info] shutdown") ||
        std::getline(stream,line)) return 9;
    std::cout<<"Stock log drained all records in producer order across restart.\n";
    const auto folder=std::filesystem::path(file).concat(L".run");
    const auto log=folder/L"detroitvr.log",pair=folder/L"geometry-360.pair";
    if(!std::filesystem::create_directory(folder) ||
       !SetEnvironmentVariableW(L"DETROITVR_LOG_PATH",log.c_str())) return 10;
    const std::vector<uint32_t> data{1,1,123,456};
    if(queue_geometry(360,data,"closed") || !start_stock_writer() ||
       queue_geometry(360,{1,2,123,456},"short") || !queue_geometry(360,data,"first") ||
       !stop_stock_writer() || !start_stock_writer() ||
       !queue_geometry(360,{1,1,789,321},"second") || !stop_stock_writer()) return 11;
    {
        std::ifstream result{pair,std::ios::binary},receipt{log};
        std::vector<uint32_t> out(data.size());
        if(!result.read(reinterpret_cast<char*>(out.data()),16) || out!=data ||
           !std::getline(receipt,line) || !line.ends_with("first transportFixture=1") ||
           !std::getline(receipt,line) || !line.ends_with("second transportFixture=0")) return 12;
    }
    std::filesystem::remove(pair);
    std::filesystem::remove(log);
    std::filesystem::remove(folder);
}
