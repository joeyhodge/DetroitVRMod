#include "Session.hpp"
#include <iostream>
#include <format>

namespace detroitvr::session {
using namespace std::literals;
using desktop::metric;
void Monitor::line(std::string_view entry) {
    if(entry.ends_with('\r')) entry.remove_suffix(1);
    auto has=[&](std::string_view key){return entry.find(key)!=entry.npos;};
    auto value=[&](std::string_view key){return metric<unsigned long long>(entry,key).value_or(0);};
    auto say=[&](std::string_view msg) {
        if(entry.size()>19 && entry[13]==':') std::cout<<entry.substr(11,8)<<" ";
        std::cout<<msg<<'\n';
    };
    // All ids are literals. Each observation has its own lifetime: a dark
    // opening frame must never suppress a later terminal recorder warning.
    auto first=[&](std::string_view id){return notices.insert(id).second;};
    auto warn=[&](std::string_view msg) {
        if(!warned) say(std::format("Delivery warning: {}. Stop the test, leave the headset off and keep the log.",msg));
        warned=true;
    };
    constexpr auto marker="OpenXR runtime selected: "sv;
    if(const auto pos=entry.find(marker);pos!=entry.npos) {
        const auto actual=entry.substr(pos+marker.size());
        if(!actual.empty()) {
            say(entry.substr(pos));
            selected=true;
            const bool sim=actual.find("Simulator")!=actual.npos;
            if(sim!=(runtime==3) || (runtime==2 && actual!="Windows Mixed Reality Runtime") ||
               (runtime==1 && actual!="SteamVR" && !actual.starts_with("SteamVR/") && !actual.starts_with("SteamVR "))) {
                say("Unexpected runtime. Quit Detroit.");
                terminal=true;
            }
        }
    }
    if(!terminal && (has("OpenXR refused:") || has("OpenXR bridge initialization failed") ||
       has("OpenXR startup worker failed") || has("OpenXR could not schedule its startup worker") ||
       has("Stock AFR recorder stopped:") || (has("Private native camera ownership:") && metric(entry," quarantined=")==1) ||
       (has("Stock eye:") && has("quarantined")) ||
       has("Stock eye probe: original visibility drained without an applied-eye receipt") ||
       has("Stock eye probe: fast visibility drained, but that branch has no late-eye receipt"))) {
        terminal=true;
        say(entry);
        say("Tracked rendering stopped. Close Detroit and keep this log.");
    }
    if(has("Stock log overflow:")) warn("log coverage lost");
    if(has("Isolated simulator stopped") && runtime==3 && !simulator_stopped) {
        simulator_stopped=true;
        say("Simulator stopped. Quit Detroit normally.");
    }
    if(has("Observed Vulkan swapchain ")) {
        const bool prior=output.packed_10bit();
        output.observe(entry);
        if(!prior && output.packed_10bit()) say("10-bit game output. Turn off game HDR or select temporary SDR.");
    }
    if(has("Native budget:") || has("OpenXR requires XR_KHR_") || has("Mono rejected") ||
       has("Mono settings accepted:") || has("Native rejected this eye geometry") ||
       has("OpenXR HMD binding:") || has("No compatible OpenXR") || has("Missing or incompatible openxr_loader") ||
       has("OpenXR Reproject: no extra history allocation") || has("using desktop resolution") ||
       has("framing requested") || has("OpenXR recenter requested by ") || has("Native MV: paired geometry") ||
       has("Native MV: audit only") || has("Native MV: indirect GPU") || has("Native MV: direct only") ||
       has("Native MV: using regular Native:") || has("Native MV: VRAM pause;") ||
       has("Native MV: adjusted scratch limit") ||
       (has("Stock eye:") && (has("lateLocked=1") || has("locked main return cancelled")))) say(entry);
    if(has("Texture filter:") && ((has(" applied=") && first("filter")) || (has("using stock") && first("stock")))) say(entry);
    if(auto d=desktop::Delivered::parse(entry)) {
        const auto dimensions=[](auto v){return std::format("{}x{}",v.width,v.height);};
        auto desc=std::format("Native per eye: {} rendered, {} before XR resolve. XR L/R: {} / {}.",
            dimensions(d->world),dimensions(d->tile),dimensions(d->left),dimensions(d->right));
        if(desc!=size) {size=desc; say(size);}
    }
    if(has("Native MV: paired geometry resumed")) notices.erase("gpu");
    if(has("Native MV batch:")) {
        if(auto n=value(has(" epochOk=") ? " epochOk=" : " gpuOk=");n && !value(" cooling=") && first("gpu"))
            say(std::format("Multiview: GPU confirmed {} guarded batches.",n));
        if(auto n=value(" cap=");n && first("capacity")) say(std::format("Multiview cache capacity reached ({} batches). Affected batches keep regular Native stereo.",n));
        if(auto n=value(" poolCap=");n && first("tracking")) say(std::format("Multiview command tracking limit reached ({}). Using Native fallback.",n));
        if(auto n=value(" cacheErrors=");n && first("allocation")) say(std::format("Multiview cache allocation failed ({}). Using Native fallback.",n));
    }
    constexpr std::string_view pairs[]{"OpenXR accepted stock sync projection pair=","OpenXR accepted native atlas projection pair=",
        "OpenXR accepted stock AFR projection pair=","OpenXR accepted tracked mono projection pair="};
    if(has(pairs[stereo])) {
        if(!accepted) say(std::format("First {} frame accepted. This does not confirm visual stability.",desktop::modes[stereo]));
        accepted=true;
        if(const auto pos=entry.find(" framing=");pos!=entry.npos) {
            auto f=entry.substr(pos+9);
            f=f.substr(0,f.find(' '));
            if(f!=framing || value(" resumed=")) {
                framing=f;
                say(std::format("{} framing: {}{}",desktop::modes[stereo],f,
                        stereo==3 ? " (one tracked view, no binocular scene depth)" : ""));
            }
        }
    }
    if(has("Stock XR delivery pacing: reserve camera first") && !paced) {paced=true; say("World frame pacing active.");}
    if(has("Stock AFR TAA submitted window=") && !taa) {
        const auto eye=metric(entry," eye=");
        if(eye && (*eye==0 || *eye==1) && value(" current=") && metric(entry," native=")==0) eye_mask|=1<<*eye;
        const int required=stereo==1 || stereo==3 ? 1 : 3;
        if((eye_mask&required)==required) {
            taa=true;
            say("Current-color dispatch confirmed.");
        } else if(!value(" current=") && (value(" window=")==4 || value(" window=")==600) && first("taa-wait"))
            say("No current-color dispatch confirmed yet.");
    }
    if(!has("Stock XR interval ms=")) return;
    const auto fresh=value(" newAfrPairs=");
    if(fresh && accepted && !checked) {
        checked=true;
        say(paced && value(" deliveryBegins=") ? "Paced world frames logged." : "Paced handoff not confirmed. Check the log.");
    }
    if(!terminal && fresh && has(" darkSample=") && has(" equalRgbSample=")) {
        if(value(" darkSample=")) {
            auto ms=value(" ms=");
            dark_ms+=ms;
            if(!dark_notice && (lit || !value(" equalRgbSample=") || dark_ms>=7500)) {
                say("Dark eye samples. Stop the test, leave the headset off and check the preview and log.");
                dark_notice=true;
            } else if(!dark_notice && dark_ms==ms) say("Dark opening samples. Check the preview before wearing the headset.");
        } else if((stereo==3 || !value(" equalRgbSample=")) && (!lit || dark_ms)) {
            lit=true; dark_ms=0; dark_notice=false;
            say(stereo==3 ? "Centered source has visible samples." : "Both eyes have visible, distinct samples. Verify the preview.");
        }
    }
    if((value(" reboundL=") || value(" reboundR=") || value(" reboundBoth=")) && first("rebound"))
        say(std::format("Brightness: short reversal (left {}, right {}, both {}, max step {}). Check for flashes.",
            value(" reboundL="),value(" reboundR="),value(" reboundBoth="),value(" maxRebound=")));
    if((value(" flickerL=") || value(" flickerR=") || value(" flickerBoth=")) && first("flicker"))
        say(std::format("Brightness: alternating tiles (left {}, right {}, both {}). Motion can also cause this.",
            value(" flickerL="),value(" flickerR="),value(" flickerBoth=")));
    if(auto n=value(" matchedExposure=");n && first("matched"))
        say(std::format("Brightness: corresponding scene details differ across eyes on {} samples.",n));
    const auto unmatched=has(" unmatchedSplits=") ? value(" unmatchedSplits=") : value(" exposureSplit=");
    if(unmatched && first("split"))
        say(std::format("Broad brightness difference on {} samples without reliable scene matches. Parallax is possible.",unmatched));
    if(has(" menuRequested=")) {
        const bool opened=value(" menuOpens=")!=0,requested=value(" menuRequested=")!=0;
        if(opened) menu_paint=0;
        if(opened || requested || menu_open) {
            const int paint=value(" menuPairs=") ? 1 : value(" menuQuadUploads=") ? 2 : 0;
            if(paint && paint!=menu_paint) {
                menu_paint=paint;
                say(paint==2 ? "Quick settings: uploaded to the XR panel." :
                    stereo==3 ? "Quick settings: drawn over the centered world (XR only)." :
                                "Quick settings: drawn over a stereo pair (XR only).");
            } else if(!paint && opened && requested) say("Quick settings: waiting for XR output.");
        }
        menu_open=requested;
    }
    for(const auto key:{" empty="," discarded="," lateAfterUpload="," deliveryBadClock="," deliveryPoseOld=",
                        " deliveryPoseAhead="," deliveryWallExpired="})
        if(value(key)) warn(std::string(key)+std::to_string(value(key)));
    if(metric(entry," panels=")!=0) return;
    const auto longest=value(" longestGapUs=");
    if(longest>=1000000) {
        auto message=std::format("fresh world frame gap {} ms",(longest+500)/1000);
        const auto end=value(" deliveryMaxEndUs=");
        if(end>=100000) message+=std::format("; max post-upload XR handoff {} ms",(end+500)/1000);
        warn(message);
    }
    if(!fresh && value(" recovery=") && value(" selectedR=") && (value(" noUploadR=") || value(" gapIdentity=")))
        warn("recovery without a fresh frame after eye selection");
    if(metric(entry," recovery=")!=0) return;
    if(!fresh && (value(" deliveryGuard=") || value(" expired="))) warn("world frame stalled before delivery");
    if(value(" rmbPairs=") && first("button")) say("Right-click sampled during world delivery. Confirm the blue view visually.");
    if(value(" cutByTranslation=")>=3 && first("cuts")) say("Repeated camera translation resets. Keep the log.");
    if(longest>100000 && longest<1000000 && first("short-gap")) say(std::format("World timing: {} ms without a fresh frame.",longest/1000));
}

void Monitor::drain(const Path& log,bool final) {
    Handle in(CreateFileW(log.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                          nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!in) return;
    LARGE_INTEGER end{},start{};
    if(!GetFileSizeEx(in.value,&end)) return;
    const auto limit=static_cast<unsigned long long>(end.QuadPart);
    if(limit<offset) {offset=0;partial.clear();}
    start.QuadPart=offset;
    if(!SetFilePointerEx(in.value,start,nullptr,FILE_BEGIN)) return;
    // Freeze the end for this poll so a verbose writer cannot starve stop handling.
    while(offset<limit) {
        char data[32768];
        DWORD n{};
        if(!ReadFile(in.value,data,DWORD(std::min<unsigned long long>(sizeof data,limit-offset)),&n,nullptr) || !n) break;
        offset+=n;
        partial.append(data,n);
        size_t begin{};
        for(auto pos=partial.find('\n');pos!=partial.npos;pos=partial.find('\n',begin)) {
            line(std::string_view(partial).substr(begin,pos-begin));
            begin=pos+1;
        }
        partial.erase(0,begin);
        if(partial.size()>1024*1024) {terminal=true;partial.clear();}
    }
    if(final && !partial.empty()) {line(partial); partial.clear();}
    std::cout.flush();
}
void Monitor::check_exit(DWORD status,const Path& folder,FILETIME start) const {
    if(status) throw Failure(std::format("Detroit exited with code 0x{:08X}.",status));
    WIN32_FIND_DATAW info{};
    auto search=FindFirstFileW((folder/L"*.dmp").c_str(),&info);
    if(search!=INVALID_HANDLE_VALUE) {
        bool recent=false;
        do {
            const View name(info.cFileName);
            if(name.size()!=40 || info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY || CompareFileTime(&info.ftLastWriteTime,&start)<0) continue;
            bool guid=true;
            for(size_t i=0;i<36;++i) {
                const bool separator=i==8 || i==13 || i==18 || i==23;
                if(separator ? name[i]!=L'-' : !iswxdigit(name[i])) {guid=false;break;}
            }
            if(guid) {recent=true;break;}
        } while(FindNextFileW(search,&info));
        FindClose(search);
        require(!recent,"A new game dump appeared during this session. Previous working settings retained.");
    }
    require(!terminal,"Tracked rendering stopped during this session. Check the log.");
    require(selected,"Detroit exited before OpenXR was confirmed. Check the log and store client before retrying.");
    require(!output.packed_10bit(),"Unsupported 10-bit output. Turn HDR off for VR.");
}
} // namespace detroitvr::session
