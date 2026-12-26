#include "common/QuanticShaderContract.hpp"
#include "common/QuanticSceneColorCoverage.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <spirv_reflect.h>

using namespace detroitvr;
void require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
bool has(const std::vector<uint32_t>& words, QuanticCameraBufferRole role) {
    const auto result = reflect_quantic_camera_contract(words);
    return std::any_of(result.bindings.begin(), result.bindings.end(), [&](const auto& b) { return b.role == role; });
}
template<class Fn> std::vector<uint32_t> change(std::vector<uint32_t> words, Fn fn) {
    unsigned changes{};
    for (size_t i = 5; i < words.size(); i += words[i] >> 16) {
        changes += fn(words.data() + i, words[i] & 65535, words[i] >> 16);
    }
    require(changes != 0, "mutation actually changes fixture");
    return words;
}
int run(int argc, char** argv) {
    using Color=QuanticSceneColorShader;
    if(argc==4 && std::string_view(argv[1])=="--stock-taa-area") {
        std::ifstream in{argv[2],std::ios::binary|std::ios::ate};
        require(in.tellg()==std::streamoff(kStockTaaDownsampleBytes),"expected captured downsample module");
        std::vector<uint32_t> words(kStockTaaDownsampleBytes/4);
        in.seekg(0);
        require(bool(in.read(reinterpret_cast<char*>(words.data()),kStockTaaDownsampleBytes)),"read area module");
        const auto before=words;
        auto current=stock_taa_area_color(words);
        require(current && words==before && !stock_taa_current_color(words),"only replace the area program privately");
        const auto a=reflect_quantic_camera_contract(words),b=reflect_quantic_camera_contract(*current);
        require(!stock_current_taa(a.temporal_shader) && stock_current_taa(b.temporal_shader) &&
            b.temporal_shader==QuanticTemporalShader::StockTaaAreaColor,"area program has its own identity");
        require(a.access_complete && b.access_complete && a.entry==b.entry && a.stage==b.stage &&
            a.resources==b.resources && !b.resources.empty(),"unchanged area program resource ABI");
        const auto& code=*current;
        constexpr auto pack=0x76f0/4+12+2-7;
        require(code[pack-5]==((5u<<16)|SpvOpFDiv) && code[pack-3]==4715 &&
            code[pack]==((9u<<16)|SpvOpVectorShuffle) && code[pack+4]==4715,
            "pack the current linear area average, not the previous color");
        require(std::equal(words.begin()+0x976c/4+5,words.end(),code.begin()+pack+5,code.end()),
            "preserve the HDR pack, flags, contour writes and output gates");
        require(!stock_taa_area_color(code) && !stock_taa_area_color(std::span(words).first(words.size()-1)),
            "reject repeated or truncated area input");
        words[2]^=1;
        require(!stock_taa_area_color(words),"reject other downsamplers of the same size");
        std::ofstream out{argv[3],std::ios::binary};
        require(bool(out.write(reinterpret_cast<const char*>(code.data()),sizeof(code))),"write area validation module");
        return 0;
    }
    require(!stock_taa_area_color(std::vector<uint32_t>(kStockTaaDownsampleBytes/4)),
        "never replace by module size alone");
    if((argc==3 || argc==4) && (std::string_view(argv[1])=="--stock-taa-current" ||
                               std::string_view(argv[1])=="--stock-taa-depth")) {
        std::ifstream in{argv[2],std::ios::binary|std::ios::ate};
        require(in.tellg()==std::streamoff(kStockTaaBytes),"expected captured TAA compute module");
        std::vector<uint32_t> words(kStockTaaBytes/4);
        in.seekg(0);
        require(bool(in.read(reinterpret_cast<char*>(words.data()),kStockTaaBytes)),"read complete TAA module");
        const auto before=words;
        auto current=stock_taa_current_color(words);
        require(current && words==before,"only transform a private copy");
        const auto a=reflect_quantic_camera_contract(words),b=reflect_quantic_camera_contract(*current);
        require(a.temporal_shader==QuanticTemporalShader::MonoTaa &&
            b.temporal_shader==QuanticTemporalShader::StockTaaCurrentColor,"distinct TAA program identities");
        require(a.access_complete && b.access_complete && a.entry==b.entry && a.stage==b.stage &&
            a.resources==b.resources && !b.resources.empty(),"unchanged TAA resource ABI");
        const auto& code=*current;
        constexpr auto join=0x8a68/4+4;
        require(code[join]==((7u<<16)|SpvOpPhi) && code[join+2]==5266 && code[join+3]==2139 &&
            code[join+4]==2191 && code[join+5]==5208 && code[join+6]==2110,"current center from each path");
        require(std::equal(words.begin()+0x8b64/4,words.end(),code.begin()+join+7,code.end()),
            "bit-identical HDR pack and output stores");
        require(!stock_taa_current_color(code) && !stock_taa_current_color(std::span(words).first(words.size()-1)),
            "reject repeated or truncated input");
        words[2]^=1;
        require(!stock_taa_current_color(words),"reject even matching offsets on unknown code");
        if(std::string_view(argv[1])=="--stock-taa-depth") {
            (*current)[2]^=1;
            require(!stock_taa_center_depth(*current),"reject unknown TAA modules");
            (*current)[2]^=1;
            require(stock_taa_center_depth(*current) && !stock_taa_center_depth(*current),
                "apply the current-depth control once only");
            const auto d=reflect_quantic_camera_contract(code);
            require(d.temporal_shader==QuanticTemporalShader::StockTaaCurrentColorDepth &&
                d.access_complete && d.entry==b.entry && d.stage==b.stage && d.resources==b.resources,
                "center-depth control has a distinct identity and unchanged access contract");
        }
        if(argc==4) {
            std::ofstream out{argv[3],std::ios::binary};
            require(bool(out.write(reinterpret_cast<const char*>(code.data()),sizeof(code))),"write TAA validation module");
        }
        return 0;
    }
    if(argc==4 && std::string_view(argv[1])=="--stock-focus") {
        std::ifstream in{argv[2],std::ios::binary|std::ios::ate};
        const auto bytes=in.tellg();
        require(bytes==8004 || bytes==8056,"expected captured DoF compute module");
        std::vector<uint32_t> words(size_t(bytes)/4),output(words.size());
        in.seekg(0);
        require(bool(in.read(reinterpret_cast<char*>(words.data()),bytes)),"read complete module");
        const auto before=words;
        require(stock_sharp_focus(words,output) && before==words,"only replace a copy of a known capture");
        unsigned changed{};
        for(size_t i=0;i<words.size();++i) if(words[i]!=output[i]) {
            require(words[i]==(bytes==8004 ? 803 : 823) && output[i]==(bytes==8004 ? 352 : 367) &&
                (words[i-3]&65535)==SpvOpCompositeExtract && words[i+1]==changed,"only final RGB extracts change");
            ++changed;
        }
        require(changed==3,"exactly three RGB extracts");
        auto sentinel=output;
        words[2]^=1;
        require(!stock_sharp_focus(words,sentinel) && sentinel==output,"unknown program fails closed");
        require(!stock_sharp_focus(output,sentinel),"no double replacement");
        std::ofstream out{argv[3],std::ios::binary};
        require(bool(out.write(reinterpret_cast<const char*>(output.data()),bytes)),"write validation output");
        return 0;
    }
    if(argc==3 && std::string_view(argv[1])=="--raster-write-footprint") {
        std::ifstream input{argv[2],std::ios::binary|std::ios::ate};
        const auto size=input.tellg();
        require(size>20 && size<65536 && size%4==0,"read-only vertex fixture size");
        std::vector<uint32_t> words(static_cast<size_t>(size/4));
        input.seekg(0);require(bool(input.read(reinterpret_cast<char*>(words.data()),size)),"read vertex fixture");
        const auto c=reflect_quantic_camera_contract(words);
        require(c.stage==SPV_REFLECT_SHADER_STAGE_VERTEX_BIT && c.external_writes_excluded,"ordinary vertex outputs stay on the graphics path");
        size_t after_entry{};
        uint32_t entry{};
        for(size_t i=5;i<words.size();i+=words[i]>>16)
            if((words[i]&65535)==SpvOpEntryPoint) {entry=words[i+2];after_entry=i+(words[i]>>16);break;}
        require(entry && after_entry,"vertex entry located");
        const uint32_t xfb[]{(3u<<16)|SpvOpExecutionMode,entry,SpvExecutionModeXfb};
        const uint32_t cap[]{(2u<<16)|SpvOpCapability,SpvCapabilityTransformFeedback};
        words.insert(words.begin()+after_entry,std::begin(xfb),std::end(xfb));
        words.insert(words.begin()+5,std::begin(cap),std::end(cap));
        const auto with_xfb=reflect_quantic_camera_contract(words);
        require(with_xfb.access_complete && !with_xfb.external_writes_excluded,"transform feedback bypasses shader descriptors");
        return 0;
    }
    if(argc==5 && std::string_view(argv[1])=="--ssr-producers") {
        for(int i=2;i<argc;++i) {
            std::ifstream input{argv[i],std::ios::binary|std::ios::ate};
            const auto size=input.tellg();
            require(size>20 && size<20000 && size%4==0,"captured producer shader");
            std::vector<uint32_t> words(static_cast<size_t>(size/4));
            input.seekg(0);
            require(bool(input.read(reinterpret_cast<char*>(words.data()),size)),"read producer shader");
            auto shader=reflect_quantic_camera_contract(words);
            const auto expected=i==2 ? QuanticTemporalShader::NativeSsrMip0 : QuanticTemporalShader::NativeSsrDownsample;
            require(shader.access_complete && (i==4 ? shader.motion_shader==QuanticMotionShader::SsrDepthFragment :
                shader.temporal_shader==expected),"exact SSR producer fingerprint");
            words[2]^=1;
            shader=reflect_quantic_camera_contract(words);
            require(shader.temporal_shader==QuanticTemporalShader::Unknown && shader.motion_shader==QuanticMotionShader::Unknown,
                "ABI-compatible impostor gets no producer receipt");
        }
        return 0;
    }
    if(argc==3 && std::string_view(argv[1])=="--ssr-rays") {
        std::ifstream input{argv[2],std::ios::binary|std::ios::ate};
        const auto size=input.tellg();
        require(size==63088,"captured SSR ray shader size");
        std::vector<uint32_t> words(static_cast<size_t>(size/4));
        input.seekg(0);
        require(bool(input.read(reinterpret_cast<char*>(words.data()),size)),"read captured SSR rays");
        const auto result=reflect_quantic_camera_contract(words);
        require(result.access_complete && result.temporal_shader==QuanticTemporalShader::NativeSsrRays &&
            result.stage==SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT,"pin exact native ray shader");
        uint32_t mask{};
        for(const auto& r:result.resources) {
            require(r.set==0 && r.count==1 && (r.binding==52 || r.binding<32),"exact ray binding inventory");
            if(r.binding!=52) mask|=1u<<r.binding;
            require(r.read_only==(r.binding!=16 && r.binding!=17),"two native ray outputs");
        }
        require(mask==0x3046fu,"expected B0/1/2/3/5/6/10/16/17");
        words[2]^=1u;
        require(reflect_quantic_camera_contract(words).temporal_shader==QuanticTemporalShader::Unknown,
            "same bindings are not exact native code");
        return 0;
    }
    if(argc==3 && std::string_view(argv[1])=="--ssr-composite") {
        std::ifstream input{argv[2],std::ios::binary|std::ios::ate};
        const auto size=input.tellg();
        require(size==12592,"captured SSR composite size");
        std::vector<uint32_t> words(static_cast<size_t>(size/4));
        input.seekg(0);
        require(bool(input.read(reinterpret_cast<char*>(words.data()),size)),"read captured SSR composite");
        const auto result=reflect_quantic_camera_contract(words);
        require(result.access_complete && result.scene_color_shader==Color::SsrComposite &&
            result.stage==SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT,"pin only exact SSR composite");
        words[2]^=1u;
        require(reflect_quantic_camera_contract(words).scene_color_shader==Color::Unknown,"same ABI is not exact code");
        return 0;
    }
    if(argc>=3 && std::string_view(argv[1])=="--vertex-matrix-reader") {
        require((argc-2)%2==0,"mode and file pairs");
        for(int n=2;n<argc;n+=2) {
            const std::string_view mode=argv[n];
            require(mode=="indexed" || mode=="direct" || mode=="rejected","expected vertex contract");
            std::ifstream input{argv[n+1],std::ios::binary|std::ios::ate};
            const auto size=input.tellg();
            require(size>=20 && size<65536 && size%4==0,"captured shader size");
            std::vector<uint32_t> words(size_t(size/4));
            input.seekg(0);
            require(bool(input.read(reinterpret_cast<char*>(words.data()),size)),"read captured shader");
            const auto result=reflect_quantic_camera_contract(words);
            require(result.indexed_matrix_reader==(mode=="indexed") &&
                result.direct_pass_matrix_reader==(mode=="direct"),"captured vertex mode pin");
            words[2]^=1u;
            const auto changed=reflect_quantic_camera_contract(words);
            require(!changed.indexed_matrix_reader && !changed.direct_pass_matrix_reader,"same ABI is not exact code");
        }
        return 0;
    }
    if(argc==3 && std::string_view(argv[1])=="--scene-zone-reflection") {
        std::ifstream input{argv[2],std::ios::binary|std::ios::ate};
        const auto size=input.tellg();
        require(size==15416,"captured specular reflection shader size");
        std::vector<uint32_t> words(size_t(size/4));
        input.seekg(0);
        require(bool(input.read(reinterpret_cast<char*>(words.data()),size)),"read original specular reflection");
        const auto reflected=reflect_quantic_camera_contract(words);
        require(reflected.scene_zone_reflection && reflected.stage==SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT &&
            std::any_of(reflected.resources.begin(),reflected.resources.end(),[](const auto& r) {
                return r.set==0 && r.binding==9 && r.count==1 && r.read_only;
            }),"pinned reflection uses the immutable b9 scene-zone slot");
        words[2]^=1u;
        require(!reflect_quantic_camera_contract(words).scene_zone_reflection,"similar shader is not a scene-zone proof");
        return 0;
    }
    if(argc==3 && std::string_view(argv[1])=="--ao-reader") {
        std::ifstream input{argv[2],std::ios::binary|std::ios::ate};
        const auto size=input.tellg();
        require(size==43700,"captured AO reader size");
        std::vector<uint32_t> reader(static_cast<size_t>(size/4));
        input.seekg(0);
        require(bool(input.read(reinterpret_cast<char*>(reader.data()),size)),"read captured AO reader");
        auto reflected=reflect_quantic_camera_contract(reader);
        require(reflected.parsed && reflected.occlusion_color_outputs==5,"AO feeds RGB at locations 0 and 2 only");
        reader[2]^=1u; // Generator id only; same descriptor reflection but different bytes.
        reflected=reflect_quantic_camera_contract(reader);
        require(reflected.parsed && !reflected.occlusion_color_outputs,"unknown binary gets no AO-use certificate");
        return 0;
    }
    require(argc == 2, "synthetic SPIR-V fixture required");
    {
        std::array<int32_t,24> constants{0,0,1920,1080};
        const auto bytes=std::as_bytes(std::span(constants));
        const auto full=[&](std::array<uint32_t,3> groups={240,135,1}) {
            return quantic_full_scene_color_dispatch(Color::SsrComposite,bytes,1920,1080,groups);
        };
        require(quantic_scene_color_binding(Color::SsrComposite)==5 &&
            quantic_scene_color_image_mask(Color::SsrComposite)==0xfd,"exact SSR sample inventory");
        require(full() && !full({239,135,1}) && !full({240,136,1}) && !full({240,135,2}),"exact SSR coverage");
        require(!quantic_full_scene_color_dispatch(Color::SsrComposite,bytes.first(95),1920,1080,{240,135,1}),
            "truncated uniform is not coverage");
        constants[16]=1;
        require(full(),"tiled branch writes scene");
        constants[16]=2;
        require(!full(),"unsupported tile selector");
        constants[16]=0;constants[17]=1;
        require(!full(),"debug fringe branch bypasses reflections");
        constants[17]=0;constants[0]=1;
        require(!full(),"offset viewport is not full coverage");
        constants[0]=0;constants[2]=1919;
        require(!full(),"scissored viewport is not full coverage");
    }
    std::ifstream file{argv[1], std::ios::binary | std::ios::ate};
    const auto size = file.tellg();
    require(size >= 20 && size < 65536 && size % 4 == 0, "fixture size");
    std::vector<uint32_t> words(static_cast<size_t>(size / 4));
    file.seekg(0); require(bool(file.read(reinterpret_cast<char*>(words.data()), size)), "fixture read");
    const auto positive = reflect_quantic_camera_contract(words);
    require(positive.parsed && positive.bindings.size() == 3, "all three exact ABIs recognized");
    require(positive.access_complete && positive.stage==SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT && positive.entry=="main",
        "actual stage/entry and logical descriptor access reflected");
    require(!positive.external_writes_excluded,"storage writer is not attachment-only");
    const auto readonly=[&](const QuanticShaderContract& c,uint32_t binding) {
        const auto it=std::find_if(c.resources.begin(),c.resources.end(),[&](const auto& r){return r.set==0 && r.binding==binding;});
        require(it!=c.resources.end(),"resource binding exists");return it->read_only;
    };
    require(readonly(positive,28) && !readonly(positive,44),"viewport is read-only; generated output is writable");
    auto mixed=words;uint32_t generated_type{};size_t first_type{};
    for(size_t i=5;i<words.size();i+=words[i]>>16) {
        const auto* w=words.data()+i;const auto n=w[0]>>16,op=w[0]&65535;
        if(op==SpvOpTypeVoid && !first_type) first_type=i;
        if(op==SpvOpTypeStruct && n==6 && w[2]==w[3] && w[3]==w[4] && w[4]==w[5]) generated_type=w[1];
    }
    require(first_type && generated_type,"synthetic four-matrix record located");
    const uint32_t one_member[]{(4u<<16)|SpvOpMemberDecorate,generated_type,0,SpvDecorationNonWritable};
    mixed.insert(mixed.begin()+first_type,std::begin(one_member),std::end(one_member));
    require(!readonly(reflect_quantic_camera_contract(mixed),44),"ONE read-only member must not protect other writable members");
    auto no_readonly=change(words,[](auto* w,auto op,auto n) {
        if(op==SpvOpMemberDecorate && n==4 && w[3]==SpvDecorationNonWritable) {w[3]=SpvDecorationCoherent;return 1;}
        if(op==SpvOpDecorate && n==3 && w[2]==SpvDecorationNonWritable) {w[2]=SpvDecorationCoherent;return 1;}
        return 0;
    });
    require(!readonly(reflect_quantic_camera_contract(no_readonly),28),"missing readonly annotation is not inferred from role/name");
    std::vector<uint32_t> stripped(words.begin(), words.begin() + 5);
    for (size_t i = 5; i < words.size(); i += words[i] >> 16) {
        const auto op = words[i] & 65535;
        if (op != SpvOpName && op != SpvOpMemberName)
            stripped.insert(stripped.end(), words.begin() + i, words.begin() + i + (words[i] >> 16));
    }
    require(reflect_quantic_camera_contract(stripped).bindings == positive.bindings, "no dependency on debug names");
    require(reflect_quantic_camera_contract(stripped).resources==positive.resources,"access proof is name independent too");
    const auto wrong_stride = change(words, [](auto* w, auto op, auto count) {
        if (op == SpvOpMemberDecorate && count == 5 && w[3] == SpvDecorationMatrixStride) { w[4] = 32; return 1; }
        return 0;
    });
    require(reflect_quantic_camera_contract(wrong_stride).bindings.empty(), "reject wrong matrix stride INCLUDING matrix arrays");
    const auto row_major = change(words, [](auto* w, auto op, auto) {
        if (op == SpvOpMemberDecorate && w[3] == SpvDecorationColMajor) { w[3] = SpvDecorationRowMajor; return 1; }
        return 0;
    });
    require(reflect_quantic_camera_contract(row_major).bindings.empty(), "reject row-major matrices");
    const auto wrong_viewport = change(words, [](auto* w, auto op, auto count) {
        if (op == SpvOpDecorate && count == 4 && w[2] == SpvDecorationArrayStride && w[3] == 400) { w[3] = 416; return 1; }
        return 0;
    });
    require(!has(wrong_viewport, QuanticCameraBufferRole::ViewportInput) && has(wrong_viewport, QuanticCameraBufferRole::PassCamera),
        "reject changed viewport ABI without rejecting unrelated valid pass");
    const auto wrong_eye = change(words, [](auto* w, auto op, auto count) {
        if (op == SpvOpMemberDecorate && count == 5 && w[3] == SpvDecorationOffset && w[4] == 1696) { w[4] = 1712; return 1; }
        return 0;
    });
    require(!has(wrong_eye, QuanticCameraBufferRole::PassCamera), "reject wrong camera position offset");
    const auto wrong_struct_array = change(words, [](auto* w, auto op, auto count) {
        if (op == SpvOpDecorate && count == 4 && w[2] == SpvDecorationArrayStride && w[3] == 320) { w[3] = 336; return 1; }
        return 0;
    });
    require(!has(wrong_struct_array, QuanticCameraBufferRole::PassCamera), "reject S_PASS_MATRICES stride mismatch");
    const auto relocated = change(words, [](auto* w, auto op, auto count) {
        if (op == SpvOpDecorate && count == 4 && w[2] == SpvDecorationBinding) { w[3] += 100; return 1; }
        return 0;
    });
    require(reflect_quantic_camera_contract(relocated).bindings.size() == 3, "reflect binding location, never hardcode it");
    auto truncated = words; truncated[5] = (0xffffu << 16) | (truncated[5] & 65535);
    require(!reflect_quantic_camera_contract(truncated).parsed, "reject incomplete instruction framing");
    auto zero_words = words; zero_words[5] = 0;
    require(!reflect_quantic_camera_contract(zero_words).parsed, "reject zero-length instruction");
    require(!reflect_quantic_camera_contract({}).parsed, "reject empty module");
    std::cout << "Name-independent exact camera ABI reflection and negative layout tests passed\n";
    return 0;
}

int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
