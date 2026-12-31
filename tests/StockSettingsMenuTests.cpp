#include "runtime/StockSettingsMenu.hpp"
#include "runtime/StockDisplayLaunch.hpp"
#include "runtime/StockDisplayMode.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace detroitvr;
void require(bool result, const char* message) {
    if (!result) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}

StockSettingsMenu::Snapshot wait_image(StockSettingsMenu& panel, const StockSettingsMenu::Snapshot& old = {}) {
    for (int i = 0; i < 3000; ++i) {
        if (auto image = panel.snapshot(); image && image != old) return image;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::cerr << "No settings image produced\n";
    std::exit(1);
}
}

int main(int argc, char** argv) {
    using namespace detroitvr;
    StockSettingsMenu panel;
    const auto panel_rect=panel.bounds({{},{1920,1017}});
    require(panel_rect.offset.x==576 && panel_rect.offset.y==220 && panel_rect.extent.width==768 &&
        panel_rect.extent.height==576 && !panel.bounds({{},{320,256}}).extent.width,
        "settings quad crops to exactly the painted rows, including odd window heights");
    LiveControls::Update input{};
    require(!panel.snapshot(), "closed at startup");
    input.menu_open = true;
    input.hud_controls = true;
    panel.update(input, StockFraming::Full);
    const auto first = wait_image(panel);
    for (int i = 0; i < 100; ++i) panel.update(input, StockFraming::Full);
    require(panel.snapshot() == first, "idle panel cache");

    constexpr VkExtent2D extent{1024, 768};
    constexpr VkRect2D scene{{64,48},{896,640}};
    constexpr size_t n = extent.width*extent.height;
    constexpr uint32_t clear = 0x12345678;
    std::vector<uint32_t> eyes(n*2, clear), flat(n, clear);
    const auto stereo = std::as_writable_bytes(std::span{eyes});
    const auto mono = std::as_writable_bytes(std::span{flat});
    require(!panel.paint(first, stereo.first(stereo.size()-1), 2, VK_FORMAT_R8G8B8A8_UNORM, extent, scene) &&
        !panel.paint(first, stereo, 2, VK_FORMAT_UNDEFINED, extent, scene) &&
        !panel.paint(first, stereo, 2, VK_FORMAT_R8G8B8A8_SRGB, extent, {{-1,0},extent}) &&
        !panel.paint(first, stereo, 2, VK_FORMAT_R8G8B8A8_SRGB, extent, {{1,0},extent}) &&
        !panel.paint(first, stereo, 2, VK_FORMAT_R8G8B8A8_SRGB, extent, {{0,0},{100,80}}) &&
        std::ranges::all_of(eyes, [](auto v){return v == clear;}), "reject unsafe writes");
    require(panel.paint(first, stereo, 2, VK_FORMAT_R8G8B8A8_SRGB, extent, scene), "stereo RGBA");
    require(panel.paint(first, mono, 1, VK_FORMAT_B8G8R8A8_UNORM, extent, scene), "flat BGRA");
    size_t ink{};
    for (size_t i = 0; i < n; ++i) {
        const auto pixel = eyes[i];
        require(pixel == eyes[n+i], "identical stamp for both eyes");
        const size_t x = i%extent.width, y = i/extent.width;
        if (x < 128 || x >= 896 || y < 80 || y >= 656) {
            require(pixel == clear && flat[i] == clear, "no overspill into scene or crop");
        } else {
            const auto swapped = (pixel&0xff00ff00) | ((pixel&255)<<16) | ((pixel>>16)&255);
            require((pixel>>24)==255 && flat[i]==swapped, "opaque and red/blue corrected");
            if ((pixel&255)>200) ++ink;
        }
    }
    require(ink > 1000, "readable font atlas produced light glyphs");
    const auto preview=[&](const char* path) {
        std::ofstream out(path,std::ios::binary);
        const uint32_t bitmap[]{54+n*4,0,54,40,extent.width,0u-extent.height,0x00200001,0,n*4,0,0,0,0};
        out.write("BM",2).write(reinterpret_cast<const char*>(bitmap),sizeof bitmap)
            .write(reinterpret_cast<const char*>(flat.data()),n*4);
        require(out.good(), "write menu preview");
    };
    if (argc == 2) {
        preview(argv[1]);
        using Clock = std::chrono::steady_clock;
        constexpr int count = 200;
        std::vector<uint32_t> full(2*1920*1080);
        const auto start = Clock::now();
        for (int i=0; i<count; ++i) {
            require(panel.paint(panel.snapshot(),std::as_writable_bytes(std::span{full}),2,
                VK_FORMAT_B8G8R8A8_UNORM,{1920,1080},{{0,0},{1920,1080}}), "stereo benchmark");
        }
        std::cout << "Cached CPU stamp, two 1080p images (system RAM only): "
            << std::chrono::duration<double,std::micro>(Clock::now()-start).count()/count
            << " us per pair\n";
    }
    input.row = LiveControls::Row::Framing;
    panel.update(input,StockFraming::Full);
    const auto second = wait_image(panel,first);
    require(panel.paint(second,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene) &&
        eyes[180*extent.width+160] == 0xff22160a && eyes[240*extent.width+160] == 0xffebe365,
        "selection moved from recenter to framing");
    panel.update(input,StockFraming::Fitted);
    const auto fitted = wait_image(panel,second);
    panel.update(input,StockFraming::Wide);
    const auto wide = wait_image(panel,fitted);
    input.layout = { .95f,10.f,10.f,-5.f };
    panel.update(input,StockFraming::Wide);
    const auto limits = wait_image(panel,wide);
    require(panel.paint(limits,mono,1,VK_FORMAT_R8G8B8A8_UNORM,extent,scene), "largest values");
    for (size_t y = 88; y < 650; ++y)
        for (size_t x = 884; x < 896; ++x)
            require(flat[y*extent.width+x] == 0xff22160a, "label runs into panel edge");
    for (const VkExtent2D size : {VkExtent2D{640,360}, VkExtent2D{3840,2160}}) {
        std::vector<uint32_t> scaled(size_t(size.width)*size.height,clear);
        require(panel.paint(second, std::as_writable_bytes(std::span{scaled}), 1,
            VK_FORMAT_B8G8R8A8_SRGB,size,{{},size}) && scaled.front()==clear && scaled.back()==clear &&
            scaled[scaled.size()/2+size.width/2]!=clear,"scaling at different resolutions");
    }
    input.row=LiveControls::Row::SubtitleLift;
    input.hud={3,2};
    panel.update(input,StockFraming::Full);
    const auto raised=wait_image(panel,limits);
    require(panel.paint(raised,mono,1,VK_FORMAT_R8G8B8A8_UNORM,extent,scene) &&
        flat[270*extent.width+160]==0xffebe365,"full lens subtitle row selected");
    input.hud={-3,-2};
    panel.update(input,StockFraming::Full);
    const auto lowered=wait_image(panel,raised);
    panel.update(input,StockFraming::Full);
    require(panel.snapshot()==lowered,"changed HUD values refresh the menu once");
    for (int i = 0; i < 200; ++i) {
        input.menu_open = (i%2) == 0;
        panel.update(input,StockFraming::Full);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    require(!panel.snapshot(), "late render cannot reopen menu");
    require(!panel.paint(panel.snapshot(),stereo,2,VK_FORMAT_B8G8R8A8_UNORM,extent,scene), "no stamp when closed");
    input.performance=true;
    panel.update(input,StockFraming::Full,{245,71,104,1,1230,true});
    const auto perf=wait_image(panel);
    require(panel.compact(perf) && panel.bounds(scene,true).extent.height<200 &&
        panel.paint(perf,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),"compact stats on both eyes");
    input.performance=false;
    panel.update(input,StockFraming::Full);
    require(!panel.snapshot(),"compact close");
    input.menu_open=true;
    input.row=LiveControls::Row::Boost;
    input.page=LiveControls::Page::Reading;
    input.read_boost=2;
    input.inspect=true;
    panel.update(input,StockFraming::Full);
    const auto reading=wait_image(panel);
    require(!panel.compact(reading) && panel.paint(reading,mono,1,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),
        "reading controls, held state");
    for(size_t y=88;y<650;++y)
        for(size_t x=884;x<896;++x) require(flat[y*extent.width+x]==0xff22160a,"reading right edge");
    input.row=LiveControls::Row::MarkerZoom;
    input.read_boost=0;
    input.hud.marker_zoom=3;
    input.hud.shared_markers=1;
    input.inspect=false;
    panel.update(input,StockFraming::Full);
    const auto zoomed=wait_image(panel,reading);
    require(panel.paint(zoomed,mono,1,VK_FORMAT_B8G8R8A8_UNORM,extent,scene) &&
        flat[330*extent.width+160]==0xff65e3eb,"marker size row selected");
    if(argc==3 && std::string_view(argv[1])=="--reading-preview") preview(argv[2]);
    input.row=LiveControls::Row::MarkerInput;
    input.hud.marker_relief=-3;
    panel.update(input,StockFraming::Full);
    const auto shared=wait_image(panel,zoomed);
    require(panel.paint(shared,mono,1,VK_FORMAT_R8G8B8A8_UNORM,extent,scene) &&
        flat[370*extent.width+160]==0xffebe365,"marker input row selected");
    for(size_t y=88;y<650;++y)
        for(size_t x=884;x<896;++x) require(flat[y*extent.width+x]==0xff22160a,"marker help right edge");
    const auto previousRoute=stock_display_launch.exchange(StockDisplayLaunch::NativeHeadset);
    input.hud.native_plane=1;
    panel.update(input,StockFraming::Full);
    const auto nativeChoice=wait_image(panel,shared);
    require(panel.paint(nativeChoice,mono,1,VK_FORMAT_R8G8B8A8_UNORM,extent,scene) &&
        flat[370*extent.width+160]==0xffebe365,"Native reading plane row selected");
    for(size_t y=88;y<650;++y)
        for(size_t x=884;x<896;++x) require(flat[y*extent.width+x]==0xff22160a,"Native prompt help right edge");
    stock_display_launch=previousRoute;
    input.hud.native_plane=0;
    input.page=LiveControls::Page::Camera;
    input.row=LiveControls::Row::Travel;
    input.camera={-4,-5,-10,10};
    panel.update(input,StockFraming::Full);
    const auto camera=wait_image(panel,nativeChoice);
    require(panel.paint(camera,mono,1,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),"camera controls");
    input.page=LiveControls::Page::Profiles;
    input.row=LiveControls::Row::Duration;
    input.shortcuts={StickAction::Framing,StickAction::Stats,15};
    input.selected=2;
    input.occupied=4;
    panel.update(input,StockFraming::Full);
    const auto profiles=wait_image(panel,camera);
    require(panel.paint(profiles,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),"profile controls");
    input.page=LiveControls::Page::Comfort;
    input.row=LiveControls::Row::Horizon;
    input.camera.horizon=1;
    panel.update(input,StockFraming::Full);
    const auto comfort=wait_image(panel,profiles);
    require(panel.paint(comfort,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),"comfort options");
    input.page=LiveControls::Page::Detail;
    input.row=LiveControls::Row::Sharp;
    input.detail={4,3,3,3};
    panel.update(input,StockFraming::Full);
    const auto quality=wait_image(panel,comfort);
    require(panel.paint(quality,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),"detail options");
    input.page=LiveControls::Page::Rig;
    input.row=LiveControls::Row::Dolly;
    input.camera.dolly=-10;
    panel.update(input,StockFraming::Full);
    const auto rig=wait_image(panel,quality);
    require(panel.paint(rig,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),"rig options");
    auto latest=rig;
    input.controllers=2;
    input.camera.cinema=3;
    input.camera.pitch=-6;
    input.experience={12,30,-6,1,3,4,2,2};
    input.motion.snap=3;
    input.motion.relative=1;
    for(auto page:{LiveControls::Page::Cinema,LiveControls::Page::Hands,LiveControls::Page::Bindings,
                   LiveControls::Page::Choices,LiveControls::Page::Documents,LiveControls::Page::Advanced}) {
        input.page=page;
        input.row=LiveControls::first_row(page);
        input.pointer={int8_t(page),0,1};
        panel.update(input,StockFraming::Full);
        latest=wait_image(panel,latest);
        require(panel.page(latest)==page && panel.paint(latest,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),
            "controller pages carry the matching pointer page in both eyes");
        const auto mark=extent.width*(80+LiveControls::row_top+LiveControls::row_pitch-7)+128+620;
        require(eyes[mark]==0xff379bff && eyes[n+mark]==eyes[mark],"right pointer region highlighted on both eyes");
        for(unsigned y=570;y<643;++y) for(unsigned x=874;x<896;++x)
            require(eyes[y*extent.width+x]==0xff22160a && eyes[n+y*extent.width+x]==0xff22160a,
                "both footer lines fit within the stereo settings panel");
        if(argc==3 && std::string_view(argv[1])==(page==LiveControls::Page::Cinema ? "--cinema-preview" :
            page==LiveControls::Page::Hands ? "--hands-preview" :
            page==LiveControls::Page::Advanced ? "--advanced-preview" :
            page==LiveControls::Page::Documents ? "--documents-preview" :
            page==LiveControls::Page::Choices ? "--choices-preview" : "--bindings-preview")) {
            require(panel.paint(latest,mono,1,VK_FORMAT_B8G8R8A8_UNORM,extent,scene),"motion preview");
            preview(argv[2]);
        }
    }
    input.pointer={};
    input.page=LiveControls::Page::Rendering;
    input.row=LiveControls::Row::RouteInfo;
    input.depth_option=true;
    input.requested={true,true,true};
    auto prior=latest;
    for(uint8_t route=0;route<3;++route) {
        stock_display_launch.store(route==2 ? StockDisplayLaunch::NativeHeadset :
            route==1 ? StockDisplayLaunch::Headset : StockDisplayLaunch::Off);
        stock_synced_sequential.store(route==1);
        input.route_info=route;
        if(route==2) input.requested=input.running;
        const StockPerformance stats=route==1 ? StockPerformance{1234,187,1401,324,145,true} :
            StockPerformance{291,51,67,1,145,true};
        panel.update(input,StockFraming::Full,stats);
        auto rendered=wait_image(panel,prior);
        require(rendered!=prior && panel.paint(rendered,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),
            "route status and restart options render to both eyes");
        require(panel.paint(rendered,mono,1,VK_FORMAT_B8G8R8A8_UNORM,extent,scene),"rendering controls");
        if(argc==3 && std::string_view(argv[1])=="--render-preview") preview(argv[2]);
        for(size_t y=88;y<650;++y)
            for(size_t x=884;x<896;++x) if(flat[y*extent.width+x]!=0xff0a1622) {
                std::cerr << "Rendering " << unsigned(route) << " right edge at " << x << "," << y << "\n";
                return 1;
            }
        prior=rendered;
    }
    input.page=LiveControls::Page::Headset;
    input.row=LiveControls::Row::EyeScale;
    input.requested.eye_scale=80;
    HeadsetInfo info{};
    info.label(info.runtime,"SteamVR/OpenXR");
    info.label(info.model,"Very long headset / alias %s %n with control\ncharacters and names that must fit");
    info.label(info.profile,"123456789ABCDEF0");
    info.predicted_hz_x10=900;
    info.enable2=true;
    info.width={1280,1280};info.height={1440,1440};
    for(auto refresh:{0u,1200u}) {
        info.refresh_hz_x10=refresh;
        panel.update(input,StockFraming::Full,{290,43,60,2,320,true},info);
        auto rendered=wait_image(panel,prior);
        require(rendered!=prior && panel.paint(rendered,stereo,2,VK_FORMAT_R8G8B8A8_UNORM,extent,scene),
            "headset diagnostics update both eyes with and without a panel rate");
        require(panel.paint(rendered,mono,1,VK_FORMAT_B8G8R8A8_UNORM,extent,scene),"headset panel");
        if(argc==3 && std::string_view(argv[1])=="--headset-preview") preview(argv[2]);
        prior=rendered;
    }
    std::cout << "ImGui snapshot, stereo/quad upload, scaling and close passed\n";
}
