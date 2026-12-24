#include "common/StockAtlasFrame.hpp"
#include "runtime/StockEyeContinuity.hpp"
#include "layer/StockAtlasReflection.hpp"
#include "layer/StockAtlasMarker.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace detroitvr;
using namespace detroitvr::atlas;
namespace fs=std::filesystem;
#define CHECK(v) do { if(!(v)) {std::cerr<<"Atlas check failed: "<<#v<<" line "<<__LINE__<<"\n";return 1;} } while(false)

static std::vector<uint32_t> read_spv(const fs::path& file) {
    const auto bytes=fs::file_size(file);
    if(bytes%4 || bytes>1024*1024) return {};
    std::vector<uint32_t> words(bytes/4);
    if(!std::ifstream(file,std::ios::binary).read(reinterpret_cast<char*>(words.data()),bytes)) return {};
    return words;
}
int main(int argc,char** argv) {
    stereo::PrivateCameraFamily f{};
    for(int i=0;i<2;++i) {
        auto& e=f.eyes[i];
        e.projection={i ? .98f : 1.15f,0,0,0,0,i ? .88f : 1.07f,0,0,i ? .27f : -.19f,i ? .13f : .08f,0,-1,0,0,.03f,0};
        const float offset=i ? -.032f : .032f;
        e.view_delta={1,0,0,0,0,1,0,0,0,0,1,0,offset,0,0,1};
        e.inverse_view_delta=e.view_delta;e.inverse_view_delta[12]=-offset;
    }
    for(int i=0;i<2;++i) {
        auto rows=other_eye(f,i);
        CHECK(rows);
        for(float distance:{.12f,.5f,2.f,21.f,2500.f}) {
            const auto point=glm::vec4{.35f,.2f,-distance,1};
            auto project=[&](int index) {
                auto& e=f.eyes[index];
                return glm::make_mat4(e.projection.data())*(glm::make_mat4(e.view_delta.data())*point);
            };
            auto a=project(i),b=project(1-i);
            glm::vec4 vertex{a.x,a.y,a.w,1};
            CHECK(std::abs(glm::dot(glm::make_vec4(rows->x.data()),vertex)-b.x)<1.e-6f*(1+distance));
            CHECK(std::abs(glm::dot(glm::make_vec4(rows->y.data()),vertex)-b.y)<1.e-6f*(1+distance));
            CHECK(a.z==b.z && a.w==b.w);
            if(!i) {
                // Scaleform can scale every component of clip position. Both
                // the marker projection and packed depth UV must be invariant.
                const auto marker=marker_rows(f,*rows);
                CHECK(marker && marker->x[1]==1);
                const glm::vec4 pos=glm::vec4{a.x,-a.y,a.z,a.w}*.13f;
                const float mx=glm::dot(glm::make_vec4(marker->x.data()),glm::vec4{pos.x,0,pos.z,pos.w});
                const float my=glm::dot(glm::make_vec4(marker->y.data()),pos);
                CHECK(std::abs(mx/pos.w-b.x/b.w)<1.e-5f && std::abs(my/pos.w+b.y/b.w)<1.e-5f);
                const float uv=(.5f*(mx+pos.w)/pos.w+1)*.5f;
                CHECK(std::abs(uv-(.75f+.25f*b.x/b.w))<1.e-5f);
                // The right-hand view ray is local to the second lens.
                // Probe and cluster coordinates are in the first lens.
                const auto light=probe_rows(f,*rows);
                const float x=(b.x/b.w+1)*.5f;
                const float u=(2*x-1)*light.x[0]+light.x[2],v=b.y/b.w*light.x[1]+light.x[3];
                auto ray=glm::inverse(glm::make_mat4(f.eyes[0].projection.data()))*glm::vec4{u,v,1,1};
                const auto right=glm::make_mat4(f.eyes[1].view_delta.data())*point;
                const auto left=glm::make_mat4(f.eyes[0].view_delta.data())*point;
                CHECK(glm::length(glm::vec3(ray)*distance-glm::vec3(right))<1e-6f*(1+distance));
                CHECK(glm::length(glm::vec3(ray)*distance+glm::vec3(glm::make_vec4(light.y.data()))-
                    glm::vec3(left))<1e-6f*(1+distance));
            }
        }
    }
    auto bad=f;bad.eyes[0].projection[14]=0;CHECK(!marker_rows(bad,*other_eye(f,0)));
    bad=f;bad.eyes[0].view_delta[14]=.01f;CHECK(!other_eye(bad,1));
    bad=f;bad.eyes[1].view_delta[4]=.1f;CHECK(!other_eye(bad,0));
    bad=f;bad.eyes[0].projection[5]=NAN;CHECK(!other_eye(bad,1));
    VkViewport vp{0,1041,1850,-1041,0,1};VkRect2D sc{{0,0},{1850,1041}};
    auto tiles=split_viewport(vp,sc,{1904,1041});
    CHECK(tiles && (*tiles)[1].viewport.x==925 && (*tiles)[1].viewport.height==-1041);
    CHECK((*tiles)[0].scissor.extent.width==925 && (*tiles)[1].scissor.offset.x==925);
    sc={{300,12},{800,550}};tiles=split_viewport(vp,sc,{1904,1041});
    CHECK(tiles && (*tiles)[1].scissor.offset.x==1075 && (*tiles)[1].scissor.extent.width==400);
    vp.width=vp.height=1024;CHECK(!split_viewport(vp,sc,{1904,1041}));
    CHECK(!vertex_variant({}));
    CHECK(!marker_coverage_variant({}));
    CHECK(!marker_coverage_variant(std::vector<uint32_t>(2288/4,0)));
    Recorder::publish(3,9,1,55,{1904,1041},&f);
    auto first=Recorder::find(3,9,1,55);
    CHECK(first && Recorder::active.load()==first && !Recorder::find(3,9,2,55));
    Recorder::publish(4,10,1,56,{1904,1041},&f);
    Recorder::disarm(3,55);
    Recorder::disarm(4,55);
    CHECK(Recorder::active.load() && Recorder::active.load()->tick==56);
    Recorder::disarm(4,56);
    CHECK(!Recorder::active.load() && Recorder::find(3,9,1,55)==first);
    Recorder::publish(5,17,1,57,{1904,1041},&f);
    CHECK(!Recorder::find(3,9,1,55));
    Recorder::disarm(5,57);
    // Two 32-pixel regions, plus padding which must never reach either sample grid.
    std::array<std::byte,72*32*4> pixels{};
    for(size_t y=0;y<32;++y) for(size_t x=0;x<64;++x)
        pixels[4*(y*72+x)]=std::byte((x<32 ? 16 : 144)+y);
    for(unsigned eye=0;eye<2;++eye) {
        StockEyeContinuity::Grid grid;
        StockEyeContinuity::sample(grid,pixels.data()+eye*32*4,32,32,72);
        for(size_t i=0;i<32*32;++i) CHECK(grid[4*i]==std::byte(16+128*eye+i/32));
    }
    Frame frame;
    frame.pair=9;frame.size={1904,1041};
    frame.depth=1;frame.color=1;frame.graphics=1;frame.recorded=2;
    frame.submitted=1;CHECK(!frame.paired());
    frame.submitted=2;CHECK(frame.paired());
    frame.submitted=3;CHECK(!frame.paired());
    frame.submitted=2;frame.missed=1;CHECK(!frame.paired());
    frame.lenses[0]={9,0,.60f,.50f,2.4f,2.1f};
    frame.lenses[1]={9,1,.40f,.50f,2.4f,2.1f};
    {
        VkViewport v{0,0,1850,1041,0,1};
        VkRect2D area{{0,0},{1850,1041}};
        CHECK(!stock_hud_draw(frame.lenses[0],StockHudKind::Marker,area,v,area));
        auto m=stock_hud_draw(frame.lenses[0],StockHudKind::Marker,area,v,area,true);
        CHECK(m && m->adjusted.x==0);
        m->clip=StockHudDraw::Clip{area,area};
        CHECK(!pack_hud(frame,*m)); // Never duplicate a marker as an ordinary screen draw.
        CHECK(stock_hud_kind(0x2ec882adc667363fULL,0xe7b640a029214777ULL,true)==StockHudKind::Marker);
        CHECK(stock_hud_kind(0x2ec882adc667363fULL,0xa811efadd5240e65ULL,true)==StockHudKind::None);
        CHECK(stock_hud_kind(0x2ec882adc667363fULL,0xe7b640a029214777ULL)==StockHudKind::None);
    }
    for(auto kind:{StockHudKind::Screen,StockHudKind::Strip}) {
        VkViewport viewport{0,0,1850,1041,0,1};
        VkRect2D area{{0,0},{1850,1041}},clip=area;
        if(kind==StockHudKind::Strip) clip.extent.height=160;
        auto panel=stock_hud_draw(frame.lenses[0],kind,area,viewport,clip);
        CHECK(panel);
        if(!panel->clip) panel->clip=StockHudDraw::Clip{clip,clip};
        auto packed=pack_hud(frame,*panel);
        CHECK(packed && packed->right.eye==1);
        for(int i=0;i<2;++i) {
            const auto& t=packed->tiles[i];
            CHECK(t.scissor.extent.width==925 && t.scissor.offset.x==925*i);
            CHECK(t.viewport.x>=925*i && t.viewport.x+t.viewport.width<=925*(i+1));
            CHECK(std::abs((t.viewport.x+.5f*t.viewport.width)/925-i-frame.lenses[i].center_x)<1e-5f);
            CHECK(t.scissor.offset.y==panel->clip->adjusted.offset.y);
            CHECK(t.scissor.extent.height==panel->clip->adjusted.extent.height);
        }
        panel->pair++;
        CHECK(!pack_hud(frame,*panel));
    }
    if(argc>=3) {
        fs::create_directories(argv[2]);
        uint32_t total{},success{},direct{},markers{},coverage{};
        for(const auto& file:fs::directory_iterator(argv[1])) {
            if(file.path().extension()!=".spv")continue;
            if(argc==4 && !fs::exists(fs::path(argv[3])/file.path().filename()) &&
               fs::file_size(file.path())!=1412 && fs::file_size(file.path())!=15416)continue;
            const auto src=read_spv(file.path());++total;
            const bool fragment=light_program(src,true)==LightProgram::Reflection;
            auto v=marker_coverage_variant(src);
            const bool coverage_shader=v.has_value();
            if(v) {
                ++coverage;
                CHECK(v->code[3]==src[3]+3 && v->code.size()==src.size()+15);
                auto other=src;
                other.back()^=1;
                CHECK(!marker_coverage_variant(other));
            } else v=fragment || light_program(src,false)==LightProgram::Reflection ?
                reflection_variant(src,fragment) : vertex_variant(src);
            if(!v) continue;
            CHECK(!vertex_variant(v->code));
            CHECK(!reflection_variant(v->code,fragment));
            CHECK(!marker_coverage_variant(v->code));
            ++success;direct+=!v->matrices;
            markers+=v->light==LightProgram::Marker && !coverage_shader;
            std::ofstream dst(fs::path(argv[2])/file.path().filename(),std::ios::binary);
            CHECK(dst.write(reinterpret_cast<const char*>(v->code.data()),v->code.size()*4));
        }
        std::cout<<"Modules="<<total<<" variants="<<success<<" direct="<<direct<<" markers="<<markers<<" coverage="<<coverage<<"\n";
        CHECK(success);
    }
    std::cout<<"Atlas clip and tile checks passed.\n";
}
