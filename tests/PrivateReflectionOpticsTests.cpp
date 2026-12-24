#include "common/PrivateClusterEyeInputs.hpp"
#include "common/PrivateReflectionClusterOptics.hpp"
#include "common/PrivateReflectionProbeOwnership.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace detroitvr;
using namespace detroitvr::stereo;

namespace {

void require(bool condition,const char* message) {
    if(!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

template<class T>
T at(const auto& bytes,size_t offset) {
    T out;
    std::memcpy(&out,bytes.data()+offset,sizeof(out));
    return out;
}

void put(auto& bytes,size_t offset,const auto& value) {
    std::memcpy(bytes.data()+offset,&value,sizeof(value));
}

PrivateReflectionOptics fixture() {
    const Matrix4 projection{2,0,0,0, 0,4,0,0, 0,0,1e-5f,-1, 0,0,.1f,0};
    const Matrix4 jittered_inverse{.5f,0,0,0, 0,.25f,0,0, 0,0,0,10, .001f,-.001f,-1,1e-4f};
    auto jittered=projection;
    jittered[8]=.002f;
    jittered[9]=-.004f;
    Matrix4 view{1,0,0,0, 0,1,0,0, 0,0,1,0, -1,-2,-3,1};
    auto inverse_view=view;
    inverse_view[12]=1;
    inverse_view[13]=2;
    inverse_view[14]=3;
    auto unjittered_inverse=jittered_inverse;
    unjittered_inverse[12]=unjittered_inverse[13]=0;
    PrivateReflectionOptics original{};
    original.reflection[9]=std::byte{0x5a};
    put(original.reflection,64,jittered_inverse);
    put(original.reflection,128,projection[10]);
    put(original.reflection,132,projection[14]/10000.f);
    put(original.reflection,144,std::array{0.f,0.f,1.f,1.f});
    put(original.reflection,176,1u);
    put(original.reflection,188,10000.f);
    put(original.sss,0,std::array{.01f,.02f,.003f,.004f,3.f,14.f,15.f,16.f,
        projection[10],projection[14],10000.f,projection[5]});
    put(original.fog_common,64,unjittered_inverse);
    put(original.fog_common,384,1.25f);
    put(original.fog_common,392,std::array{1920u,1080u});
    put(original.fog_common,416,std::array{1.f,1.f,0.f,0.f});
    put(original.fog_common,448,std::array{240u,135u,64u,32400u});
    put(original.fog_common,496,.1f);
    put(original.fog_pass,128,view);
    put(original.fog_pass,192,inverse_view);
    put(original.fog_pass,256,jittered);
    put(original.fog_pass,1408,projection);
    put(original.fog_pass,1696,std::array{1.f,2.f,3.f,1.f});
    return original;
}

PrivateCameraFamily family(const PrivateReflectionOptics& original) {
    PrivateCameraFamily result{};
    result.authored.view=at<Matrix4>(original.fog_pass,128);
    result.authored.projection=at<Matrix4>(original.fog_pass,1408);
    result.authored_jittered_projection=at<Matrix4>(original.fog_pass,256);
    for(uint32_t i{};i<2;++i) {
        auto& eye=result.eyes[i];
        const auto center_shift=i==0 ? -.12f : .12f;
        eye.projection=result.authored_jittered_projection;
        eye.unjittered_projection=result.authored.projection;
        for(auto* projection:{&eye.projection,&eye.unjittered_projection}) {
            (*projection)[0]*=1.2f;
            (*projection)[5]*=.82f;
            (*projection)[8]+=center_shift;
        }
        eye.inverse_view=at<Matrix4>(original.fog_pass,192);
        eye.inverse_view[12]+=center_shift;
    }
    return result;
}

bool equal(const PrivateReflectionOptics& a,const PrivateReflectionOptics& b) {
    return a.reflection==b.reflection && a.sss==b.sss && a.fog_common==b.fog_common && a.fog_pass==b.fog_pass;
}

void verify(const PrivateReflectionOptics& original) {
    const auto cameras=family(original);
    std::array<PrivateReflectionOptics,2> outputs{};
    const auto original_lens=private_reflection_lens(original.reflection);
    require(original_lens.has_value(),"original reflection layout");
    for(uint32_t i{};i<2;++i) {
        auto& output=outputs[i];
        const auto& applied=cameras.eyes[i];
        require(prepare_private_reflection_optics(original,cameras,i,output),"prepare from authored reflection, SSS and fog");
        const auto lens=private_reflection_lens(output.reflection);
        const auto sss=private_sss_camera(output.sss);
        const auto fog=private_ssr_fog_camera(output.fog_common,output.fog_pass,{30,17,64});
        require(lens && lens->lane==original_lens->lane && lens->matches(applied.projection,original_lens->far_plane),
            "reflection inverse projection uses the selected jittered eye");
        require(sss && sss->matches(applied.projection,original_lens->far_plane),"SSS focal length uses the selected eye");
        require(fog && private_ssr_fog_matches(*fog,applied.unjittered_projection,applied.inverse_view),
            "fog uses selected unjittered lens and inverse-view position");
        auto restored=output;
        const auto lane_offset=lens->lane*sizeof(Matrix4);
        const auto restore=[](auto& target,const auto& source,size_t offset,size_t bytes) {
            std::memcpy(target.data()+offset,source.data()+offset,bytes);
        };
        restore(restored.reflection,original.reflection,lane_offset,64);
        restore(restored.sss,original.sss,44,4);
        restore(restored.fog_common,original.fog_common,64,64);
        restore(restored.fog_pass,original.fog_pass,192,64);
        restore(restored.fog_pass,original.fog_pass,1696,16);
        require(equal(restored,original),"preserve all bytes outside the certified fields");
        PrivateReflectionOptics repeated{};
        require(prepare_private_reflection_optics(output,cameras,i,repeated) && equal(output,repeated),
            "accept already applied constants without changing them again");
    }
    require(outputs[0].reflection!=outputs[1].reflection && outputs[0].fog_pass!=outputs[1].fog_pass,
        "reflection and volume do not reuse the opposite eye constants");
    auto rejected=original;
    require(!prepare_private_reflection_optics(outputs[1],cameras,0,rejected) && equal(rejected,original),
        "reject opposite eye and preserve destination");
    require(!prepare_private_reflection_optics(original,cameras,2,rejected),"reject invalid eye");
    auto invalid=original;
    put(invalid.sss,32,2.f);
    require(!prepare_private_reflection_optics(invalid,cameras,0,rejected),"reject foreign SSS depth");
    invalid=original;
    put(invalid.fog_pass,1696,at<float>(original.fog_pass,1696)+50.f);
    require(!prepare_private_reflection_optics(invalid,cameras,0,rejected),"reject foreign fog origin");
    invalid=original;
    put(invalid.reflection,184,1u);
    require(!prepare_private_reflection_optics(invalid,cameras,0,rejected),"reject unsupported reflection branch");
    invalid=original;
    put(invalid.fog_common,392,3840u);
    require(!prepare_private_reflection_optics(invalid,cameras,0,rejected),"reject unsupported volume shape");
    auto changed_depth=cameras;
    changed_depth.eyes[0].projection[14]*=2;
    require(!prepare_private_reflection_optics(original,changed_depth,0,rejected),"reject changed eye depth convention");
}

void verify_cluster(std::array<std::byte,1840> bytes,const PrivateReflectionOptics& original) {
    const auto cameras=family(original);
    require(private_reflection_cluster_lens(bytes,cameras.authored.projection),"captured authored cluster projection");
    require(!private_reflection_cluster_lens(bytes,cameras.eyes[0].unjittered_projection) &&
        !private_reflection_cluster_lens(bytes,cameras.eyes[1].unjittered_projection),"reject mono cluster for either applied eye");
    for(size_t i{};i<2;++i) {
        const auto& eye=cameras.eyes[i];
        const auto& proj=eye.unjittered_projection;
        const Matrix4 inverse{1.f/proj[0],0,0,0, 0,1.f/proj[5],0,0, 0,0,0,1.f/proj[14],
            proj[8]/proj[0],proj[9]/proj[5],-1,proj[10]/proj[14]};
        put(bytes,1648,proj);put(bytes,1712,inverse);
        require(private_reflection_cluster_lens(bytes,proj) &&
            !private_reflection_cluster_lens(bytes,cameras.eyes[1-i].unjittered_projection) &&
            !private_reflection_cluster_lens(bytes,eye.projection),"cluster uses the matching unjittered eye");
        auto wrong=bytes;
        put(wrong,1712,at<Matrix4>(original.fog_common,64));
        require(!private_reflection_cluster_lens(wrong,proj),"reject fresh lens with stale inverse");
        wrong=bytes;put(wrong,1792,37u);
        require(!private_reflection_cluster_lens(wrong,proj),"reject unsupported grid");
    }
}

void verify_probe_ownership() {
    std::array<std::byte,reflection_probe_bytes> authored{}, actual{};
    std::array<std::byte,cluster_probe_bytes> compact{};
    const Matrix4 identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    auto delta=identity;delta[12]=0.06f;
    auto inverse=identity;inverse[12]=-0.06f;
    const std::array extents{4.f,5.f,6.f,0.f};
    put(authored,0,identity);put(authored,64,identity);put(authored,192,extents);
    put(authored,264,9u);put(authored,268,37u);
    actual=authored;put(actual,64,inverse);
    put(compact,64,delta);put(compact,128,extents);
    require(reflection_probe_retarget(authored,actual,1,delta),"match selected lane, preserve entire ring slice");
    auto generated=authored;
    require(prepare_reflection_probes(authored,generated,1,delta,inverse) && generated==actual,
        "generate exact private B54 from the selected draw's source");
    require(!reflection_probe_retarget(authored,actual,0,delta),"must retarget the lane that 1717 reads");
    require(!reflection_probe_retarget(authored,authored,1,delta),"reject stock probe matrices for shifted eye");
    require(reflection_probe_pair(compact,actual,1,1),"local-to-view and sampled view-to-local agree");
    require(!reflection_probe_pair(compact,actual,0,1,1),"graphics lane must not select compute lane");
    put(compact,0,delta);
    require(reflection_probe_pair(compact,actual,0,1,1),"fixed compute lane and independent graphics lane");
    require(!reflection_probe_pair(compact,actual,1,2),"cannot use absent compact rows");
    auto wrong=actual;put(wrong,264,19u);
    require(!reflection_probe_retarget(authored,wrong,1,delta),"different probe ring payload cannot pass");
    wrong=actual;put(wrong,192,std::array{6.f,4.f,5.f,0.f});
    require(!reflection_probe_pair(compact,wrong,1,1),"reject different compact probe geometry");
    wrong=actual;put(wrong,64,identity);
    require(!reflection_probe_pair(compact,wrong,1,1),"reject stale view-to-local matrix");
    wrong=actual;put(wrong,4*reflection_probe_stride+208,2.f);
    require(!reflection_probe_retarget(authored,wrong,1,delta),"inherited but inactive rows remain exact");
}

void check_cluster_dispatch(const PrivateClusterInputs& original, uint8_t pass,
    const std::vector<std::byte>& full) {
    PrivateCameraFamily cameras{};
    cameras.authored.projection=at<Matrix4>(original.grid,128);
    const auto identity=at<Matrix4>(original.grid,0);
    std::array<PrivateClusterInputs,2> results;
    const auto count=at<uint32_t>(original.fill,36);
    for(uint32_t i=0;i<2;++i) {
        auto& eye=cameras.eyes[i];
        eye.view_delta=eye.inverse_view_delta=identity;
        // Non-commuting rotation/translation to detect reversed multiplication.
        eye.view_delta[0]=eye.view_delta[5]=eye.inverse_view_delta[0]=eye.inverse_view_delta[5]=0;
        eye.view_delta[1]=eye.inverse_view_delta[4]=1;eye.view_delta[4]=eye.inverse_view_delta[1]=-1;
        eye.view_delta[12]=eye.inverse_view_delta[13]=i ? .032f : -.032f;
        eye.unjittered_projection=cameras.authored.projection;
        eye.unjittered_projection[0]*=.73f;eye.unjittered_projection[5]*=.89f;
        eye.unjittered_projection[8]+=(i ? .11f : -.11f);
        auto& actual=results[i];
        require(prepare_private_cluster_inputs(original,pass,cameras,i,actual),"prepare private cluster inputs");
        require(private_cluster_grid_lens(actual.grid,eye.unjittered_projection) &&
            at<float>(actual.fill,64)>at<float>(original.fill,64),"applied lens and expanded cell width");
        if(!original.probes.empty()) {
            auto sampled=full;
            require(prepare_reflection_probes(full,sampled,0,eye.view_delta,eye.inverse_view_delta) &&
                reflection_probe_pair(actual.probes,sampled,0,count),"active compute probes agree with the eye's fragment operands");
            const auto a=std::span(actual.probes);const auto b=std::span(original.probes);
            for(size_t r=0;r<reflection_probe_rows;++r) {
                const auto skip=r<count ? 64u : 0u;
                require(std::ranges::equal(a.subspan(r*cluster_probe_stride+skip,cluster_probe_stride-skip),
                    b.subspan(r*cluster_probe_stride+skip,cluster_probe_stride-skip)),"inactive lane and rows unchanged");
            }
        }
    }
    require(results[0].grid!=results[1].grid && (original.probes.empty() || results[0].probes!=results[1].probes),
        "independent left/right upload bytes");
    const auto saved=results[0];
    cameras.authored.projection[0]*=.9f;
    require(!prepare_private_cluster_inputs(original,pass,cameras,0,results[0]) && results[0]==saved,
        "stale authored lens rejected without publishing partial output");
}

} // namespace

int main(int argc,char* argv[]) {
    const auto basic=fixture();
    verify(basic);
    std::array<std::byte,1840> cluster{};
    constexpr Matrix4 identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    put(cluster,1520,identity);put(cluster,1584,identity);
    put(cluster,1648,at<Matrix4>(basic.fog_pass,1408));
    put(cluster,1712,at<Matrix4>(basic.fog_common,64));
    put(cluster,1792,std::array{36u,20u,48u,720u});
    put(cluster,1808,1.2115276f);put(cluster,1812,5.2115355f);
    put(cluster,1824,0.1f);put(cluster,1828,10.f);put(cluster,1832,1000.f);put(cluster,1836,1.f);
    verify_cluster(cluster,basic);
    verify_probe_ownership();
    PrivateClusterInputs input{};
    std::ranges::copy(std::span(cluster).subspan(1520),input.grid.begin());
    put(input.fill,0,std::array{18u,10u,24u,0u,2u,2u,2u,1u,1u,1u,1000000u,0u,0u,1u,0u,0u});
    for(int z=0;z<24;++z) put(input.fill,64+4*z,float(1+z));
    input.probes.resize(cluster_probe_bytes);
    std::vector<std::byte> full(reflection_probe_bytes);
    const std::array extent{1.f,2.f,3.f,0.f};
    put(input.probes,0,identity);put(input.probes,128,extent);
    put(full,0,identity);put(full,192,extent);
    check_cluster_dispatch(input,5,full);
    if(argc==6 && std::string_view(argv[1])=="--cluster-eye") {
        const auto dir=std::filesystem::path(argv[2]);
        const auto read=[](const auto& path,auto& data) {
            std::ifstream file(path,std::ios::binary);
            require(bool(file.read(reinterpret_cast<char*>(data.data()),data.size())) &&
                file.peek()==std::char_traits<char>::eof(),"read exact captured dispatch operands");
        };
        read(argv[4],full);
        const auto first=std::stoul(argv[5]);
        for(unsigned n=0;n<6;++n) {
            PrivateClusterInputs s;
            const auto id=std::to_string(first+4*n+(n>=3 ? 4u : 0u));
            read(dir/(id+"-b52.bin"),s.fill);read(dir/(id+"-b53.bin"),s.grid);
            if(n%3==1) {s.probes.resize(cluster_probe_bytes);read(argv[3],s.probes);}
            check_cluster_dispatch(s,uint8_t(n<3 ? n+4 : n-2),full);
        }
        std::cout<<"Six captured dispatches passed for both eyes.\n";return 0;
    }
    if(argc==5 && std::string_view(argv[1])=="--probes") {
        const auto read=[&](auto& data,int argument) {
            std::ifstream in(std::filesystem::path(argv[argument]),std::ios::binary);
            require(static_cast<bool>(in.read(reinterpret_cast<char*>(data.data()),data.size())) &&
                in.peek()==std::char_traits<char>::eof(),"read exact captured probe slice");
        };
        std::array<std::byte,cluster_probe_bytes> compact{};
        std::array<std::byte,reflection_probe_bytes> full{};
        read(compact,2);read(full,3);
        const auto count=static_cast<uint32_t>(std::stoul(argv[4]));
        require(reflection_probe_pair(compact,full,0,count),"captured compute and graphics B54 records agree");
        auto shifted=full;
        constexpr float displacement=.0625f;
        auto delta=identity;delta[12]=displacement;
        auto inverse=identity;inverse[12]=-displacement;
        require(prepare_reflection_probes(full,shifted,0,delta,inverse),"retarget only the sampled lane of captured B54");
        require(!reflection_probe_pair(compact,shifted,0,count),"reject the capture's mono compute B54 for shifted draw");
        std::cout << "Verified " << count << " reconstructed probe records and rejected the mono/shifted mismatch.\n";
        return 0;
    }
    if(argc!=1) {
        require((argc==7 || argc==8) && std::string_view(argv[1])=="--capture",
            "usage: --capture data.bin reflection_offset sss_offset fog_common_offset fog_pass_offset [cluster_offset]");
        std::ifstream in(std::filesystem::path(argv[2]),std::ios::binary);
        require(static_cast<bool>(in),"open capture");
        auto read=[&](auto& bytes,int arg) {
            in.seekg(static_cast<std::streamoff>(std::stoull(argv[arg])));
            require(static_cast<bool>(in.read(reinterpret_cast<char*>(bytes.data()),bytes.size())),"read capture interval");
        };
        PrivateReflectionOptics captured{};
        read(captured.reflection,3);
        read(captured.sss,4);
        read(captured.fog_common,5);
        read(captured.fog_pass,6);
        verify(captured);
        if(argc==8) {read(cluster,7);verify_cluster(cluster,captured);}
        std::cout << "Verified archived reflection, SSS and fog bytes for both eyes.\n";
    }
}
