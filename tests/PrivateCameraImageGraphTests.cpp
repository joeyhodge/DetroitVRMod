#include "engine/PrivateCameraImageGraph.hpp"
#include "engine/PrivatePackedWorldConsumption.hpp"
#include "engine/PrivateDepthFootprint.hpp"

#include <cstdlib>
#include <cstring>
#include <iostream>

using namespace detroitvr;
using G=PrivateCameraImageGraph;
using L=G::L;
using D=G::D;
using R=PrivateCameraResources;
using E=R::Submission::Execution;

#define CHECK(x) do { if(!(x)) { std::cerr<<"FAILED line "<<__LINE__<<": " #x "\n";std::exit(1); } } while(0)
template<class T>T h(uint64_t value) {return reinterpret_cast<T>(value);}

L::Operation op(uint64_t ordinal,uint64_t submit=2) {
    return {1,submit,10,12,ordinal,ordinal};
}
R::ImageSlice image(uint64_t n) {
    R::ImageSlice i;
    i.image=h<VkImage>(n);i.view=h<VkImageView>(n+20);i.allocation=h<VkDeviceMemory>(n+40);
    i.image_generation=1;i.view_generation=2;i.allocation_generation=3;i.memory_size=2048;
    i.format=i.storage_format=VK_FORMAT_R16G16B16A16_SFLOAT;i.extent={16,16,1};
    i.samples=VK_SAMPLE_COUNT_1_BIT;i.subresource={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    return i;
}
D::Write write(uint64_t img,uint64_t version,uint64_t event,VkPipelineStageFlags stage=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) {
    return {image(img),op(event),stage,
        static_cast<VkAccessFlags>(stage==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT ?
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT),
        VK_IMAGE_LAYOUT_GENERAL,version};
}
D::Read read(D::Write from,L::Operation reader,L::Operation dependency,uint32_t slot) {
    D::Read r;
    r.source=from;r.operation=reader;r.dependency=dependency;r.token=reader.execution+100;
    r.descriptor_read=true;r.descriptor_set=h<VkDescriptorSet>(88);
    r.set=r.element=0;r.binding=slot;r.binding_generation=7;r.descriptor_generation=8;r.accessed_image=from.image;
    return r;
}

void record_display_store(R::CameraRecording& recording,const PrivateCameraDisplayRoute& route) {
    auto scope=std::make_shared<R::RenderPassScope>();
    scope->render_pass=h<VkRenderPass>(901);scope->render_pass_generation=1;
    scope->framebuffer=h<VkFramebuffer>(902);scope->framebuffer_generation=2;
    scope->single_subpass=true;scope->area.extent={route.output.extent.width,route.output.extent.height};
    auto& color=scope->attachments.emplace_back();
    color.image=route.output;color.roles=R::Color;
    color.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    color.description.finalLayout=route.final_layout;
    recording.render_passes.push_back({route.store.event,R::RenderPassBoundary::Kind::End,scope,{},{}});
}

void submitted_mrt_inventory() {
    constexpr size_t draw_count=356;
    constexpr size_t end=draw_count+2;
    const L::Camera camera{71,72,73,74,0,75,{1,2,3,4,5,6}};
    const L::Member pass{1,L::Route::Direct},generated{2,L::Route::Generated};
    auto scope=std::make_shared<R::RenderPassScope>();
    scope->single_subpass=true;scope->area.extent={16,16};
    auto primary=std::make_shared<R::CameraRecording>();primary->generation=12;
    primary->render_passes={{1,R::RenderPassBoundary::Kind::Begin,{},scope,{}},
        {end,R::RenderPassBoundary::Kind::End,scope,{},{}}};
    auto secondary=std::make_shared<R::CameraRecording>();secondary->generation=13;
    G::Submission submit;
    submit.queue=h<VkQueue>(1);submit.sequence=2;submit.result=VK_SUCCESS;submit.recordings_current=true;
    submit.execution_order.push_back({1,0,h<VkCommandBuffer>(10),primary,1,E::Kind::RenderPass,0});
    D::Report report;report.submission=submit.sequence;report.valid=true;
    auto& loads=report.world_loads.emplace_back();
    loads.begin=op(1);loads.end=op(end);
    for(uint32_t i{};i<6;++i) {
        auto& a=scope->attachments.emplace_back();
        auto w=write(100+i,150+i,end,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        if(i==5) {
            w.image.format=w.image.storage_format=VK_FORMAT_D32_SFLOAT_S8_UINT;
            w.image.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
            w.stages=VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;w.accesses=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        }
        a.index=a.color_slot=i;a.roles=i==5 ? R::DepthStencil : R::Color;a.image=w.image;
        a.description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        auto old=w;old.operation=op(2,1);old.version-=40;
        auto prior=read(old,op(1),old.operation,0);
        prior.descriptor_read=false;prior.stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        prior.accesses=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        auto& slot=loads.attachments[i];slot={a.image,i,a.image.subresource.aspectMask,a.image.subresource.aspectMask,prior,w};
        report.reads.push_back(prior);report.writes.push_back(w);
    }
    std::vector<L::Producer> submitted;
    const auto images=std::make_shared<R::ImageAccessList>();
    for(size_t i{};i<draw_count;++i) {
        auto& call=secondary->calls.emplace_back();
        call.order=i+2;call.kind=R::ShaderCommand::DrawIndexedIndirect;
        call.potential_work=call.access_reflected=call.buffer_bindings_complete=call.image_bindings_complete=true;
        call.images=images;call.redirections={{camera.transaction,generated.id},{camera.transaction,pass.id}};
        submit.execution_order.push_back({i+2,0,h<VkCommandBuffer>(11),secondary,i+2,E::Kind::Shader,i,scope});
        const L::Operation draw{1,2,11,13,i+2,i+2};
        submitted.push_back({generated,draw});submitted.push_back({pass,draw});
    }
    submit.execution_order.push_back({end,0,h<VkCommandBuffer>(10),primary,end,E::Kind::RenderPass,1});
    std::sort(submitted.begin(),submitted.end());
    size_t checked{};
    const auto find=[&] {
        checked=0;
        return G::original_color_worlds(camera,submit,report,submitted,[&](const auto&,const auto&,auto&) {
            ++checked;return true;
        });
    };
    const auto candidates=find();
    CHECK(checked==draw_count && candidates.size()==5);
    CHECK(candidates.front().output.version==150 && candidates.front().contributors==submitted);
    G no_ao;
    CHECK(!no_ao.observe(camera.transaction,submit,report,candidates));
    ++secondary->calls.back().redirections.front().transaction;
    CHECK(find().empty());
    --secondary->calls.back().redirections.front().transaction;
    submit.execution_order[end-2].kind=E::Kind::ImageMutation;
    CHECK(find().empty());
    submit.execution_order[end-2].kind=E::Kind::Shader;
    --loads.attachments[5].visible;
    CHECK(find().empty());
    ++loads.attachments[5].visible;
    scope->attachments.back().index=0;
    CHECK(find().empty());
    scope->attachments.back().index=5;
    loads.attachments[0].load->source.image.image_generation++;
    CHECK(find().empty());
    --loads.attachments[0].load->source.image.image_generation;
    submitted.pop_back();
    CHECK(find().empty());
}

void ssr_input_ownership() {
    const L::Camera camera{71,72,73,74,0,75,{1,2,3,4,5,6}};
    const L::Member member{1,L::Route::Direct};
    const auto command=h<VkCommandBuffer>(10);
    const auto submit=[](uint64_t sequence) {
        G::Submission s;
        s.queue=h<VkQueue>(1);s.sequence=sequence;s.result=VK_SUCCESS;s.recordings_current=true;
        s.batches.resize(1);
        return s;
    };
    const stereo::Matrix4 projection{2,0,0,0,0,4,0,0,0,0,0,-1,0,0,0.25f,0};
    const stereo::Matrix4 inverse_projection{0.5f,0,0,0,0,0.25f,0,0,0,0,0,4,0,0,-1,0};
    const stereo::Matrix4 inverse_view{1,0,0,0,0,1,0,0,0,0,1,0,3,0,0,1};
    std::array<std::byte,560> common{};
    std::array<std::byte,4096> pass{};
    const auto set=[](auto& bytes,size_t at,const auto& v) {std::memcpy(bytes.data()+at,&v,sizeof(v));};
    set(common,64,inverse_projection);set(common,384,1.15f);
    set(common,392,std::array{1920u,1080u});set(common,416,std::array{1.f,1.f,0.f,0.f});
    set(common,448,std::array{240u,135u,64u,32400u});set(common,496,0.25f);
    set(pass,192,inverse_view);set(pass,1696,std::array{3.f,0.f,0.f,1.f});
    const auto fog=private_ssr_fog_camera(common,pass,{30,17,64});
    CHECK(fog && private_ssr_fog_matches(*fog,projection,inverse_view));
    CHECK(!private_ssr_fog_camera(common,pass,{30,16,64}));
    set(common,416,std::array{0.85f,1.f,0.f,0.f});
    CHECK(!private_ssr_fog_camera(common,pass,{30,17,64}));

    for(unsigned scenario{};scenario<11;++scenario) {
        G graph;
        std::vector<L::Producer> producers;
        std::array<D::Write,4> outputs;
        for(uint64_t i{};i<3;++i) {
            auto s=submit(i+1);
            auto& w=outputs[i];
            w=write(100+i,150+i,3,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);w.operation=op(3,i+1);
            if(i==1) {
                w.image.format=w.image.storage_format=VK_FORMAT_R32_UINT;
                if(scenario!=4) w.encoding=D::Encoding::PackedRgb9e5;
            }
            if(i==2) w.image.format=w.image.storage_format=VK_FORMAT_B8G8R8A8_SRGB;
            auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
            auto scope=std::make_shared<R::RenderPassScope>();scope->single_subpass=true;scope->area.extent={16,16};
            auto& a=scope->attachments.emplace_back();a.image=w.image;a.roles=R::Color;a.color_slot=0;
            a.description.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;a.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
            rec->render_passes={{1,R::RenderPassBoundary::Kind::Begin,{},scope,{VkClearValue{}}},
                {3,R::RenderPassBoundary::Kind::End,scope,{},{}}};
            auto& call=rec->calls.emplace_back();
            call.kind=R::ShaderCommand::Draw;call.order=2;call.render_scope=scope;
            call.potential_work=call.access_reflected=call.buffer_bindings_complete=call.image_bindings_complete=true;
            call.redirections={{camera.transaction,member.id}};call.images=std::make_shared<const R::ImageAccessList>();
            s.execution_order={{1,0,command,rec,1,E::Kind::RenderPass,0},
                {2,0,command,rec,2,E::Kind::Shader,0},{3,0,command,rec,3,E::Kind::RenderPass,1}};
            D::Report report;report.valid=true;report.submission=s.sequence;report.writes={w};
            producers.push_back({member,op(2,i+1)});
            auto eye=camera;
            if(i==2 && scenario==5) ++eye.eye_state.cut;
            const G::WorldStore root{eye,w,{}, {producers.back()}};
            CHECK(graph.observe(camera.transaction,s,report,{&root,scenario==6 && i==0 ? size_t{0} : size_t{1}}));
        }
        auto s=submit(4);
        auto& volume=outputs[3];
        volume=write(104,153,1);volume.operation=op(1,4);
        volume.image.extent={240,135,64};volume.image.dimension=VK_IMAGE_TYPE_3D;
        auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
        auto& dispatch=rec->calls.emplace_back();
        dispatch.packed_replay=true;dispatch.reflection_auxiliary=R::ReflectionAuxiliary::Volumetric;
        dispatch.kind=R::ShaderCommand::Dispatch;dispatch.dispatch=std::array{30u,17u,64u};
        dispatch.ssr_fog=std::make_shared<const PrivateSsrFogCamera>(*fog);
        s.execution_order={{1,0,command,rec,1,E::Kind::Shader,0}};
        auto& execution=s.execution_order.back();
        execution.primary=command;execution.draw_bindings_current=true;
        s.replacement=G::Submission::Replacement{0,0,h<VkCommandBuffer>(9),command,camera,true};
        D::Report report;report.valid=true;report.submission=s.sequence;report.writes={volume};
        report.ssr_fog.push_back({volume,camera,*fog});
        if(scenario==10) {
            s.replacement->actual=h<VkCommandBuffer>(99);
            CHECK(!graph.observe(camera.transaction,s,report));
            continue;
        }
        CHECK(graph.observe(camera.transaction,s,report));
        auto mips=std::make_shared<D::Report::SsrMipChain>();
        const auto base=op(9,5);mips->levels.front().writer=base;
        constexpr std::array bindings{2u,5u,6u,7u};
        for(size_t i{};i<outputs.size();++i) {
            auto r=read(outputs[i],base,op(7,5),bindings[i]);
            r.accesses=VK_ACCESS_SHADER_READ_BIT;r.stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            if(i==1) r.accessed_image.format=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
            if(i==1 || i==3) r.accessed_image.view=h<VkImageView>(999+i);
            mips->roots[i]=r;
        }
        D::Report::SsrRayExecution ray;
        ray.dispatch=op(10,5);ray.transaction=camera.transaction;ray.mip_chain=mips;ray.applied_projection=projection;
        auto applied=inverse_view;
        if(scenario==1) mips->roots[3].reset();
        if(scenario==2) ++mips->roots[3]->accessed_image.allocation_generation;
        if(scenario==3) ++mips->roots[2]->binding;
        if(scenario==7) ++applied[12];
        if(scenario==8) ++ray.applied_projection[8];
        if(scenario==9) producers.pop_back();
        const auto result=graph.ssr_input_owner(camera,producers,ray,applied);
        CHECK((result==G::Rejection::None)==(scenario==0));
    }
}

void packed_ssr_path() {
    using Q=QuanticSceneColorShader;
    using Enc=D::Encoding;
    const L::Camera camera{71,72,73,74,0,75,{1,2,3,4,5,6}};
    const std::array<L::Member,2> members{{{0,L::Route::Generated},{1,L::Route::Direct}}};
    const auto submit=[](uint64_t sequence) {
        G::Submission s;
        s.queue=h<VkQueue>(1);s.sequence=sequence;s.result=VK_SUCCESS;s.recordings_current=true;
        s.batches.resize(1);
        return s;
    };
    for(unsigned scenario{};scenario<24;++scenario) {
        // Nov 21: two reflection draws reuse one attachment, through
        // different native bindings. Only the sampled STORE can qualify.
        const bool two_writes=scenario>=15;
        const bool writes_after_ssr=scenario==17;
        const uint64_t composite_submit=two_writes ? 5 : 4;
        const uint64_t taa_submit=two_writes ? 7 : 5;
        const uint64_t present_submit=taa_submit+1;
        const uint64_t version_bias=two_writes ? 1 : 0;
        G graph;
        std::vector<L::Producer> producers;
        auto hdr=write(100,1,3,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        auto zone=write(101,2,3,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        auto reflection=write(102,3,3,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        hdr.operation=op(3,1);
        zone.image.format=zone.image.storage_format=VK_FORMAT_R8G8_UNORM;
        zone.image.usage=PrivateCameraGpuBatch::scene_zone_mask_usage;
        reflection.operation=op(4,3);
        reflection.image.format=reflection.image.storage_format=VK_FORMAT_R32_UINT;
        // The graph fixture supplies an independently certified reflection
        // root. These tests do not certify the game's live attachment STORE.
        reflection.encoding=scenario==7 ? Enc::Unspecified : Enc::PackedRgb9e5;
        const auto world=[&](const D::Write& w,bool reflects,bool certified=true,bool replaced=true) {
            auto s=submit(w.operation.submit);
            auto mask_read=read(zone,op(3,s.sequence),op(1,s.sequence),9);
            mask_read.accesses=VK_ACCESS_SHADER_READ_BIT;mask_read.stages=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            const auto member=members[s.sequence==1 ? 0 : 1];
            const auto cmd=h<VkCommandBuffer>(10);
            auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
            auto scope=std::make_shared<R::RenderPassScope>();scope->single_subpass=true;scope->area.extent={16,16};
            auto& a=scope->attachments.emplace_back();a.image=w.image;a.roles=R::Color;
            a.color_slot=0;
            a.description.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;a.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
            const auto begin=reflects ? 2u : 1u, draw=begin+1, end=draw+1;
            rec->render_passes={{begin,R::RenderPassBoundary::Kind::Begin,{},scope,{VkClearValue{}}},
                {end,R::RenderPassBoundary::Kind::End,scope,{},{}}};
            D::Report report;report.valid=true;report.submission=s.sequence;report.writes={w};
            auto& call=rec->calls.emplace_back();
            call.kind=R::ShaderCommand::Draw;call.order=draw;call.render_scope=scope;
            call.potential_work=call.access_reflected=call.buffer_bindings_complete=call.image_bindings_complete=true;
            call.redirections={{camera.transaction,member.id}};
            auto textures=std::make_shared<R::ImageAccessList>();call.images=textures;
            if(reflects) {
                call.packed_replay=replaced;call.scene_zone_reflection=true;
                call.draw=R::RecordedCameraCommand::DrawArguments{4,1,0,0};
                auto& sample=textures->emplace_back();
                sample.image=zone.image;sample.read_only=true;sample.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                sample.layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;sample.stages=VK_SHADER_STAGE_FRAGMENT_BIT;
                sample.binding=9;sample.descriptor_set=mask_read.descriptor_set;
                sample.binding_generation=mask_read.binding_generation;sample.descriptor_generation=mask_read.descriptor_generation;
                report.reads.push_back(mask_read);
                auto replacement_camera=camera;
                if(scenario==5 || (scenario==18 && s.sequence!=3)) ++replacement_camera.eye_state.cut;
                if(replaced)
                    s.replacement=G::Submission::Replacement{0,0,h<VkCommandBuffer>(9),cmd,replacement_camera,true};
                if((scenario>=10 && scenario<15) || (scenario==20 && s.sequence==3) ||
                    (scenario>=21 && s.sequence==4)) {
                    auto& clusters=report.reflection_clusters.emplace_back();
                    clusters.draw=op(draw,s.sequence);
                    clusters.probe_eye=camera;
                    if(scenario!=23) {
                        clusters.parents.emplace();
                        clusters.parents->writers[1]=op(4,s.sequence-1);
                        clusters.writers[1]=op(12,s.sequence-1);
                    }
                    if(scenario==22) ++clusters.probe_eye->eye_state.cut;
                }
                s.execution_order.push_back({1,0,cmd,rec,1,E::Kind::Barrier,0});
            }
            s.execution_order.push_back({begin,0,cmd,rec,begin,E::Kind::RenderPass,0});
            s.execution_order.push_back({draw,0,cmd,rec,draw,E::Kind::Shader,0});
            s.execution_order.back().primary=h<VkCommandBuffer>(reflects && scenario==8 ? 9 : 10);
            s.execution_order.back().draw_bindings_current=!(scenario==19 && s.sequence!=3);
            s.execution_order.push_back({end,0,cmd,rec,end,E::Kind::RenderPass,1});
            if(certified) {
                producers.push_back({member,op(draw,s.sequence)});
                const G::WorldStore root{camera,w,{}, {producers.back()}};
                CHECK(graph.observe(camera.transaction,s,report,{&root,1}));
            } else CHECK(graph.observe(camera.transaction,s,report));
        };
        auto second=reflection;
        second.version=writes_after_ssr ? 10 : 4;
        second.operation=op(4,writes_after_ssr ? 6 : 4);
        world(hdr,false);world(zone,false);world(reflection,true,!two_writes || writes_after_ssr);
        if(two_writes && !writes_after_ssr) world(second,true,true,scenario!=16);

        const auto packed=[](D::Write w) {
            w.image.format=w.image.storage_format=VK_FORMAT_R32_UINT;w.encoding=Enc::PackedRgb9e5;
            return w;
        };
        const auto sample=[](D::Read r) {
            r.accessed_image.format=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
            r.accessed_image.view=h<VkImageView>(reinterpret_cast<uintptr_t>(r.accessed_image.view)+100);
            return r;
        };
        const bool current_only=(scenario>=10 && scenario<15) || scenario>=20;
        D::Report computed;computed.valid=true;computed.submission=composite_submit;
        auto reset_color=write(105,4+version_bias,2);reset_color.operation=op(2,composite_submit);
        auto reset_tiles=write(106,5+version_bias,2);reset_tiles.operation=op(scenario==11 ? 3 : 2,composite_submit);
        reset_tiles.image.format=reset_tiles.image.storage_format=VK_FORMAT_R8_UINT;
        auto dilated=write(107,6+version_bias,5);dilated.operation=op(5,composite_submit);
        dilated.image.format=dilated.image.storage_format=VK_FORMAT_R8_UINT;
        auto filtered=write(108,7+version_bias,7);filtered.operation=op(7,composite_submit);
        if(current_only && scenario!=14) {
            const auto reset_edge=[&](Q type,const D::Write& w,uint64_t tx) {
                const auto operand=[&](uint32_t slot){return read(hdr,w.operation,op(1,composite_submit),slot);};
                computed.scene_color.push_back({type,operand(0),w,0x30,0,{operand(4),operand(5)},tx});
            };
            reset_edge(Q::SsrResetColor,reset_color,camera.transaction);
            reset_edge(Q::SsrResetTiles,reset_tiles,camera.transaction+(scenario==12));
            const auto filter_input=[&](const D::Write& w,uint32_t slot) {
                return read(w,op(7,composite_submit),op(6,composite_submit),slot);
            };
            computed.scene_color.push_back({Q::SsrTileDilation,read(reset_tiles,op(5,composite_submit),op(4,composite_submit),0),
                dilated,0,0,{}});
            computed.scene_color.push_back({Q::SsrFilter,filter_input(reset_color,0),filtered,0x0e,0,
                {filter_input(hdr,1),filter_input(scenario==13 ? reset_tiles : dilated,2),filter_input(hdr,3)}});
            computed.writes={reset_color,reset_tiles,dilated,filtered};
        }
        auto ssr=packed(write(103,8+version_bias,9));ssr.operation=op(9,composite_submit);
        auto ssr_in=read(hdr,ssr.operation,op(8,composite_submit),5);
        auto& composite=computed.scene_color.emplace_back();
        composite={Q::SsrComposite,ssr_in,ssr,0xdd,scenario==1 ? 8u : 0u,{}};
        for(const auto binding:{0u,2u,3u,4u,6u,7u}) {
            const auto& picked=two_writes && !writes_after_ssr ? second : reflection;
            const auto& source=binding==3 ? picked : current_only && scenario!=14 && binding==0 ? filtered :
                current_only && scenario!=14 && binding==7 ? dilated : hdr;
            auto r=read(source,ssr.operation,op(8,composite_submit),binding);
            if(binding==3 && scenario!=2) r=sample(r);
            if(binding==3 && scenario==9) ++r.accessed_image.allocation_generation;
            composite.auxiliary.push_back(r);
        }
        computed.writes.push_back(ssr);
        if(scenario==12) {
            CHECK(!graph.observe(camera.transaction,submit(4),computed));
            continue;
        }
        CHECK(graph.observe(camera.transaction,submit(composite_submit),computed));
        if(writes_after_ssr) world(second,true,false);
        auto taa=packed(write(104,9+version_bias,2));taa.operation=op(2,taa_submit);taa.reset_binding=16;
        taa.reset_transaction=camera.transaction;
        D::Report reset;reset.valid=true;reset.submission=taa_submit;reset.writes={taa};
        auto color=read(ssr,taa.operation,op(1,taa_submit),1);
        if(scenario!=3) color=sample(color);
        reset.reads={color,read(hdr,taa.operation,op(1,taa_submit),5)};
        CHECK(graph.observe(camera.transaction,submit(taa_submit),reset));

        auto present=submit(present_submit);
        const auto wait=h<VkSemaphore>(19);present.batches[0].signals={wait};
        auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
        const auto cb=h<VkCommandBuffer>(10);
        present.execution_order={{1,0,cb,rec,1,E::Kind::Barrier,0},{2,0,cb,rec,2,E::Kind::Shader,0},
            {3,0,cb,rec,3,E::Kind::RenderPass,0}};
        PrivateCameraDisplayRoute route;
        route.store=route.layout_ready=op(3,present_submit);route.draw=op(2,present_submit);
        route.raster_extent_matches=route.vertex_coverage_matches=true;route.final_layout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        const auto& input=scenario==6 ? ssr : taa;
        route.input=input.image;route.output=image(200);route.output.allocation={};
        route.output.allocation_generation=0;route.output.memory_size=0;
        route.output.swapchain=h<VkSwapchainKHR>(89);route.output.swapchain_generation=4;
        route.output.swapchain_index=0;
        route.output.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        route.target={route.output.swapchain,8,9,route.output.image,0};
        record_display_store(*rec,route);
        route.display_sample=sample(read(input,route.draw,op(1,present_submit),0));
        route.input=route.display_sample->accessed_image;
        route.input_dependency=route.display_sample->token;route.input_version=input.version;route.input_writer=input.operation;
        present.acquisitions_complete=true;present.acquisitions={route.target};
        D::Report final;final.valid=true;final.submission=present_submit;
        CHECK(graph.observe(camera.transaction,present,final));
        const auto proof=graph.issue(camera,members,producers,route,present,{&wait,1},false,
            scenario==4 ? nullptr : &taa,current_only);
        const bool accepted=scenario==0 || scenario==10 || scenario==15 || scenario==17 || scenario==21;
        if(bool(proof.link)!=accepted) std::cerr<<"packed SSR scenario "<<scenario<<
            ", rejection "<<static_cast<int>(proof.rejection)<<"\n";
        CHECK(bool(proof.link)==accepted);
        CHECK(proof.packed_color==accepted && proof.current_only_ssr==(scenario==10 || scenario==21));
        if(scenario==10 || scenario==21) {
            const auto& path=proof.link->projection_path;
            const auto selected=scenario==21 ? second : reflection;
            CHECK(path.reflection_store==selected.version && path.reflection_draw.submit==selected.operation.submit &&
                path.coarse_probe.submit+1==selected.operation.submit && path.coarse_probe.execution==4 &&
                path.fine_probe.submit==path.coarse_probe.submit && path.fine_probe.execution==12);
            CHECK(!path.complete()); // This fixture tests the reflection chain without an actual ray dispatch.
        }
        if(scenario==10) {
            D::Report::SsrRayExecution ray;
            ray.transaction=camera.transaction;ray.dispatch=hdr.operation;
            ray.mips.subresource.levelCount=10;
            ray.radiance=ray.motion=hdr.image;
            ray.depth_read=read(hdr,ray.dispatch,op(1),2);
            ray.zero_motion=read(hdr,ray.dispatch,op(1),10);
            CHECK(!graph.issue(camera,members,producers,route,present,{&wait,1},false,&taa,true,&ray).link);
        }
        if(accepted) CHECK(proof.link->camera==camera && proof.link->producers==producers);
        else CHECK(proof.rejection!=G::Rejection::None);
    }
}

int main() {
    submitted_mrt_inventory();
    ssr_input_ownership();
    packed_ssr_path();
    {
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.renderPass=h<VkRenderPass>(91);
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        info.pRasterizationState=&raster;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;info.pMultisampleState=&ms;
        VkPipelineColorBlendAttachmentState attachments[5]{};
        for(auto& a:attachments) a.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount=5;blend.pAttachments=attachments;info.pColorBlendState=&blend;
        CHECK(private_ao_color_locations(info,5)==5);
        attachments[0].blendEnable=true;
        CHECK(private_ao_color_locations(info,5)==4);
        attachments[2].colorWriteMask=VK_COLOR_COMPONENT_A_BIT;
        CHECK(!private_ao_color_locations(info,5));
        attachments[0].blendEnable=false;raster.rasterizerDiscardEnable=true;
        CHECK(!private_ao_color_locations(info,5));
        raster.rasterizerDiscardEnable=false;
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        const VkDynamicState write=VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT;
        dynamic.dynamicStateCount=1;dynamic.pDynamicStates=&write;info.pDynamicState=&dynamic;
        CHECK(!private_ao_color_locations(info,5));
    }
    {
        constexpr std::array<float,20> triangle{-1,3,0,1,0,2, 3,-1,0,1,2,0, -1,-1,0,1,0,0, 0,0};
        CHECK(PrivateDepthFootprint::triangle(std::as_bytes(std::span(triangle))));
        auto clipped=triangle;clipped[1]=0;
        CHECK(!PrivateDepthFootprint::triangle(std::as_bytes(std::span(clipped))));
        std::array<float,24> uv{1,1,0,0};
        CHECK(PrivateDepthFootprint::identity_uv(std::as_bytes(std::span(uv))));
        uv[8]=std::numeric_limits<float>::quiet_NaN();
        CHECK(!PrivateDepthFootprint::identity_uv(std::as_bytes(std::span(uv))));
        uv[8]=0;uv[2]=.125f;
        CHECK(!PrivateDepthFootprint::identity_uv(std::as_bytes(std::span(uv))));
    }
    for(unsigned scenario{};scenario<46;++scenario) {
        const bool dual_binding=scenario>=41;
        const bool raw=scenario>=33 && !dual_binding;
        const bool velocity=scenario>=16 && !dual_binding;
        const bool sampled=scenario>=23 && !raw && !dual_binding;
        const auto draw_id=velocity ? 3u : 2u, store_id=draw_id+1;
        const L::Camera camera{71,72,73,74,0,75,{1,2,3,4,5,6}};
        const L::Member viewport{0,L::Route::Generated},direct{1,L::Route::Direct};
        const L::Member generated_draw{2,L::Route::Generated};
        std::vector<L::Member> members{viewport,direct};
        std::vector<L::Producer> submitted{{viewport,op(1,1)},{direct,op(draw_id)}};
        if(dual_binding) {
            members.push_back(generated_draw);
            submitted.push_back({generated_draw,op(draw_id)});
            if(scenario==45) {members.erase(members.begin());submitted.erase(submitted.begin());}
        }
        G::Submission seed;
        seed.sequence=1;seed.queue=h<VkQueue>(1);seed.result=VK_SUCCESS;seed.recordings_current=true;
        D::Report first;first.submission=1;first.valid=true;
        auto hdr=write(100,11,store_id,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        if(velocity) hdr.image.format=hdr.image.storage_format=VK_FORMAT_R16G16_SFLOAT;
        auto baseline=hdr;
        baseline.version=9;baseline.operation=op(1,1);
        auto sample_source=write(110,10,3,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        sample_source.operation=op(3,1);
        if(velocity && scenario!=22) first.neutral_clears.push_back(baseline);
        G graph;
        if(raw) {
            const auto make_depth=[](D::Write write,VkFormat format) {
                write.image.format=write.image.storage_format=format;
                write.image.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
                write.stages=VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;write.accesses=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                return write;
            };
            auto source=make_depth(write(111,6,3),VK_FORMAT_D32_SFLOAT_S8_UINT);source.operation=op(3,1);
            sample_source=make_depth(sample_source,VK_FORMAT_D32_SFLOAT);sample_source.operation=op(6,1);
            sample_source.encoding=D::Encoding::RawDepthCopy;
            auto scope=std::make_shared<R::RenderPassScope>();scope->single_subpass=true;scope->area.extent={16,16};
            auto& attachment=scope->attachments.emplace_back();attachment.image=source.image;
            attachment.image.subresource.aspectMask|=VK_IMAGE_ASPECT_STENCIL_BIT;
            attachment.roles=R::DepthStencil;attachment.description.loadOp=attachment.description.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachment.description.storeOp=attachment.description.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
            auto copy_scope=std::make_shared<R::RenderPassScope>(*scope);
            copy_scope->attachments.front().image=sample_source.image;
            auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
            rec->render_passes={{1,R::RenderPassBoundary::Kind::Begin,{},scope,{VkClearValue{}}},
                {3,R::RenderPassBoundary::Kind::End,scope,{},{}},{6,R::RenderPassBoundary::Kind::End,copy_scope,{},{}}};
            R::RecordedCameraCommand mesh;mesh.order=2;mesh.potential_work=true;mesh.render_scope=scope;
            mesh.kind=R::ShaderCommand::DrawIndexed;
            mesh.access_reflected=mesh.buffer_bindings_complete=mesh.image_bindings_complete=true;
            mesh.images=std::make_shared<const R::ImageAccessList>();
            mesh.redirections.push_back({camera.transaction,direct.id});rec->calls.push_back(mesh);
            auto depth_read=read(source,op(5,1),op(4,1),0);
            depth_read.accesses=VK_ACCESS_SHADER_READ_BIT;depth_read.stages=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            depth_read.accessed_image.view=h<VkImageView>(350);
            R::ShaderImageAccess texture;texture.image=depth_read.accessed_image;texture.read_only=true;
            texture.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;texture.stages=VK_SHADER_STAGE_FRAGMENT_BIT;
            texture.descriptor_set=depth_read.descriptor_set;texture.descriptor_generation=depth_read.descriptor_generation;
            texture.binding_generation=depth_read.binding_generation;
            R::RecordedCameraCommand copy;
            copy.order=5;copy.kind=R::ShaderCommand::Draw;copy.render_scope=copy_scope;
            copy.motion_program=QuanticMotionShader::RawDepthCopy;
            copy.images=std::make_shared<const R::ImageAccessList>(R::ImageAccessList{texture});
            if(scenario!=35) copy.raw_depth_uv.emplace();
            const std::array<float,18> triangle{-1,3,0,1,0,2, 3,-1,0,1,2,0, -1,-1,0,1,0,0};
            auto geometry=std::make_shared<R::DisplayVertices>();
            geometry->slice.size=PrivateDepthFootprint::buffer_bytes;
            std::memcpy(geometry->bytes.data(),triangle.data(),sizeof(triangle));
            copy.display_vertices=geometry;
            rec->calls.push_back(copy);
            auto initial=seed;initial.batches.resize(1);
            initial.execution_order={{1,0,h<VkCommandBuffer>(10),rec,1,E::Kind::RenderPass,0},
                {2,0,h<VkCommandBuffer>(10),rec,2,E::Kind::Shader,0},{3,0,h<VkCommandBuffer>(10),rec,3,E::Kind::RenderPass,1},
                {4,0,h<VkCommandBuffer>(10),rec,4,E::Kind::Barrier,0},{5,0,h<VkCommandBuffer>(10),rec,5,E::Kind::Shader,1},
                {6,0,h<VkCommandBuffer>(10),rec,6,E::Kind::RenderPass,2}};
            first.writes={source,sample_source};
            if(scenario!=38) first.reads.push_back(depth_read);
            first.raw_depth_copies.push_back({depth_read,sample_source,scenario!=34});
            first.scene_depth_stores.push_back({op(1,1),source,{}, {op(2,1)},scenario!=37});
            G::WorldStore side{camera,source,{},{{direct,op(2,1)}}};
            if(scenario==36) side.camera.eye=1;
            if(scenario==40) first.scene_depth_stores.front().draws.push_back(op(4,1));
            submitted.insert(submitted.begin()+1,side.contributors.front());
            auto roots=std::vector<G::WorldStore>{side};
            if(scenario==33) {
                const auto verify=[](const auto& where,const auto&,auto&){return where==op(2,1);};
                auto actual=G::original_depth_worlds(camera,initial,first,submitted,verify);
                CHECK(actual.size()==1 && actual.front().contributors==side.contributors &&
                    actual.front().output.operation==side.output.operation);
                CHECK(G::original_depth_worlds(camera,initial,first,submitted,
                    [](const auto&,const auto&,auto&){return false;}).empty());
                rec->calls.front().images=std::make_shared<const R::ImageAccessList>(R::ImageAccessList{texture});
                CHECK(G::original_depth_worlds(camera,initial,first,submitted,verify).empty());
                rec->calls.front().images=std::make_shared<const R::ImageAccessList>();
                roots=std::move(actual);
            }
            CHECK(graph.observe(camera.transaction,initial,first,
                scenario==39 ? std::span<const G::WorldStore>{} : std::span<const G::WorldStore>{roots})==
                (scenario!=35 && scenario!=37 && scenario!=38 && scenario!=40));
            if(scenario==33 || scenario==34 || scenario==36 || scenario==39) {
                D::Report::OcclusionChain routed{};
                auto compute=initial;compute.sequence=2;compute.queue=h<VkQueue>(2);compute.family=2;
                compute.legacy_sync=true;
                auto rec_compute=std::make_shared<R::CameraRecording>();rec_compute->generation=15;
                rec_compute->calls.resize(2);
                rec_compute->calls[0].occlusion_preparation=true;rec_compute->calls[1].occlusion_writer=true;
                const auto cb=h<VkCommandBuffer>(91);
                compute.execution_order={{1,0,cb,rec_compute,1,E::Kind::Shader,0},
                    {2,0,cb,rec_compute,2,E::Kind::Shader,1}};
                const D::BinaryWait wait{h<VkSemaphore>(90),5,{initial.queue,1,0,0},{compute.queue,2,2,0}};
                compute.batches.front().binary_waits={wait};
                routed.full.source=sample_source;routed.full.scene_depth=depth_read;
                routed.full.handoff=routed.pyramid.handoff=wait;
                routed.full.dispatch=routed.pyramid.consumer={2,2,91,15,1,1};
                routed.filter={2,2,91,15,2,2};
                routed.pyramid.mip0=write(201,88,8,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                routed.pyramid.mip0.operation=op(8,1);
                routed.pyramid.mip0_raw_depth=read(sample_source,op(7,1),op(6,1),0);
                const auto depth=PrivateOcclusionFootprint::DepthProjection{0.001f,0.001f,0.1f};
                routed.pyramid.mip0_footprint=R::Submission::Mip0Footprint{{},{},depth,{16,16}};
                std::array<float,16> projection{1,0,0,0,0,1,0,0,0.2f,0,depth.offset,-1,0,0,depth.scale,0};
                using Reject=G::Rejection;
                CHECK(graph.ao_depth_owner(camera,submitted,routed,compute,projection,0.01f)==
                    (scenario==33 ? Reject::None : scenario==34 ? Reject::MissingWrite :
                        scenario==36 ? Reject::WrongEye : Reject::MissingWorld));
                if(scenario==33) {
                    auto different_eye=camera;different_eye.eye=1;
                    G::D::HbaoDepthInputs inputs{sample_source,routed.pyramid.mip0,depth_read,
                        *routed.pyramid.mip0_raw_depth,*routed.pyramid.mip0_footprint};
                    CHECK(graph.hbao_depth_ancestry(camera,submitted,inputs,projection,0.01f)==Reject::None);
                    CHECK(graph.hbao_depth_ancestry(different_eye,submitted,inputs,projection,0.01f)==Reject::WrongEye);
                    ++inputs.raw.version;
                    CHECK(graph.hbao_depth_ancestry(camera,submitted,inputs,projection,0.01f)==Reject::Dependency);
                    CHECK(graph.ao_depth_owner(different_eye,submitted,routed,compute,projection,0.01f)==Reject::WrongEye);
                    CHECK(graph.ao_depth_owner(camera,submitted,routed,compute,projection,0.02f)==Reject::Dependency);
                    ++compute.batches.front().binary_waits.front().generation;
                    CHECK(graph.ao_depth_owner(camera,submitted,routed,compute,projection,0.01f)==Reject::Dependency);
                    --compute.batches.front().binary_waits.front().generation;
                    ++routed.pyramid.mip0_raw_depth->source.version;
                    CHECK(graph.ao_depth_owner(camera,submitted,routed,compute,projection,0.01f)==Reject::Dependency);
                }
            }
        } else if(scenario==23 || scenario==31) {
            auto initial=seed;initial.batches.resize(1);
            auto sample_scope=std::make_shared<R::RenderPassScope>();
            sample_scope->single_subpass=true;sample_scope->area.extent={16,16};
            R::Attachment sample_attachment;sample_attachment.image=sample_source.image;
            sample_attachment.roles=R::Color;sample_attachment.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
            sample_attachment.description.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
            sample_scope->attachments.push_back(sample_attachment);
            auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
            R::RecordedCameraCommand draw;
            draw.order=2;draw.potential_work=true;draw.render_scope=sample_scope;
            draw.access_reflected=draw.buffer_bindings_complete=draw.image_bindings_complete=true;
            draw.images=std::make_shared<const R::ImageAccessList>();
            draw.redirections.push_back({camera.transaction,direct.id});
            rec->calls.push_back(draw);
            rec->render_passes.push_back({3,R::RenderPassBoundary::Kind::End,sample_scope,{},{}});
            rec->render_passes.push_back({1,R::RenderPassBoundary::Kind::Begin,{},sample_scope,{VkClearValue{}}});
            initial.execution_order={{1,0,h<VkCommandBuffer>(10),rec,1,E::Kind::RenderPass,1},
                {2,0,h<VkCommandBuffer>(10),rec,2,E::Kind::Shader,0},
                {3,0,h<VkCommandBuffer>(10),rec,3,E::Kind::RenderPass,0}};
            G::WorldStore side{camera,sample_source,{},{{direct,op(2,1)}}};
            if(scenario==31) side.camera.eye=1;
            submitted.insert(submitted.begin()+1,side.contributors.front());
            first.writes.push_back(sample_source);
            CHECK(graph.observe(camera.transaction,initial,first,{&side,1}));
        } else {
            if(scenario==30) first.neutral_clears.push_back(sample_source);
            CHECK(graph.observe(camera.transaction,seed,first));
        }

        G::Submission world_submit=seed;world_submit.sequence=2;world_submit.batches.resize(1);
        D::Report report;report.submission=2;report.valid=true;
        const auto neutral=write(101,12,4,VK_PIPELINE_STAGE_TRANSFER_BIT);
        const auto copied=write(102,13,6,VK_PIPELINE_STAGE_TRANSFER_BIT);
        auto depth=write(103,14,7);depth.reset_binding=17;depth.reset_transaction=camera.transaction;
        const auto color=write(104,15,9);
        auto scope=std::make_shared<R::RenderPassScope>();
        scope->single_subpass=true;scope->area.extent={16,16};
        R::Attachment attachment;attachment.image=hdr.image;attachment.roles=R::Color;
        attachment.description.loadOp=velocity ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;scope->attachments.push_back(attachment);
        auto recording=std::make_shared<R::CameraRecording>();recording->generation=12;
        R::RecordedCameraCommand mesh;
        mesh.order=draw_id;mesh.potential_work=true;mesh.render_scope=scope;mesh.kind=R::ShaderCommand::Draw;
        mesh.access_reflected=mesh.buffer_bindings_complete=mesh.image_bindings_complete=scenario!=28;
        auto textures=std::make_shared<R::ImageAccessList>();
        auto side_read=read(sample_source,op(draw_id),op(1),0);
        side_read.stages=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;side_read.accesses=VK_ACCESS_SHADER_READ_BIT;
        if(sampled) {
            auto& tex=textures->emplace_back();
            if(scenario==25) {
                // Exact output image through a different sampled view.
                side_read.source=baseline;side_read.accessed_image=baseline.image;
                side_read.accessed_image.view=h<VkImageView>(400);
            }
            if(scenario==26) {
                // Distinct VkImage handles backed by overlapping storage.
                side_read.source.image.allocation=side_read.accessed_image.allocation=hdr.image.allocation;
            }
            tex.image=side_read.accessed_image;tex.read_only=true;tex.stages=VK_SHADER_STAGE_FRAGMENT_BIT;
            tex.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            tex.descriptor_set=side_read.descriptor_set;tex.descriptor_generation=side_read.descriptor_generation;
            tex.binding_generation=side_read.binding_generation;
            tex.update_after_bind=scenario==32;
            if(scenario==27) side_read.descriptor_generation++;
        }
        mesh.images=textures;
        mesh.redirections.push_back({camera.transaction,direct.id});
        if(dual_binding) mesh.redirections.push_back({camera.transaction+(scenario==43),generated_draw.id});
        recording->calls.push_back(mesh);
        recording->render_passes.push_back({store_id,R::RenderPassBoundary::Kind::End,scope,{},{}});
        if(!velocity)
            recording->render_passes.push_back({1,R::RenderPassBoundary::Kind::Begin,{},scope,{VkClearValue{}}});
        world_submit.execution_order={{1,0,h<VkCommandBuffer>(10),recording,1,
            velocity ? E::Kind::Barrier : E::Kind::RenderPass,velocity ? 0u : 1u}};
        if(velocity) {
            recording->render_passes.push_back({2,R::RenderPassBoundary::Kind::Begin,{},scope,{}});
            world_submit.execution_order.push_back({2,0,h<VkCommandBuffer>(10),recording,2,E::Kind::RenderPass,1});
        }
        world_submit.execution_order.push_back({draw_id,0,h<VkCommandBuffer>(10),recording,draw_id,E::Kind::Shader,0});
        world_submit.execution_order.push_back({store_id,0,h<VkCommandBuffer>(10),recording,store_id,E::Kind::RenderPass,0});
        G::WorldStore certified{camera,hdr,{},{{direct,op(draw_id)}}};
        certified.geometry.push_back({{800,3,801,4,16,64,L::Kind::Buffer},
            {viewport,op(1,1)},op(1),op(draw_id),33});
        if(dual_binding && scenario!=42) certified.contributors.push_back({generated_draw,op(draw_id)});
        if(scenario==44) certified.contributors.push_back({generated_draw,op(draw_id)});
        if(scenario==45) certified.geometry.clear();
        if(scenario==1) certified.camera.eye_state.cut++;
        if(scenario==2) certified.geometry.front().dependency=op(2);
        if(scenario==3) certified.contributors.front().operation.recording++;
        auto copy=read(hdr,op(6),op(5),0);copy.descriptor_read=false;
        if(scenario==4) copy.source.image.allocation_generation++;
        if(scenario==5) depth.reset_transaction++;
        auto depth_read=read(hdr,op(7),op(5),scenario==6 ? 4 : 3);
        if(raw) depth_read=read(sample_source,op(7),op(5),3);
        const auto main=read(copied,op(9),op(8),0);
        auto luminance=read(neutral,op(9),op(8),1);
        auto auxiliary=read(depth,op(9),op(8),2);
        if(scenario==7) auxiliary.token=0;
        if(scenario==8) auxiliary.source.version=12;
        report.writes={hdr,neutral,copied,depth,color};report.neutral_clears={neutral};
        report.copies={{copy,copied}};report.reads={depth_read};
        if(sampled && scenario!=24) report.reads.push_back(side_read);
        if(scenario==29) report.reads.push_back(side_read);
        if(scenario==30) certified.inputs.push_back(side_read); // Caller cannot weaken this to independent.
        if(velocity && scenario!=17) {
            auto load=read(baseline,op(2),op(1),0);load.descriptor_read=false;
            load.stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;load.accesses=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
            if(scenario==20) load.source.image.allocation_generation++;
            if(scenario!=21) report.reads.push_back(load);
            report.velocity_stores.push_back({op(2),hdr,load,{op(draw_id)},0,0,false});
            if(scenario==18) report.velocity_stores.back().load.reset();
            if(scenario==19) {
                auto omitted=op(draw_id);omitted.command++;
                report.velocity_stores.back().draws.push_back(omitted);
            }
        }
        report.scene_color.push_back({QuanticSceneColorShader::BloomComposite,main,color,6,scenario==9 ? 4u : 0u,
            {luminance,auxiliary}});
        if(!scenario) {
            // Same STORE and camera, but no proof of all output pixels.
            G guard;
            --scope->area.extent.width;
            CHECK(!guard.observe(camera.transaction,world_submit,report,{&certified,1}));
            ++scope->area.extent.width;
            scope->attachments.front().description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            CHECK(!guard.observe(camera.transaction,world_submit,report,{&certified,1}));
            scope->attachments.front().description.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
            auto partial=certified;
            partial.contributors.push_back(partial.contributors.front());
            CHECK(!guard.observe(camera.transaction,world_submit,report,{&partial,1}));
        }
        std::vector<G::WorldStore> issued;
        if(!scenario) {
            issued=G::original_color_worlds(camera,world_submit,report,submitted,
                [&](const auto& draw,const auto&,auto& edge) {
                    edge=certified.geometry.front();return edge->reader==draw;
                });
            CHECK(issued.size()==1 && issued.front().contributors==certified.contributors);
        }
        const auto accepted=graph.observe(camera.transaction,world_submit,report,
            !scenario ? std::span<const G::WorldStore>{issued} : scenario==10 ?
            std::span<const G::WorldStore>{} : std::span<const G::WorldStore>{&certified,1});
        const bool observe_ok=scenario!=3 && (scenario<17 || scenario==22 || scenario==23 || scenario==30 || scenario==31 ||
            scenario==33 || scenario==34 || scenario==36 || scenario==39 || scenario==41 || scenario==45);
        CHECK(accepted==observe_ok);

        G::Submission present=seed;present.sequence=3;
        present.batches.resize(1);const auto wait=h<VkSemaphore>(19);present.batches[0].signals={wait};
        auto display=std::make_shared<R::CameraRecording>();display->generation=12;
        present.execution_order={{1,0,h<VkCommandBuffer>(10),display,1,E::Kind::Barrier,0},
            {2,0,h<VkCommandBuffer>(10),display,2,E::Kind::Shader,0},
            {3,0,h<VkCommandBuffer>(10),display,3,E::Kind::RenderPass,0}};
        PrivateCameraDisplayRoute route;
        route.store=route.layout_ready=op(3,3);route.draw=op(2,3);
        route.raster_extent_matches=route.vertex_coverage_matches=true;
        route.final_layout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;route.input=color.image;
        route.output=image(205);route.output.allocation={};route.output.allocation_generation=0;route.output.memory_size=0;
        route.output.swapchain=h<VkSwapchainKHR>(89);route.output.swapchain_generation=4;
        route.output.swapchain_index=0;route.output.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        route.target={route.output.swapchain,8,9,route.output.image,0};
        record_display_store(*display,route);
        route.display_sample=read(color,route.draw,op(1,3),0);
        route.input_dependency=route.display_sample->token;route.input_version=color.version;route.input_writer=color.operation;
        route.upstream_color=report.scene_color;
        if(scenario==11) route.upstream_color.front().auxiliary[1].descriptor_generation++;
        if(scenario==12) submitted.push_back({direct,op(4)});
        present.acquisitions_complete=true;present.acquisitions={route.target};
        if(scenario==13) present.acquisitions.front().sequence++;
        if(scenario==14) present.queue=h<VkQueue>(2);
        D::Report later;later.submission=3;later.valid=true;
        CHECK(graph.observe(camera.transaction,present,later)==(observe_ok && scenario!=14));
        const auto signal=scenario==15 ? h<VkSemaphore>(20) : wait;
        if(scenario==45) CHECK(graph.issue(camera,members,submitted,route,present,{&signal,1}).link);
        const auto result=graph.issue(camera,members,submitted,route,present,{&signal,1},!scenario || dual_binding);
        CHECK(bool(result.link)==(scenario==0 || scenario==16 || scenario==23 || scenario==33 || scenario==41));
        if(result.link) {
            CHECK(result.link->samples.size()==((scenario==23 || scenario==33) ? 6 : 5) && result.link->producers==submitted);
            CHECK(result.link->camera==camera && result.link->operation==route.store &&
                result.link->visibility_dependency==19 && result.link->target.acquire==9);
        } else CHECK(result.rejection!=G::Rejection::None);
        if(!scenario) {
            // The private world executes and feeds the identical output route.
            // This still cannot publish without the matching packed reflection.
            auto packed=world_submit;
            auto effective=std::make_shared<R::CameraRecording>(*recording);
            auto& draw=effective->calls.front();
            draw.redirections.clear();draw.packed_replay=true;draw.packed_world_transaction=camera.transaction;
            auto bindings=std::make_shared<R::DrawBindings>();
            const auto set=h<VkDescriptorSet>(746);
            bindings->sets.push_back({2,set,1,2,{0}});draw.draw_bindings=bindings;
            R::ShaderBufferAccess pass{};
            pass.buffer=h<VkBuffer>(747);pass.allocation=h<VkDeviceMemory>(748);
            pass.buffer_generation=pass.allocation_generation=1;pass.range=4096;
            pass.set=2;pass.binding=53;pass.read_only=true;pass.stages=VK_SHADER_STAGE_VERTEX_BIT;
            pass.camera_role=QuanticCameraBufferRole::PassCamera;pass.descriptor_set=set;pass.binding_generation=2;
            draw.buffers={pass};
            for(auto& e:packed.execution_order) e.recording=effective;
            auto& execution=packed.execution_order.at(draw_id-1);
            execution.primary=h<VkCommandBuffer>(750);execution.inherited_scope=scope;execution.draw_bindings_current=true;
            packed.replacement=R::Submission::Replacement{0,0,h<VkCommandBuffer>(751),execution.primary,camera,true};
            const auto packed_member=PrivatePackedWorldConsumption::direct;
            const std::array packed_members{viewport,packed_member};
            const std::array packed_producers{L::Producer{viewport,op(1,1)},L::Producer{packed_member,op(draw_id)}};
            const auto verify=[&](const auto& op,const auto&,auto& edge) {
                edge=certified.geometry.front();return edge->reader==op;
            };
            CHECK(G::original_color_worlds(camera,packed,report,submitted,verify).empty());
            auto packed_worlds=G::original_color_worlds(camera,packed,report,packed_producers,verify);
            CHECK(packed_worlds.size()==1 && packed_worlds.front().contributors.back()==packed_producers.back());
            G guarded;
            CHECK(guarded.observe(camera.transaction,packed,report,packed_worlds));
            CHECK(guarded.observe(camera.transaction,present,later));
            const auto missing=guarded.issue(camera,packed_members,packed_producers,route,present,{&wait,1},true);
            CHECK(!missing.link && missing.rejection==G::Rejection::MissingWorld);
            packed.replacement->lifetime_tracked=false;
            CHECK(G::original_color_worlds(camera,packed,report,packed_producers,verify).empty());
        }
    }
    std::cout<<"Submitted world certificates -> copy/raw depth/reset/composite -> exact acquired display: 46 cases\n";
}
