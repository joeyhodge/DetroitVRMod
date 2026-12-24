#include "common/QuanticTemporalCamera.hpp"
#include "engine/StockTemporalHistory.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr::stereo;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)
Matrix4 save(const glm::mat4& m) { Matrix4 a;std::memcpy(a.data(),glm::value_ptr(m),64);return a; }
bool close(const Matrix4& a, const Matrix4& b) {
    for(size_t i=0;i<16;++i) if(!std::isfinite(a[i]) || std::abs(a[i]-b[i])>.0005f*std::max(1.0f,std::abs(b[i]))) return false;
    return true;
}
template<class T> T load(const std::filesystem::path& path) {
    CHECK(std::filesystem::file_size(path)==sizeof(T));T value;
    std::ifstream f(path,std::ios::binary); CHECK(f.read(reinterpret_cast<char*>(&value),sizeof(value))); return value;
}
void stock_history(const Matrix4& identity,const Matrix4& crop) {
    using H=detroitvr::StockTemporalHistory;
    H h;
    const auto pair=[&](uint64_t seq) {
        H::Pair p{{1,2,3,4,5,6,1280,720,crop},seq};
        for(unsigned e=0;e<2;++e) {
            const auto frame=seq*2+e;
            p.eyes[e]={identity,frame,100+frame,200+frame,300+frame,400+frame,frame-2,98+frame,198+frame};
            p.eyes[e].unjittered[12]=float(seq)*(e ? -1.f : 1.f);
        }
        return p;
    };
    const auto finish=[&](uint64_t ticket,bool fail=false,bool cut=false) {
        CHECK(h.retire(ticket,1,H::Done::Producer,!fail)==H::Status::Pending);
        CHECK(h.retire(ticket,1,H::Done::Producer,true)==H::Status::Stale);
        CHECK(h.retire(ticket-1,0,H::Done::Producer,true)==H::Status::Stale);
        CHECK(h.retire(ticket,1,H::Done::LastReader,true)==H::Status::Pending);
        if(cut) h.invalidate();
        CHECK(h.retire(ticket,0,H::Done::Producer,true)==H::Status::Pending);
        CHECK(h.busy() && !h.begin(pair(40)));
        CHECK(h.retire(ticket,0,H::Done::LastReader,true)==
              (fail||cut ? H::Status::Discarded : H::Status::Published));
    };
    for(uint64_t i=1;i<=3;++i) {
        auto w=h.begin(pair(i));
        CHECK(w && w->blend==(i>1) && w->destination==(i%2) && w->source!=w->destination);
        if(i==3) {
            CHECK(w->matrices[0].previous[12]==0.f && w->matrices[1].previous[12]==1.f);
            CHECK(w->matrices[0].previous_previous[12]==-.5f && w->matrices[1].previous_previous[12]==1.5f);
        }
        finish(w->ticket);
    }
    for(unsigned n=0;n<12;++n) {
        auto p=pair(4+2*n);
        auto w=h.begin(p);CHECK(w);
        finish(w->ticket,n==0,n==1);
        p=pair(p.schedule+1);
        switch(n) {
        case 2: ++p.context.space;break;
        case 3: ++p.context.cut;break;
        case 4: ++p.context.calibration;break;
        case 5: ++p.context.width;break;
        case 6: ++p.context.session;break;
        case 7: ++p.context.allocation;break;
        case 8: --p.eyes[1].motion_from_tick;break;
        case 9: ++p.eyes[0].model_from;break;
        case 10: ++p.eyes[1].skin_from;break;
        case 11: ++p.schedule;break;
        }
        w=h.begin(p);CHECK(w && !w->blend);
        CHECK(close(w->matrices[0].previous,crop) && close(w->matrices[1].previous_previous,crop));
        finish(w->ticket);
    }
    auto p=pair(30);p.same_simulation=true;
    CHECK(!h.begin(p));
    p.eyes[1].tick=p.eyes[0].tick;
    CHECK(!h.begin(p)); // Different animation samples.
    p.eyes[1].model_sample=p.eyes[0].model_sample;p.eyes[1].skin_sample=p.eyes[0].skin_sample;
    p.eyes[1].color_writer=p.eyes[0].color_writer;CHECK(!h.begin(p));
}
int main(int argc,char** argv) {
    const auto identity=save(glm::mat4{1});
    auto crop=identity;crop[0]=crop[5]=crop[12]=crop[13]=.5f;
    stock_history(identity,crop);
    auto previous=identity;previous[12]=2;
    auto earlier=identity;earlier[13]=4;
    auto current=identity;current[12]=4;
    QuanticTemporalMatrices result;
    CHECK(prepare_quantic_temporal_matrices(current,previous,earlier,crop,result));
    auto expected=crop;expected[12]=-.5f;
    CHECK(close(result.previous,expected));
    expected=crop;expected[12]=-1.5f;expected[13]=2.5f;
    CHECK(close(result.previous_previous,expected));
    const auto original=result;
    auto bad=crop;bad[2]=.1f;
    CHECK(!prepare_quantic_temporal_matrices(current,previous,earlier,bad,result));
    CHECK(result.previous==original.previous && result.previous_previous==original.previous_previous);
    for(size_t i=0;i<16;++i) {
        bad=current;bad[i]=std::numeric_limits<float>::quiet_NaN();
        CHECK(!prepare_quantic_temporal_matrices(bad,previous,earlier,crop,result));
    }
    CHECK(!prepare_quantic_temporal_matrices({},previous,earlier,crop,result));
    CHECK(!prepare_quantic_temporal_matrices(current,{},earlier,crop,result));
    CHECK(!prepare_quantic_temporal_matrices(current,previous,{},crop,result));
    bad=crop;bad[5]=-.5f;CHECK(prepare_quantic_temporal_matrices(current,previous,earlier,bad,result));
    bad=crop;bad[0]=.6f;CHECK(!prepare_quantic_temporal_matrices(current,previous,earlier,bad,result));
    bad=crop;bad[5]=0;CHECK(!prepare_quantic_temporal_matrices(current,previous,earlier,bad,result));
    std::vector<std::byte> bytes(496,std::byte{0xa5}),out;
    CHECK(prepare_quantic_taa_constants(bytes,current,previous,earlier,crop,out));
    CHECK(std::equal(bytes.begin()+128,bytes.end(),out.begin()+128));
    CHECK(std::all_of(bytes.begin(),bytes.end(),[](auto b){return b==std::byte{0xa5};}));
    const auto good=out;
    CHECK(!prepare_quantic_taa_constants(std::span(bytes).first(495),current,previous,earlier,crop,out) && out==good);
    bytes.push_back(std::byte{0});
    CHECK(!prepare_quantic_taa_constants(bytes,current,previous,earlier,crop,out) && out==good);
    CHECK(argc==1 || argc==2);
    size_t cases=0;
    if(argc==2) for(const auto& entry:std::filesystem::directory_iterator(argv[1])) {
        const auto name=entry.path().filename().string();
        if(!name.ends_with("-input.bin")) continue;
        const auto input=load<std::array<Matrix4,4>>(entry.path());
        const auto native=load<QuanticTemporalMatrices>(entry.path().parent_path()/(name.substr(0,name.size()-10)+"-expected.bin"));
        CHECK(prepare_quantic_temporal_matrices(input[0],input[1],input[2],input[3],result));
        CHECK(close(result.previous,native.previous) && close(result.previous_previous,native.previous_previous));
        ++cases;
    }
    CHECK(argc==1 || cases>=64);
    std::cout<<"TAA matrix/tail tests passed; original-code comparisons="<<cases<<"\n";
}
