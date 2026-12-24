#include "common/PrivateSsrProducerConstants.hpp"
#include "common/PrivateReflectionProbeOwnership.hpp"
#include "engine/PrivateCameraImageDependencies.hpp"
#include "engine/PrivateDepthFootprint.hpp"
#include "engine/PrivateOcclusionFootprint.hpp"
#include "engine/PrivateHbaoProjection.hpp"
#include "engine/StockTextureHandoff.hpp"
#include "engine/StockTextureUpload.hpp"
#include "common/QuanticSceneColorCoverage.hpp"
#include "FakePrivateCameraImages.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <iostream>
#include <thread>

using namespace detroitvr;
using R=PrivateCameraResources;
namespace {
template<class T>T handle(uint64_t value){return reinterpret_cast<T>(value);}
void require(bool value,const char* message){if(!value){std::cerr<<"FAILED: "<<message<<'\n';std::exit(1);}}
R::Submission::DownsampleUniform downsample_uniform(uint32_t w,uint32_t h,
    const R::ShaderImageAccess& output,R::RecordedCameraCommand& call) {
    R::BufferSlice slice{handle<VkBuffer>(200),handle<VkDeviceMemory>(201),5,4,128,32,256};
    R::ShaderBufferAccess binding{slice.buffer,slice.allocation,slice.buffer_generation,slice.allocation_generation,
        output.descriptor_generation,slice.offset,slice.size,slice.memory_offset,0,52,0,true};
    binding.stages=VK_SHADER_STAGE_COMPUTE_BIT;binding.descriptor_set=output.descriptor_set;
    binding.binding_generation=output.binding_generation;binding.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    call.buffers={binding};
    const std::array words{w,h,w/2,h/2,std::bit_cast<uint32_t>(1.0f/float(w)),std::bit_cast<uint32_t>(1.0f/float(h)),0u,0u};
    R::Submission::DownsampleUniform out{slice};
    std::memcpy(out.bytes.data(),words.data(),out.bytes.size());
    return out;
}
struct Fixture {
    R::ImageSlice image;
    std::shared_ptr<R::RenderPassScope> pass=std::make_shared<R::RenderPassScope>();
    std::shared_ptr<R::CameraRecording> recording=std::make_shared<R::CameraRecording>();
    R::Submission submission;
    Fixture() {
        image.image=handle<VkImage>(10);image.image_generation=2;image.allocation=handle<VkDeviceMemory>(11);
        image.allocation_generation=3;image.memory_size=16384;image.extent={64,64,1};image.format=VK_FORMAT_R8G8B8A8_UNORM;
        image.samples=VK_SAMPLE_COUNT_1_BIT;image.subresource={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        image.storage_format=image.format;
        pass->render_pass=handle<VkRenderPass>(12);pass->framebuffer=handle<VkFramebuffer>(13);
        pass->render_pass_generation=pass->framebuffer_generation=1;pass->area.extent={64,64};
        R::Attachment attachment;attachment.image=image;attachment.roles=R::Color;
        attachment.layout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.description.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;attachment.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        attachment.description.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;attachment.description.finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        pass->attachments.push_back(attachment);
        recording->generation=7;
        recording->render_passes.push_back({1,R::RenderPassBoundary::Kind::Begin,{},pass,{}});
        recording->render_passes.push_back({2,R::RenderPassBoundary::Kind::End,pass,{},{}});
        R::BarrierCommand barrier;barrier.order=3;barrier.declarations_complete=true;
        barrier.source_stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;barrier.destination_stages=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        VkImageMemoryBarrier declaration{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};declaration.image=image.image;
        declaration.srcQueueFamilyIndex=declaration.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        declaration.subresourceRange=image.subresource;declaration.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        declaration.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;declaration.oldLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        declaration.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;barrier.images.push_back({declaration,image});
        recording->barriers.push_back(barrier);
        R::RecordedCameraCommand shader;shader.order=4;shader.potential_work=shader.access_reflected=shader.image_bindings_complete=true;
        shader.kind=R::ShaderCommand::Draw;shader.buffer_bindings_complete=true;
        R::ShaderImageAccess read{image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,9,2,7,0,true,false,VK_SHADER_STAGE_FRAGMENT_BIT,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};
        shader.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{read});recording->calls.push_back(shader);
        submission.sequence=1;submission.queue=handle<VkQueue>(20);submission.result=VK_SUCCESS;submission.recordings_current=true;
        submission.batches.resize(1);submission.batches[0].commands.push_back({handle<VkCommandBuffer>(21),recording});
        using K=R::Submission::Execution::Kind;
        submission.execution_order={{1,0,handle<VkCommandBuffer>(21),recording,1,K::RenderPass,0},
            {2,0,handle<VkCommandBuffer>(21),recording,2,K::RenderPass,1},
            {3,0,handle<VkCommandBuffer>(21),recording,3,K::Barrier,0},
            {4,0,handle<VkCommandBuffer>(21),recording,4,K::Shader,0}};
    }
};
}
#define SSR_CHECK(x) require(bool(x), #x)
void ssr_producers() {
    using D=PrivateCameraImageDependencies;
    using E=R::Submission::Execution;
    const auto op=[](uint64_t ordinal) {
        return D::Operation{1,2,10,12,ordinal,ordinal};
    };
    const auto put=[](auto& bytes,size_t offset,const auto& value) {
        std::memcpy(bytes.data()+offset,&value,sizeof(value));
    };
    std::array<std::byte,560> base{};
    put(base,288,std::array{1.f/1920,1.f/1080,1.f/1920,1.f/1080});
    put(base,304,std::array{1.f,0.f,1.f,1.f});
    SSR_CHECK(private_ssr_mip_footprint(true,base,{240,135,1})==0u);
    put(base,316,2.f);
    SSR_CHECK(!private_ssr_mip_footprint(true,base,{240,135,1}));
    std::array<std::byte,32> depth{};
    stereo::Matrix4 p{};
    p[10]=0.000010013580322265625f;p[11]=-1.f;p[14]=0.10000099241733551f;
    put(depth,0,p[10]);put(depth,4,0.000010000099791795947f);put(depth,8,p[14]);put(depth,16,10000.f);
    const auto mapping=PrivateOcclusionFootprint::depth_projection(depth);
    SSR_CHECK(mapping.matches(p,1.f/10000));
    p[8]=.15f;SSR_CHECK(mapping.matches(p,1.f/10000));
    SSR_CHECK(!mapping.matches(p,1.f/1000));
    for(uint32_t n{};n<9;++n) {
        std::array<std::byte,64> b{};
        const auto sw=960u>>n,sh=540u>>n,dw=sw>>1,dh=sh>>1;
        put(b,0,n);put(b,4,1.f);put(b,16,std::array{1.f/sw,1.f/sh});
        put(b,32,std::array{0u,0u,sw,sh});put(b,48,std::array{0u,0u,dw,dh});
        SSR_CHECK(private_ssr_mip_footprint(false,b,{dw/8+1,dh/8+1,1})==n+1);
        SSR_CHECK(!private_ssr_mip_footprint(false,b,{0,dh/8+1,1}));
        put(b,52,1u);SSR_CHECK(!private_ssr_mip_footprint(false,b,{dw/8+1,dh/8+1,1}));
    }
    using Q=QuanticTemporalShader;
    for(unsigned scenario=0;scenario<9;++scenario) {
        R::Submission submit;
        submit.queue=handle<VkQueue>(1);submit.result=VK_SUCCESS;submit.recordings_current=true;submit.legacy_sync=true;
        submit.sequence=2;submit.batches.resize(1);
        D::Report report;report.valid=true;report.submission=submit.sequence;
        const auto cb=handle<VkCommandBuffer>(10);
        auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
        uint64_t event{};
        R::ImageSlice full;
        full.image=handle<VkImage>(20);full.view=handle<VkImageView>(40);full.allocation=handle<VkDeviceMemory>(60);
        full.image_generation=1;full.view_generation=2;full.allocation_generation=3;full.memory_size=2048;
        full.samples=VK_SAMPLE_COUNT_1_BIT;
        full.subresource={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        full.format=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;full.storage_format=VK_FORMAT_R32_UINT;
        full.extent={960,540,1};full.subresource.levelCount=10;
        const auto writer=[&](uint32_t n) {
            auto slice=full;slice.extent={960u>>n,540u>>n,1};
            slice.view=handle<VkImageView>(100+n);
            slice.format=VK_FORMAT_R32_UINT;slice.subresource.baseMipLevel=n;slice.subresource.levelCount=1;
            return slice;
        };
        const auto barrier=[&](VkImageLayout old,VkImageLayout layout,VkAccessFlags src,VkAccessFlags dst,
            const R::ImageSlice& slice) {
            R::BarrierCommand b;
            b.order=++event;b.declarations_complete=true;
            b.source_stages=b.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            VkImageMemoryBarrier im{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            im.image=slice.image;im.subresourceRange=slice.subresource;im.oldLayout=old;im.newLayout=layout;
            im.srcQueueFamilyIndex=im.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            im.srcAccessMask=src;im.dstAccessMask=dst;
            b.images.push_back({im,slice});
            submit.execution_order.push_back({event,0,cb,rec,event,E::Kind::Barrier,rec->barriers.size()});
            rec->barriers.push_back(std::move(b));
        };
        constexpr auto general=VK_IMAGE_LAYOUT_GENERAL, sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        constexpr VkAccessFlags write=VK_ACCESS_SHADER_WRITE_BIT, read=VK_ACCESS_SHADER_READ_BIT;
        barrier(sampled,general,read,write,full);
        for(uint32_t n{};n<10;++n) {
            if(scenario==1 && n==6) continue;
            R::RecordedCameraCommand c;
            c.order=++event;c.kind=R::ShaderCommand::Dispatch;
            c.potential_work=c.access_reflected=c.buffer_bindings_complete=c.image_bindings_complete=true;
            c.temporal_program=n ? Q::NativeSsrDownsample : Q::NativeSsrMip0;
            if(scenario!=6 || n!=0) {
                auto snapshot=std::make_shared<R::RecordedCameraCommand::SsrMipPublication>();
                snapshot->mip=n;c.ssr_mip=snapshot;
            }
            auto images=std::make_shared<R::ImageAccessList>();
            if(n) {
                auto input=full;
                if(scenario==5 && n==8) ++input.view_generation;
                images->push_back({input,general,1,0,0,0,true});
            }
            images->push_back({writer(n),general,1,0,n ? 16u : 18u,0,false});
            c.images=images;
            submit.execution_order.push_back({event,0,cb,rec,event,E::Kind::Shader,rec->calls.size()});
            rec->calls.push_back(std::move(c));
            report.unknown.push_back({writer(n),op(event)});
            if(n==6 && scenario==3) report.unknown.push_back({writer(2),op(event)});
            if(n==3 && scenario==8) {
                auto aliased=writer(2);aliased.image=handle<VkImage>(2022);
                report.unknown.push_back({aliased,op(event)});
            }
            if(scenario!=4 || n!=6) barrier(general,general,write,read,full);
            else {
                // Without a dependency from the mip 6 writer, mip 7 sees no complete source.
                SSR_CHECK(rec->barriers.size()==7);
            }
        }
        barrier(general,sampled,scenario==2 ? read : write,read,full);
        D::Report::SsrRayExecution ray;
        ray.transaction=91;ray.dispatch=op(++event);ray.mips=full;
        R::RecordedCameraCommand c;c.order=event;
        auto witness=std::make_shared<R::RecordedCameraCommand::SsrRay>();witness->transaction=scenario==7 ? 92 : 91;
        c.ssr_ray=witness;
        submit.execution_order.push_back({event,0,cb,rec,event,E::Kind::Shader,rec->calls.size()});
        rec->calls.push_back(std::move(c));
        const auto chain=D::ssr_mip_chain(submit,report,ray);
        SSR_CHECK(bool(chain)==(scenario==0));
        if(chain) for(uint32_t i{};i<10;++i) {
            const auto& l=chain->levels[i];
            SSR_CHECK(l.output.subresource.baseMipLevel==i && l.visible_to_ray.execution==event-1);
            if(i) SSR_CHECK(l.previous_writer==chain->levels[i-1].writer);
        }
    }
}

void ssr_fog_visibility() {
    using D=PrivateCameraImageDependencies;
    using E=R::Submission::Execution;
    using Camera=PrivateCameraImageLineage::Camera;
    for(unsigned scenario{};scenario<7;++scenario) {
        D tracked;
        R::ImageSlice fog;
        fog.image=handle<VkImage>(80);fog.view=handle<VkImageView>(81);fog.allocation=handle<VkDeviceMemory>(82);
        fog.image_generation=fog.view_generation=fog.allocation_generation=1;fog.memory_size=16*1024*1024;
        fog.extent={240,135,64};fog.dimension=VK_IMAGE_TYPE_3D;fog.samples=VK_SAMPLE_COUNT_1_BIT;
        fog.format=fog.storage_format=VK_FORMAT_R16G16B16A16_SFLOAT;
        fog.subresource={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        fog.usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        const auto cmd=handle<VkCommandBuffer>(10);
        auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
        R::Submission s;
        s.queue=handle<VkQueue>(1);s.sequence=1;s.result=VK_SUCCESS;s.recordings_current=s.legacy_sync=true;
        s.batches.resize(1);
        s.replacement=R::Submission::Replacement{0,0,handle<VkCommandBuffer>(9),cmd,Camera{71,72,73,74,0,75,{1,2,3,4,5,6}},true};
        const auto barrier=[&](VkImageLayout old,VkImageLayout next,VkAccessFlags source,VkAccessFlags dest) {
            auto& b=rec->barriers.emplace_back();
            b.order=s.execution_order.size()+1;b.declarations_complete=true;
            b.source_stages=b.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            VkImageMemoryBarrier v{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};v.image=fog.image;
            v.srcQueueFamilyIndex=v.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;v.subresourceRange=fog.subresource;
            v.oldLayout=old;v.newLayout=next;v.srcAccessMask=source;v.dstAccessMask=dest;
            b.images.push_back({v,fog});
            s.execution_order.push_back({b.order,0,cmd,rec,b.order,E::Kind::Barrier,rec->barriers.size()-1});
        };
        const auto dispatch=[&](R::ShaderImageAccess i) -> R::RecordedCameraCommand& {
            i.stages=VK_SHADER_STAGE_COMPUTE_BIT;i.descriptor_set=handle<VkDescriptorSet>(90);
            i.descriptor_generation=i.binding_generation=5;
            auto& call=rec->calls.emplace_back();call.order=s.execution_order.size()+1;
            call.kind=R::ShaderCommand::Dispatch;
            call.potential_work=call.access_reflected=call.buffer_bindings_complete=call.image_bindings_complete=true;
            call.images=std::make_shared<const R::ImageAccessList>(R::ImageAccessList{i});
            auto& e=s.execution_order.emplace_back(E{call.order,0,cmd,rec,call.order,E::Kind::Shader,rec->calls.size()-1});
            e.primary=cmd;e.draw_bindings_current=true;
            return call;
        };
        barrier(VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,0,VK_ACCESS_SHADER_WRITE_BIT);
        R::ShaderImageAccess target;
        target.image=fog;target.type=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;target.binding=16;target.layout=VK_IMAGE_LAYOUT_GENERAL;
        auto& writer=dispatch(target);
        writer.packed_replay=true;writer.reflection_auxiliary=R::ReflectionAuxiliary::Volumetric;
        writer.dispatch=scenario==3 ? std::array{30u,17u,63u} : std::array{30u,17u,64u};
        if(scenario!=2) writer.ssr_fog=std::make_shared<const PrivateSsrFogCamera>();
        if(scenario==4) s.replacement->actual=handle<VkCommandBuffer>(99);
        const auto producer=tracked.submitted(s,false);
        const bool published=scenario!=2 && scenario!=3 && scenario!=4;
        SSR_CHECK(producer.valid && producer.ssr_fog.size()==size_t(published));

        rec=std::make_shared<R::CameraRecording>();rec->generation=13;
        s.sequence=2;s.execution_order.clear();s.replacement.reset();
        barrier(VK_IMAGE_LAYOUT_GENERAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            scenario==1 ? VkAccessFlags{} : VkAccessFlags{VK_ACCESS_SHADER_WRITE_BIT},VK_ACCESS_SHADER_READ_BIT);
        auto sample=target;
        sample.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;sample.read_only=true;sample.binding=7;
        sample.layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        sample.image.view=handle<VkImageView>(88);
        if(scenario==5) ++sample.image.allocation_generation;
        auto& reader=dispatch(sample);
        if(scenario!=6) reader.ssr_mip=std::make_shared<const R::RecordedCameraCommand::SsrMipPublication>();
        const auto consumer=tracked.submitted(s,false);
        SSR_CHECK(consumer.valid && consumer.reads.size()==size_t(scenario==0));
        if(scenario==0) {
            const auto& r=consumer.reads.front();
            SSR_CHECK(r.source.version==producer.ssr_fog.front().output.version &&
                r.source.image.view==fog.view && r.accessed_image.view==sample.image.view && r.dependency.submit==2);
        }
    }
}

void sss_snapshot_receipt() {
    using D=PrivateCameraImageDependencies;
    using E=R::Submission::Execution;
    const auto cmd=handle<VkCommandBuffer>(9),original=handle<VkCommandBuffer>(8);
    const auto make=[](uint64_t n) {
        R::ImageSlice i;
        i.image=handle<VkImage>(n);i.view=handle<VkImageView>(n+1);i.allocation=handle<VkDeviceMemory>(n+2);
        i.image_generation=i.view_generation=i.allocation_generation=1;i.memory_size=16711680;
        i.extent={1920,1080,1};i.format=i.storage_format=VK_FORMAT_R16G16B16A16_SFLOAT;
        i.samples=VK_SAMPLE_COUNT_1_BIT;i.subresource={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        i.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        return i;
    };
    const std::array fields{0.007799999788f,0.01386666670f,0.f,0.f,5.f,5.f,5.f,5.f,
        1.001358e-5f,0.100001f,10000.f,2.538929939f};
    const auto lens=private_sss_camera(std::as_bytes(std::span(fields)));
    stereo::Matrix4 projection{};
    projection[5]=fields[11];
    SSR_CHECK(lens && lens->matches(projection,10000.f) && !lens->matches(projection,5000.f));
    projection[5]=2.f;
    SSR_CHECK(!lens->matches(projection,10000.f));
    auto invalid=fields;invalid[4]=8.f;
    SSR_CHECK(!private_sss_camera(std::as_bytes(std::span(invalid))));
    for(unsigned scenario{};scenario<9;++scenario) {
        D observer;
        const auto color=make(100),copy=make(110),blur=make(130);
        auto depth=make(120);depth.format=depth.storage_format=VK_FORMAT_D32_SFLOAT_S8_UINT;
        depth.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        auto rec=std::make_shared<R::CameraRecording>();rec->generation=12;
        R::Submission s;
        s.queue=handle<VkQueue>(1);s.sequence=1;s.result=VK_SUCCESS;s.recordings_current=s.legacy_sync=true;
        s.batches.resize(1);
        s.replacement=R::Submission::Replacement{0,0,original,cmd,{71,72,73,74,0,75,{1,2,3,4,5,6}},true};
        const auto emit=[&](auto& list,E::Kind kind) -> auto& {
            auto& v=list.emplace_back();v.order=s.execution_order.size()+1;
            s.execution_order.push_back({v.order,0,cmd,rec,v.order,kind,list.size()-1});
            s.execution_order.back().primary=cmd;s.execution_order.back().draw_bindings_current=true;
            return v;
        };
        constexpr auto general=VK_IMAGE_LAYOUT_GENERAL, dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        const auto barrier=[&](const R::ImageSlice& i,VkImageLayout from,VkImageLayout to,VkAccessFlags src,VkAccessFlags dst) {
            auto& b=emit(rec->barriers,E::Kind::Barrier);b.declarations_complete=true;
            b.source_stages=b.destination_stages=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            VkImageMemoryBarrier v{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};v.image=i.image;
            v.subresourceRange=i.subresource;v.srcQueueFamilyIndex=v.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            v.oldLayout=from;v.newLayout=to;v.srcAccessMask=src;v.dstAccessMask=dst;b.images.push_back({v,i});
        };
        const auto clear=[&] {
            auto& c=emit(rec->image_mutations,E::Kind::ImageMutation);
            c.kind=R::ImageMutation::Kind::ClearColor;c.layout=general;
            c.resources_complete=true;c.destination=color.image;c.images={color};c.ranges={color.subresource};
        };
        barrier(color,VK_IMAGE_LAYOUT_UNDEFINED,general,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        clear();
        auto hscope=std::make_shared<R::RenderPassScope>();hscope->single_subpass=true;hscope->area.extent={1920,1080};
        auto& ha=hscope->attachments.emplace_back();
        ha.roles=R::Color;ha.color_slot=0;ha.layout=general;ha.image=blur;
        ha.description.initialLayout=ha.description.finalLayout=general;
        ha.description.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;ha.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        auto& hopen=emit(rec->render_passes,E::Kind::RenderPass);
        hopen.kind=R::RenderPassBoundary::Kind::Begin;hopen.after=hscope;
        auto& hdraw=emit(rec->calls,E::Kind::Shader);
        hdraw.kind=R::ShaderCommand::Draw;hdraw.draw=R::RecordedCameraCommand::DrawArguments{3,1};
        hdraw.potential_work=hdraw.inside_render_pass=hdraw.packed_replay=true;hdraw.render_scope=hscope;
        hdraw.access_reflected=hdraw.buffer_bindings_complete=hdraw.image_bindings_complete=true;
        hdraw.reflection_auxiliary=R::ReflectionAuxiliary::SubsurfaceHorizontal;
        hdraw.images=std::make_shared<const R::ImageAccessList>();hdraw.sss_camera=lens;
        if(scenario==6) ++hdraw.sss_camera->focal_y;
        if(scenario==8) s.execution_order.back().draw_bindings_current=false;
        auto& hfinish=emit(rec->render_passes,E::Kind::RenderPass);
        hfinish.kind=R::RenderPassBoundary::Kind::End;hfinish.before=hscope;
        if(scenario==7) {
            auto& latest=emit(rec->image_mutations,E::Kind::ImageMutation);
            latest.kind=R::ImageMutation::Kind::ClearColor;latest.layout=general;
            latest.resources_complete=true;latest.destination=blur.image;latest.images={blur};latest.ranges={blur.subresource};
        }
        barrier(blur,general,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
        barrier(color,general,general,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        barrier(copy,VK_IMAGE_LAYOUT_UNDEFINED,dst,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        auto& t=emit(rec->transfers,E::Kind::Transfer);t.kind=R::ImageTransfer::Kind::Copy;t.resources_complete=true;
        t.source=color.image;t.destination=copy.image;t.source_layout=general;t.destination_layout=dst;t.resources={{color,copy}};
        VkImageCopy region{};region.extent=color.extent;
        region.srcSubresource=region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};t.copies={region};
        if(scenario==1) clear(); // Same native handle, but a different retained version.
        barrier(copy,dst,general,VK_ACCESS_TRANSFER_WRITE_BIT,scenario==2 ? 0 : VK_ACCESS_SHADER_READ_BIT);
        barrier(color,general,general,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
        auto scope=std::make_shared<R::RenderPassScope>();scope->single_subpass=true;scope->area.extent={1920,1080};
        auto& a=scope->attachments.emplace_back();
        a.roles=R::Color;a.color_slot=0;a.layout=general;a.image=color;a.description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
        a.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;a.description.initialLayout=a.description.finalLayout=general;
        auto& d=scope->attachments.emplace_back();
        d.index=1;d.roles=R::DepthStencil;d.image=depth;d.layout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        auto& opening=emit(rec->render_passes,E::Kind::RenderPass);
        opening.kind=R::RenderPassBoundary::Kind::Begin;opening.after=scope;
        auto& draw=emit(rec->calls,E::Kind::Shader);
        draw.kind=R::ShaderCommand::Draw;draw.draw=R::RecordedCameraCommand::DrawArguments{3,1};
        draw.potential_work=draw.inside_render_pass=draw.packed_replay=true;draw.render_scope=scope;
        draw.access_reflected=draw.buffer_bindings_complete=draw.image_bindings_complete=true;
        draw.reflection_auxiliary=R::ReflectionAuxiliary::SubsurfaceComposite;
        draw.sss_camera=lens;
        R::ShaderImageAccess sample;
        sample.image=scenario==3 ? color : copy;sample.binding=5;sample.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        sample.stages=VK_SHADER_STAGE_FRAGMENT_BIT;sample.sampler_lod_zero=sample.read_only=true;sample.layout=general;
        sample.descriptor_set=handle<VkDescriptorSet>(33);sample.sampler=handle<VkSampler>(34);
        sample.descriptor_generation=sample.binding_generation=sample.sampler_generation=1;
        auto hsample=sample;
        hsample.image=blur;hsample.binding=6;hsample.layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        draw.images=std::make_shared<const R::ImageAccessList>(R::ImageAccessList{sample,hsample});
        auto& ending=emit(rec->render_passes,E::Kind::RenderPass);
        ending.kind=R::RenderPassBoundary::Kind::End;ending.before=scope;
        if(scenario==4) s.replacement->lifetime_tracked=false;
        barrier(color,general,general,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
        auto& mip0=emit(rec->calls,E::Kind::Shader);
        mip0.kind=R::ShaderCommand::Dispatch;mip0.potential_work=true;
        mip0.access_reflected=mip0.buffer_bindings_complete=mip0.image_bindings_complete=true;
        mip0.temporal_program=scenario==5 ? QuanticTemporalShader{} : QuanticTemporalShader::NativeSsrMip0;
        mip0.ssr_mip=std::make_shared<const R::RecordedCameraCommand::SsrMipPublication>();
        sample.image=color;sample.image.subresource.levelCount=11;sample.binding=2;sample.stages=VK_SHADER_STAGE_COMPUTE_BIT;
        mip0.images=std::make_shared<const R::ImageAccessList>(R::ImageAccessList{sample});
        const auto report=observer.submitted(s,false);
        SSR_CHECK(report.valid && report.sss_snapshots.size()==size_t(!scenario || scenario>=5));
        if(!report.sss_snapshots.empty()) {
            const auto& sss=report.sss_snapshots.front();
            SSR_CHECK(sss.camera==lens && bool(sss.horizontal)==(scenario==0 || scenario==5));
            if(sss.horizontal) SSR_CHECK(sss.horizontal->binding==6 &&
                sss.horizontal_draw.execution+1==sss.horizontal->source.operation.execution);
        }
        const auto mip_read=std::find_if(report.reads.begin(),report.reads.end(),[&](const auto& r) {
            return r.operation.event==mip0.order && r.binding==2 && r.accessed_image.subresource.levelCount==1 &&
                r.accessed_image.view==sample.image.view;
        });
        SSR_CHECK((mip_read!=report.reads.end())==(scenario!=5));
        if(!scenario) SSR_CHECK(report.sss_snapshots.front().output.version==mip_read->source.version);
    }
}

void reflection_lens_receipt() {
    std::array<std::byte,192> bytes{};
    const auto store=[&](size_t offset,const auto& value){std::memcpy(bytes.data()+offset,&value,sizeof(value));};
    stereo::Matrix4 inverse{0.7002074718475342f,0,0,0,0,0.3938666880130768f,0,0,
        0,0,0,9.999899864196777f,0.0002735185553319752f,0.00027351852622814476f,-0.9999999403953552f,
        0.00010013480641646311f};
    constexpr float scale=0.10000099241733551f,far_plane=10000.f,depth=0.000010013580322265625f;
    constexpr float fx=1.4281480312347412f,fy=2.5389299392700195f;
    const stereo::Matrix4 jittered{fx,0,0,0,0,fy,0,0,fx*inverse[12],fy*inverse[13],depth,-1,0,0,scale,0};
    store(0,inverse);store(128,depth);store(132,scale/far_plane);
    store(144,std::array{0.f,0.f,1.f,1.f});store(188,far_plane);
    const auto lens=private_reflection_lens(bytes);
    SSR_CHECK(lens && lens->matches(jittered,far_plane) && !lens->matches(jittered,5000.f));
    auto wrong=jittered;wrong[8]+=.02f;
    SSR_CHECK(!lens->matches(wrong,far_plane));
    wrong=jittered;wrong[10]+=0.00001f;
    SSR_CHECK(!lens->matches(wrong,far_plane));
    store(176,1u); // The other slot has no admitted view.
    const auto other=private_reflection_lens(bytes);
    SSR_CHECK(other && !other->matches(jittered,far_plane));
    store(184,1u);
    SSR_CHECK(!private_reflection_lens(bytes));
    store(184,0u);store(176,2u);
    SSR_CHECK(!private_reflection_lens(bytes));
}

#undef SSR_CHECK
struct CapturedClusterOperands {
    std::filesystem::path folder,compact,full;
    uint32_t first_coarse{};
    void read(const std::filesystem::path& path,std::span<std::byte> out) const {
        std::ifstream in(path,std::ios::binary);
        require(in && in.read(reinterpret_cast<char*>(out.data()),out.size()) && in.peek()==EOF,"exact captured operand");
    }
};
void reflection_cluster_handoffs(const CapturedClusterOperands* captured=nullptr) {
    using D=PrivateCameraImageDependencies;
    using K=R::Submission::Execution::Kind;
    const auto compute=handle<VkQueue>(10),graphics=handle<VkQueue>(20);
    const auto semaphore=handle<VkSemaphore>(50);
    PrivateCameraImageLineage::Camera eye{91,21,22,23,0,24,{1,2,3,4,5,6}};
    constexpr stereo::Matrix4 identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    const std::array extents{5.f,6.f,7.f,0.f};
    const auto binding=[&](uint64_t id,uint32_t slot,VkDeviceSize range,bool read) {
        R::ShaderBufferAccess b{handle<VkBuffer>(id),handle<VkDeviceMemory>(id+500),8,9,4,0,range,0,0,slot,0,read};
        b.stages=read ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_COMPUTE_BIT;
        b.descriptor_set=handle<VkDescriptorSet>(40);b.binding_generation=5;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        b.concurrent_families={2,3};b.concurrent_family_count=2;
        return b;
    };
    const auto work=[](VkQueue queue,uint64_t seq,uint32_t family) {
        R::Submission s;
        s.sequence=seq;s.queue=queue;s.family=family;s.result=VK_SUCCESS;s.recordings_current=s.legacy_sync=true;
        s.batches.resize(1);return s;
    };
    for(int scenario{};scenario<37;++scenario) {
        if(captured && scenario!=12) continue;
        eye.eye=scenario>=32 ? 1u : 0u;
        constexpr float shift=.032f;
        constexpr float inverse_shift=-shift;
        camera_gpu_test::reset_images();
        camera_gpu_test::fake.next=1000;
        auto gpu_api=camera_gpu_test::image_dispatch();
        gpu_api.limits.maxUniformBufferRange=65536;
        PrivateCameraGpuBatch gpu(gpu_api);
        const bool private_draw=(scenario>=12 && scenario<=15) || scenario>=19;
        const bool prefix=private_draw && scenario!=19;
        D ledger;
        auto c=work(compute,1,2);
        auto record=std::make_shared<R::CameraRecording>();record->generation=12;
        const auto dispatch=handle<VkCommandBuffer>(60);
        const auto outputs=std::array{binding(101,46,829440,false),binding(102,44,4000016,false),binding(103,45,4,false)};
        const auto coarse_outputs=std::array{binding(111,46,103680,false),binding(112,44,4000016,false),outputs[2]};
        const auto compute_input=[&](uint64_t id,uint32_t slot,VkDeviceSize size,bool uniform) {
            auto b=binding(id,slot,size,true);
            b.stages=VK_SHADER_STAGE_COMPUTE_BIT;
            if(uniform) b.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            return b;
        };
        for(uint32_t step=prefix ? 0 : 5;step<8;++step) {
            const bool reset=step==0 || step==4;
            const bool coarse=step<4 && !reset;
            const uint32_t i=reset ? 0 : coarse ? step-1 : step-5;
            const auto order=c.execution_order.size()+1;
            R::RecordedCameraCommand call;
            call.order=order;call.kind=R::ShaderCommand::Dispatch;call.potential_work=true;
            call.access_reflected=call.buffer_bindings_complete=true;call.reflection_cluster_pass=uint8_t(reset ? 7 : coarse ? i+4 : i+1);
            call.image_bindings_complete=true;call.images=std::make_shared<const R::ImageAccessList>();
            call.dispatch=std::array{reset ? 1u : coarse ? 270u : 1080u,1u,1u};
            const auto& dest=coarse ? coarse_outputs : outputs;
            call.buffers.assign(dest.begin(),dest.end());
            if(reset) {
                call.buffers={outputs[2]};call.buffers.front().binding=44;
                if(scenario==20 && step==4) ++call.buffers.front().allocation_generation;
            } else if(prefix) {
                if(!coarse) {
                    call.buffers.push_back(compute_input(111,26,103680,false));
                    call.buffers.push_back(compute_input(112,25,4000016,false));
                    if(scenario==21 && i==2) ++call.buffers.back().buffer_generation;
                }
                call.buffers.push_back(compute_input(140+step,52,320,true));
                call.buffers.push_back(compute_input(150,53,320,true));
                call.buffers.push_back(compute_input(160+i,54,std::array{57344u,18432u,65520u}[i],true));
                if(scenario==29 && coarse && i==1) ++call.buffers.back().allocation_offset;
                if(i==0) call.buffers.push_back(compute_input(170,29,32768,false));
                if(scenario==30 && coarse && i==2) call.buffers[0].allocation=outputs[0].allocation;
                if(scenario==31 && coarse && i==2) call.reflection_cluster_pass=0;
            }
            if(scenario==10) call.buffers.front().concurrent_family_count=0;
            record->calls.push_back(call);
            c.execution_order.push_back({order,0,dispatch,record,call.order,K::Shader,record->calls.size()-1});
            const std::array fill{coarse?18u:36u,coarse?10u:20u,coarse?24u:48u,0u,coarse?2u:1u,coarse?2u:1u,
                coarse?2u:1u,coarse?1u:0u,i,scenario==28 && coarse && i==0 ? 2u : 1u,1000000u,0u,0u,coarse?1u:0u,0u,0u};
            auto& inputs=c.submitted_reflection_clusters[order];
            if(private_draw && !reset && scenario!=34) inputs.applied=eye;
            if(scenario==35 && step==2) inputs.applied.reset();
            if(scenario==36 && step==1) ++inputs.applied->pose;
            std::memcpy(inputs.fill.data(),fill.data(),sizeof(fill));
            for(uint32_t z{};z<(coarse ? 24u : 48u);++z) {
                const float width=float((z+1)*(coarse ? 2 : 1))+(scenario==25 && coarse && z==3 ? .5f : 0.f);
                std::memcpy(inputs.fill.data()+64+4*z,&width,4);
            }
            if(scenario==23 && coarse && i==0) inputs.grid[128]=std::byte{7};
            if(scenario>=32) std::memcpy(inputs.grid.data()+160,&shift,4);
            if(!reset && captured) {
                const auto id=captured->first_coarse+4*i+(coarse ? 0 : 16);
                captured->read(captured->folder/(std::to_string(id)+"-b52.bin"),inputs.fill);
                captured->read(captured->folder/(std::to_string(id)+"-b53.bin"),inputs.grid);
            }
            if(!reset && i==1) {
                inputs.probes.resize(cluster_probe_bytes);
                std::memcpy(inputs.probes.data(),identity.data(),sizeof(identity));
                std::memcpy(inputs.probes.data()+128,extents.data(),sizeof(extents));
                if(scenario>=32) std::memcpy(inputs.probes.data()+48,&shift,4);
                if(captured) captured->read(captured->compact,inputs.probes);
                if(scenario==24 && coarse) inputs.probes[0]=std::byte{1};
            }
            if(scenario==26 && step==0) c.submitted_reflection_clusters.erase(order);
            if(step==7) break;
            R::BarrierCommand barrier;
            barrier.order=order+1;barrier.declarations_complete=true;
            barrier.source_stages=barrier.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            for(const auto& a:step<=4 ? coarse_outputs : outputs) {
                if(step==3 && a.binding!=45) continue;
                VkBufferMemoryBarrier decl{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
                decl.buffer=a.buffer;decl.size=a.range;
                decl.srcQueueFamilyIndex=decl.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                decl.srcAccessMask=decl.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_SHADER_READ_BIT;
                if(step==4 && a.binding!=45) decl.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
                if(scenario==22 && step==4 && a.binding==46) decl.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
                if(scenario==27 && step==0 && a.binding==45) decl.srcAccessMask=VK_ACCESS_SHADER_READ_BIT;
                if(scenario==6 && i==1 && a.binding==44) decl.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
                if(scenario==16 && i==1 && a.binding==45) decl.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
                barrier.buffers.push_back({decl,R::BufferSlice{a.buffer,a.allocation,a.buffer_generation,
                    a.allocation_generation,a.offset,a.range,a.allocation_offset}});
                if(scenario==18 && i==0 && a.binding==46) ++barrier.buffers.back().resource->memory_offset;
            }
            record->barriers.push_back(barrier);
            c.execution_order.push_back({order+1,0,dispatch,record,barrier.order,K::Barrier,record->barriers.size()-1});
        }
        if(scenario==11) c.submitted_reflection_clusters.erase(3);
        auto producer=eye;
        if(scenario==13) ++producer.pose;
        if(!ledger.submitted(c,false,producer).valid) {
            for(size_t n=0;n<=c.execution_order.size();++n) {
                auto prefix=c;
                prefix.execution_order.resize(n);
                D fresh;
                if(!fresh.submitted(prefix,false,producer).valid) {
                    std::cerr<<"cluster scenario "<<scenario<<" rejected at prefix "<<n<<'\n';
                    break;
                }
            }
            require(false,"record the cluster dispatches");
        }
        if(scenario==1 || scenario==2) require(ledger.submitted(work(compute,2,2)).valid,"deferred compute signal submit");
        auto wait=work(graphics,3,3);
        wait.batches[0].waits={semaphore};
        wait.batches[0].wait_stages={VkPipelineStageFlags(scenario==3 ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT :
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)};
        wait.batches[0].binary_waits={{semaphore,7,{scenario==4 ? handle<VkQueue>(999) : compute,
            scenario==1 || scenario==2 ? 2u : 1u,2,0},{graphics,3,3,0}}};
        if(scenario==17) wait.batches[0]={};
        require(ledger.submitted(wait).valid,"import writes in earlier graphics submit");
        if(scenario==8 || scenario==9) {
            auto writer=work(compute,4,2);
            auto mutation=std::make_shared<R::CameraRecording>();mutation->generation=14;
            mutation->buffer_writes.push_back({1,R::BufferSlice{handle<VkBuffer>(109),
                scenario==8 ? outputs[1].allocation : handle<VkDeviceMemory>(599),12,9,0,4,4},{}});
            writer.execution_order={{1,0,dispatch,mutation,1,K::BufferWrite,0}};
            require(ledger.submitted(writer).valid,"track an intervening alias write");
        }
        auto draw=work(graphics,5,3);
        auto r=std::make_shared<R::CameraRecording>();r->generation=15;
        R::RecordedCameraCommand call;
        call.order=1;call.kind=R::ShaderCommand::Draw;call.potential_work=call.access_reflected=call.buffer_bindings_complete=true;
        call.image_bindings_complete=true;call.images=std::make_shared<const R::ImageAccessList>();
        call.scene_zone_reflection=true;call.buffers={binding(101,24,829440,true),binding(102,25,4000016,true)};
        if(scenario==5) call.buffers[0].buffer_generation++;
        if(scenario==7) call.buffers[1].allocation_offset+=4;
        const auto command=handle<VkCommandBuffer>(61);
        if(private_draw) {
            std::array<std::byte,1840> grid{};
            std::array<std::byte,reflection_probe_bytes> probes{};
            std::memcpy(probes.data(),identity.data(),sizeof(identity));
            std::memcpy(probes.data()+192,extents.data(),sizeof(extents));
            if(scenario>=32) {
                std::memcpy(grid.data()+1520+160,&shift,4);
                if(scenario==32) std::memcpy(probes.data()+48,&inverse_shift,4);
            }
            if(captured) {
                captured->read(captured->full,probes);
                captured->read(captured->folder/(std::to_string(captured->first_coarse+16)+"-b53.bin"),
                    std::span(grid).subspan(1520));
            }
            if(scenario==14) grid[1520]=std::byte{1};
            if(scenario==15) probes[192]=std::byte{1};
            VkBuffer grid_buffer{},probes_buffer{};
            auto limited=gpu_api;limited.limits.maxUniformBufferRange=16384;
            PrivateCameraGpuBatch min_range(limited);
            require(min_range.upload_uniform(probes,probes_buffer)!=VK_SUCCESS && !probes_buffer,
                "large B54 upload rejected on devices without range support");
            require(gpu.upload_uniform(grid,grid_buffer)==VK_SUCCESS && gpu.upload_uniform(probes,probes_buffer)==VK_SUCCESS,
                "leased cluster and probe uploads");
            auto bound_grid=binding(reinterpret_cast<uintptr_t>(grid_buffer),52,grid.size(),true);
            auto bound_probes=binding(reinterpret_cast<uintptr_t>(probes_buffer),54,probes.size(),true);
            bound_grid.usage=bound_probes.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            call.buffers.push_back(bound_grid);call.buffers.push_back(bound_probes);
            const auto slice=[](const auto& b){return R::BufferSlice{b.buffer,b.allocation,b.buffer_generation,
                b.allocation_generation,b.offset,b.range,b.allocation_offset};};
            call.packed_replay=true;
            call.reflection_lens=std::make_shared<const PrivateReflectionLens>();
            call.reflection_probes=std::make_shared<const R::RecordedCameraCommand::ReflectionProbes>(
                R::RecordedCameraCommand::ReflectionProbes{eye,slice(bound_grid),slice(bound_probes),
                    gpu.share(grid_buffer),gpu.share(probes_buffer)});
            draw.replacement=R::Submission::Replacement{0,0,handle<VkCommandBuffer>(62),command,eye,true};
        }
        r->calls.push_back(call);
        draw.execution_order={{1,0,command,r,1,K::Shader,0,{},command,15,0,0,true}};
        if(scenario==2) {
            // New bundle on the same allocations: the old import cannot
            // authorize the new dispatches even if all descriptor bytes match.
            auto rewrite=c;rewrite.sequence=4;
            require(ledger.submitted(rewrite).valid,"new compute write supersedes imported version");
        }
        const auto report=ledger.submitted(draw);
        const bool pass=scenario==0 || scenario==1 || scenario==9 || private_draw;
        require(report.valid && report.reflection_clusters.size()==size_t(pass),
            "reflection resolves exact B24/B25 writers with direct/deferred visibility");
        if(pass) {
            const auto& proof=report.reflection_clusters.front();
            const bool has_parents=prefix && (scenario<19 || (scenario>=32 && scenario<=34));
            require(bool(proof.parents)==has_parents &&
                (!proof.parents || (proof.parents->resets[0].execution==1 && proof.parents->resets[1].execution==9 &&
                    proof.parents->writers[1].execution==5 && proof.parents->cells_list_counter[0].buffer==coarse_outputs[0].buffer)),
                "both resets, coarse writers, parent reads, barriers, grid and compact probe bytes must agree");
            require(proof.draw.submit==5 && proof.writers[1].execution==(prefix?13u:3u) && proof.writers[1].submit==1 &&
                proof.handoff.wait.submit==3 && proof.handoff.signal.submit==(scenario==1?2u:1u) &&
                ((scenario==12 || scenario==32) ? proof.probe_eye==eye : !proof.probe_eye),
                "B54 eye proof requires the exact draw, current eye, grid and paired probe data");
        }
    }
}

void mixed_alpha_upload(PrivateCameraImageDependencies& tracker,R::Submission& consumer,
    R::ImageSlice& target,unsigned trial,VkFormat format=VK_FORMAT_UNDEFINED) {
    using E=R::Submission::Execution;
    const auto transfer_queue=handle<VkQueue>(124);
    const auto graphics=consumer.queue;
    const auto command=handle<VkCommandBuffer>(125);
    const auto sem=handle<VkSemaphore>(126);
    const bool rectangular=trial==0;
    const bool full_copy=trial>=14 && trial<=17;
    const bool grouped_cutout=trial==16 || trial==17;
    const uint32_t prefix=trial==22 ? 1 : trial>=20 ? 3 : trial>=18 ? 2 : 1;
    const uint32_t levels=grouped_cutout ? 9 : prefix==3 ? 12 : rectangular || prefix==2 ? 11 : 10;
    target.extent=grouped_cutout ? VkExtent3D{128,256,1} :
        VkExtent3D{prefix==3 ? 2048u : prefix==2 ? 1024u : 512u,rectangular ? 1024u : 512u,1};
    target.subresource.levelCount=levels;
    target.format=target.storage_format=rectangular || grouped_cutout || prefix==2
        ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
    if(format!=VK_FORMAT_UNDEFINED) target.format=target.storage_format=format;
    auto old=target;
    old.image=handle<VkImage>(127);old.allocation=handle<VkDeviceMemory>(128);
    old.view={};old.view_generation=0;
    old.extent=full_copy ? target.extent : VkExtent3D{target.extent.width>>prefix,target.extent.height>>prefix,1};
    old.subresource.levelCount=full_copy ? levels : levels-prefix;
    if(trial==7) old.allocation=target.allocation; // overlap, not just a shared suballocation
    const auto make=[&](uint64_t serial,VkQueue queue,uint32_t family) {
        R::Submission s;
        s.sequence=serial;s.queue=queue;s.family=family;s.result=VK_SUCCESS;
        s.recordings_current=s.legacy_sync=true;s.batches.resize(1);
        auto r=std::make_shared<R::CameraRecording>();r->generation=serial;
        s.batches[0].commands.push_back({command,r});
        return std::pair{std::move(s),r};
    };
    constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    constexpr auto tw=VK_ACCESS_TRANSFER_WRITE_BIT;
    constexpr auto tr=VK_ACCESS_TRANSFER_READ_BIT;
    constexpr auto sr=VK_ACCESS_SHADER_READ_BIT;
    constexpr auto dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    constexpr auto src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    constexpr auto read=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const auto barrier=[&](auto& pair,R::ImageSlice image,VkImageLayout a,VkImageLayout b,
        VkPipelineStageFlags from,VkPipelineStageFlags to,VkAccessFlags access,VkAccessFlags grant) {
        auto& [s,r]=pair;
        R::BarrierCommand event;event.order=s.execution_order.size()+1;event.declarations_complete=true;
        event.source_stages=from;event.destination_stages=to;
        VkImageMemoryBarrier d{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        d.image=image.image;d.oldLayout=a;d.newLayout=b;d.srcAccessMask=access;d.dstAccessMask=grant;
        d.srcQueueFamilyIndex=d.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        d.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,VK_REMAINING_MIP_LEVELS,0,VK_REMAINING_ARRAY_LAYERS};
        image.view={};image.view_generation=0;event.images.push_back({d,image});
        s.execution_order.push_back({event.order,0,command,r,event.order,E::Kind::Barrier,r->barriers.size()});
        r->barriers.push_back(std::move(event));
    };
    const auto mip=[](R::ImageSlice image,uint32_t n) {
        image.view={};image.view_generation=0;image.subresource.baseMipLevel=n;image.subresource.levelCount=1;
        image.extent={std::max(1u,image.extent.width>>n),std::max(1u,image.extent.height>>n),1};
        return image;
    };
    const auto upload=[&](auto& pair,const R::ImageSlice& image,uint32_t count,uint32_t first=0) {
        auto& [s,r]=pair;
        R::ImageMutation event;event.order=s.execution_order.size()+1;event.kind=R::ImageMutation::Kind::BufferUpload;
        event.resources_complete=true;event.destination=image.image;event.layout=dst;event.upload_source_usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        event.source=R::BufferSlice{handle<VkBuffer>(129),handle<VkDeviceMemory>(130),1,1,0,1<<20,0};
        for(uint32_t n=first;n<first+count;++n) {
            event.images.push_back(mip(image,n));
            VkBufferImageCopy region{};
            region.bufferOffset=n*65536+(format==VK_FORMAT_BC4_UNORM_BLOCK ? 8 : 0);
            region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,n,0,1};region.imageExtent=event.images.back().extent;
            event.regions.push_back(region);
        }
        s.execution_order.push_back({event.order,0,command,r,event.order,E::Kind::ImageMutation,r->image_mutations.size()});
        r->image_mutations.push_back(std::move(event));
    };
    auto inherited=make(1,graphics,0);
    barrier(inherited,old,VK_IMAGE_LAYOUT_UNDEFINED,dst,transfer,transfer,tw,tw);
    upload(inherited,old,old.subresource.levelCount-(trial==6 ? 1 : 0));
    barrier(inherited,old,dst,src,transfer,transfer,tw,tr);
    require(tracker.submitted(inherited.first).valid,"inherited mips establish their own upload and transfer-read release");
    if(full_copy) {
        auto copied=make(2,graphics,0);
        barrier(copied,target,VK_IMAGE_LAYOUT_UNDEFINED,dst,transfer,transfer,tw,tw);
        R::ImageTransfer transfer_all;transfer_all.kind=R::ImageTransfer::Kind::Copy;
        transfer_all.order=2;transfer_all.resources_complete=true;transfer_all.source=old.image;
        transfer_all.destination=target.image;transfer_all.source_layout=src;transfer_all.destination_layout=dst;
        for(uint32_t n{};n<levels;++n) {
            const auto from=mip(old,n),to=mip(target,n);
            transfer_all.resources.emplace_back(from,to);
            VkImageCopy region{};region.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,n,0,1};
            region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,n,0,1};region.extent=to.extent;
            transfer_all.copies.push_back(region);
        }
        copied.second->transfers.push_back(transfer_all);
        copied.first.execution_order.push_back({2,0,command,copied.second,2,E::Kind::Transfer,0});
        if(trial!=17) barrier(copied,target,dst,read,transfer,all,tw,sr);
        if(trial==15) {
            auto dependency=std::make_shared<R::BarrierCommand>(copied.second->barriers.back());
            copied.second->barriers.pop_back();copied.first.execution_order.pop_back();
            R::ImageMutation wait;wait.order=3;wait.kind=R::ImageMutation::Kind::EventWait;
            wait.resources_complete=true;wait.event=handle<VkEvent>(133);wait.event_dependency=dependency;
            copied.second->image_mutations.push_back(wait);
            copied.first.execution_order.push_back({3,0,command,copied.second,3,E::Kind::ImageMutation,0});
        }
        require(tracker.submitted(copied.first).valid,"track a complete same-queue image-to-image mip copy");
        consumer.sequence=3;consumer.family=0;consumer.legacy_sync=true;
        return;
    }
    auto seed=make(2,transfer_queue,4);
    barrier(seed,target,VK_IMAGE_LAYOUT_UNDEFINED,dst,transfer,transfer,tw,tw);
    upload(seed,target,prefix,trial==19 ? 1 : 0);
    auto release=make(3,transfer_queue,4);
    if(trial==22) release.first.fence=handle<VkFence>(140);
    barrier(release,target,dst,read,transfer,all,tw,sr);
    VkSubmitInfo normal{VK_STRUCTURE_TYPE_SUBMIT_INFO};normal.commandBufferCount=1;normal.pCommandBuffers=&command;
    StockTextureHandoff planner;
    unsigned created{};
    const auto create=[&]{++created;return sem;};
    if(trial==13) {
        auto earlier=make(1,transfer_queue,4);
        R::ImageMutation wait;wait.order=1;wait.kind=R::ImageMutation::Kind::EventWait;wait.resources_complete=true;
        earlier.second->image_mutations.push_back(wait);
        earlier.first.execution_order.push_back({1,0,command,earlier.second,1,E::Kind::ImageMutation,0});
        planner.complete(planner.prepare(&earlier.first,transfer_queue,std::span(&normal,1),create),true);
    }
    const auto seed_plan=planner.prepare(&seed.first,transfer_queue,std::span(&normal,1),create);
    require(bool(seed_plan.seed)==(trial!=13 && trial!=19) && seed_plan.headers.empty(),
        "recognize only a full mip prefix on a queue with no prior GPU event waits");
    planner.complete(seed_plan,true);
    require(tracker.submitted(seed.first).valid,"track mip 0 upload");
    auto signal_plan=planner.prepare(&release.first,transfer_queue,std::span(&normal,1),create);
    if(trial==13 || trial==19) {
        require(!created && !signal_plan.release && signal_plan.headers.empty(),"no signal for a blocked queue or incomplete prefix");
        planner.complete(signal_plan,true);
        require(tracker.submitted(release.first).valid,"track the original release without probe synchronization");
        consumer.sequence=5;consumer.family=0;consumer.legacy_sync=true;
        planner.retire([](VkSemaphore){require(false,"no semaphore should have been created");});
        return;
    }
    require(created==1 && signal_plan.release && signal_plan.headers.size()==1 &&
        signal_plan.headers[0].signalSemaphoreCount==1 && *signal_plan.headers[0].pSignalSemaphores==sem,
        "signal the submitted release, not the earlier buffer copy");
    signal_plan.use_synchronization(release.first);
    require(*signal_plan.headers[0].pSignalSemaphores==sem,
        "forwarded submit still owns signal storage after ledger handover");
    planner.complete(signal_plan,true);
    require(tracker.submitted(release.first).valid,"track the texture release on its producer queue");
    if(trial==8) planner.unrelated_queue_operation(transfer_queue);
    if(trial==16) {
        auto unrelated=make(4,graphics,0);
        R::ImageTransfer transfer_other;transfer_other.order=1;transfer_other.destination=handle<VkImage>(134);
        unrelated.second->transfers.push_back(transfer_other);
        unrelated.first.execution_order.push_back({1,0,command,unrelated.second,1,E::Kind::Transfer,0});
        const auto ignored=planner.prepare(&unrelated.first,graphics,std::span(&normal,1),create);
        require(ignored.used.empty() && ignored.headers.empty(),"an unrelated copy does not consume a pending signal");
        planner.complete(ignored,true);
    }

    auto stitch=make(4,graphics,0);
    barrier(stitch,target,read,dst,all,transfer,sr,tw);
    auto& [s,r]=stitch;
    R::ImageTransfer copy;copy.kind=R::ImageTransfer::Kind::Copy;copy.order=2;copy.resources_complete=true;
    copy.source=old.image;copy.destination=target.image;copy.source_layout=src;copy.destination_layout=dst;
    for(uint32_t n{};n<levels-prefix;++n) {
        const auto a=mip(old,n),b=mip(target,n+prefix);
        copy.resources.emplace_back(a,b);
        VkImageCopy region{};region.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,n,0,1};
        region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,n+prefix,0,1};region.extent=b.extent;
        if(trial==5 && n==3) --region.extent.width;
        copy.copies.push_back(region);
    }
    r->transfers.push_back(copy);
    s.execution_order.push_back({2,0,command,r,2,E::Kind::Transfer,0});
    if(trial==11) {
        R::CameraRecording::BufferWrite unrelated{3,R::BufferSlice{handle<VkBuffer>(131),handle<VkDeviceMemory>(132),
            1,1,0,64,0}};
        r->buffer_writes.push_back(unrelated);
        s.execution_order.push_back({3,0,command,r,3,E::Kind::BufferWrite,0});
    }
    if(trial!=12) barrier(stitch,target,dst,read,transfer,all,tw,sr);
    if(trial==9) ++r->barriers.back().images.front().resource->image_generation;
    auto wait_plan=planner.prepare(&s,graphics,std::span(&normal,1),create);
    const bool exact=trial!=5 && trial!=7 && trial!=8;
    require(bool(wait_plan.used.size())==exact && created==1,"wait only on a matching generation and complete nonalias stitch");
    if(exact && trial!=3 && trial!=21 && trial!=22) {
        require(*wait_plan.headers[0].pWaitSemaphores==sem && *wait_plan.headers[0].pWaitDstStageMask==all,
            "the wait covers the layout transition as well as the copy");
        wait_plan.use_synchronization(s);
        require(*wait_plan.headers[0].pWaitSemaphores==sem,"forwarded submit still owns wait storage after ledger handover");
        planner.complete(wait_plan,true);
        require(planner.prepare(&s,graphics,std::span(&normal,1),create).used.empty(),"never wait twice on one signal");
        auto& batch=s.batches[0];
        if(trial==4) batch.wait_stages[0]=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        batch.binary_waits.push_back({sem,1,{transfer_queue,3,4,0},{graphics,4,0,0}});
    }
    require(tracker.submitted(s).valid,"track the stitch without admitting unproven mips");
    consumer.sequence=5;consumer.family=0;consumer.legacy_sync=true;
    if(trial==22) {
        StockTextureUploadFences fences;
        const auto device=handle<VkDevice>(141);
        const auto fence=release.first.fence;
        const VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fences.begin_device(device);
        fences.created(device,fence,info);
        fences.submitted(device,fence,transfer_queue,4,release.first.sequence);
        StockTextureUploadFences::Observations observed;
        const auto found=fences.observe(device,{&fence,1},VK_TRUE,observed);
        require(found==1,"the later poll identifies the exact release fence");
        fences.completed(device,{observed.data(),found},VK_SUCCESS);
        consumer.alpha_upload_completions=fences.before_submit(device);
    }
    unsigned destroyed{};planner.retire([&](VkSemaphore value){require(value==sem,"retire only the semaphore we own");++destroyed;});
    require(destroyed==1,"retired exactly one probe semaphore");
}

void stock_texture_upload_bounds() {
    VkBufferImageCopy upload{};
    upload.bufferOffset=8;
    upload.bufferRowLength=12;
    upload.bufferImageHeight=8;
    constexpr VkExtent3D size{7,5,1};
    require(stock_texture_upload_fits(VK_FORMAT_BC4_UNORM_BLOCK,upload,size,48),
        "BC4 uses eight-byte blocks, including partial-width blocks at the edge");
    require(!stock_texture_upload_fits(VK_FORMAT_BC4_UNORM_BLOCK,upload,size,47) &&
        !stock_texture_upload_fits(VK_FORMAT_BC3_UNORM_BLOCK,upload,size,128),
        "a byte-short staging buffer or a misaligned BC3 copy cannot prove an upload");
    upload.bufferOffset=16;
    require(stock_texture_upload_fits(VK_FORMAT_BC5_UNORM_BLOCK,upload,size,96),
        "BC5 uses sixteen-byte blocks with the same four-texel geometry");
    upload.bufferRowLength=11;
    require(!stock_texture_upload_fits(VK_FORMAT_BC1_RGB_SRGB_BLOCK,upload,size,128) &&
        stock_texture_upload_fits(VK_FORMAT_R8_SRGB,upload,size,67),
        "an uncompressed one-byte texel does not need compressed row alignment");
    require(!stock_texture_upload_fits(VK_FORMAT_D32_SFLOAT,upload,size,1024),
        "untracked formats cannot certify a stock texture upload");
}

void stock_texture_fence_lifetime() {
    StockTextureUploadFences fences;
    const auto device=handle<VkDevice>(400),other_device=handle<VkDevice>(401);
    const auto queue=handle<VkQueue>(402);
    const auto upload=handle<VkFence>(403),other=handle<VkFence>(404);
    const std::array pair{upload,other};
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fences.begin_device(device);
    StockTextureUploadFences::Observations observed;
    const auto observe=[&](VkFence fence) {return fences.observe(device,{&fence,1},VK_FALSE,observed);};
    const auto finish=[&](size_t n,VkResult result) {fences.completed(device,{observed.data(),n},result);};
    const auto ready=[&]{return fences.before_submit(device).front().submit;};
    info.pNext=&info;
    fences.created(device,other,info);
    fences.submitted(device,other,queue,4,1);
    require(!observe(other),"an extended fence is not an ordinary upload fence");
    info.pNext=nullptr;
    info.flags=VK_FENCE_CREATE_SIGNALED_BIT;
    fences.created(device,upload,info);
    require(!observe(upload),"a newly created signaled fence has no GPU producer");
    fences.reset(device,{&upload,1});
    fences.submitted(device,upload,queue,4,2);
    require(fences.observe(device,pair,VK_FALSE,observed)==0,"wait-any cannot identify the signaled upload");
    const auto old=observe(upload);
    require(old==1,"observe the fence attached to the accepted submission");
    finish(old,VK_NOT_READY);
    require(!ready(),"an unsignaled fence cannot publish completion");
    fences.reset(device,{&upload,1});
    fences.submitted(device,upload,queue,4,3);
    finish(old,VK_SUCCESS);
    require(!ready(),"a poll cannot certify a payload reset or reused during the call");
    const auto fresh=observe(upload);
    require(fresh==1 && observed[0].submit==3,"slot reuse has a distinct payload and submission");
    std::thread worker([&] {
        finish(fresh,VK_SUCCESS);
        require(ready()==3,"the worker sees its own successful fence result");
    });
    worker.join();
    require(!ready(),"an upload worker's result is not proof of order on the consumer thread");
    const auto all=fences.observe(device,pair,VK_TRUE,observed);
    require(all==1,"wait-all can prove the known payload even with another untracked fence");
    finish(all,VK_TIMEOUT);
    require(!ready(),"a timeout is not completion");
    require(!fences.before_submit(other_device).front().submit,"an auxiliary device cannot borrow game fence evidence");
    finish(all,VK_SUCCESS);
    require(ready()==3,"the successful application wait covers that upload on this thread");
    fences.forget(device,upload);
    finish(fresh,VK_SUCCESS);
    require(!observe(upload) && ready()==3,"retiring a fence preserves only its already-proven completion");
    fences.end_device(device);
    fences.begin_device(device);
    require(!ready(),"a recreated device cannot inherit old fence completions");
}

void stock_depth_alpha() {
    using E=R::Submission::Execution;
    constexpr std::array extra_uploads{
        std::pair{20u,VK_FORMAT_BC4_UNORM_BLOCK}, std::pair{20u,VK_FORMAT_BC4_UNORM_BLOCK},
        std::pair{14u,VK_FORMAT_BC1_RGB_UNORM_BLOCK}, std::pair{14u,VK_FORMAT_BC1_RGB_SRGB_BLOCK},
        std::pair{14u,VK_FORMAT_BC5_UNORM_BLOCK}, std::pair{14u,VK_FORMAT_R8_UNORM},
        std::pair{14u,VK_FORMAT_R8_SRGB}, std::pair{20u,VK_FORMAT_BC1_RGB_UNORM_BLOCK},
        std::pair{20u,VK_FORMAT_BC1_RGB_SRGB_BLOCK}, std::pair{21u,VK_FORMAT_BC1_RGB_SRGB_BLOCK},
        std::pair{1u,VK_FORMAT_BC4_UNORM_BLOCK}, std::pair{22u,VK_FORMAT_BC4_UNORM_BLOCK}};
    constexpr unsigned fence_trials=47+unsigned(extra_uploads.size());
    for(unsigned scenario{};scenario<fence_trials+7;++scenario) {
        const bool fenced=scenario>=fence_trials;
        const unsigned fence_case=fenced ? scenario-fence_trials : 0u;
        Fixture f;
        auto& steps=f.submission.execution_order;
        const auto cb=steps.front().command;
        const auto rec=f.recording;
        auto scope=std::make_shared<R::RenderPassScope>(*f.pass);
        scope->single_subpass=true;
        auto& a=scope->attachments.front();
        a.roles=R::DepthStencil;a.layout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        a.description.finalLayout=a.layout;
        a.description.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        a.description.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
        a.image.image=handle<VkImage>(34);a.image.allocation=handle<VkDeviceMemory>(35);
        a.image.format=a.image.storage_format=VK_FORMAT_D32_SFLOAT_S8_UINT;
        a.image.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        steps.pop_back();
        VkClearValue clear{};clear.depthStencil={1,0};
        rec->render_passes.push_back({4,R::RenderPassBoundary::Kind::Begin,{},scope,{clear}});
        rec->render_passes.push_back({6,R::RenderPassBoundary::Kind::End,scope,{},{}});
        steps.push_back({4,0,cb,rec,4,E::Kind::RenderPass,2});
        R::RecordedCameraCommand draw;
        draw.order=5;draw.kind=R::ShaderCommand::DrawIndexed;draw.inside_render_pass=true;draw.render_scope=scope;
        draw.potential_work=draw.access_reflected=draw.attachment_writes_only=true;
        draw.images=std::make_shared<R::ImageAccessList>();
        const auto set=handle<VkDescriptorSet>(36);
        draw.position_table=R::RecordedCameraCommand::ZoneBinding{set,2,0,2000};
        draw.depth_alpha=R::RecordedCameraCommand::DepthAlphaTables{{set,2,0,5000},{set,2,0,8000},{48,{40,0}}};
        rec->calls.push_back(draw);
        steps.push_back({5,0,cb,rec,5,E::Kind::Shader,1});
        steps.push_back({6,0,cb,rec,6,E::Kind::RenderPass,3});
        R::ShaderBufferAccess position{};
        position.set=1;position.binding=39;position.read_only=position.update_after_bind=true;
        position.descriptor_set=set;position.binding_generation=2;
        if(scenario!=5) f.submission.submitted_position_reads[5]={position};
        R::ShaderImageAccess alpha{f.image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,3,1,12,255,true,true,
            VK_SHADER_STAGE_FRAGMENT_BIT,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,set,2,handle<VkSampler>(37),4};
        R::BufferSlice material{handle<VkBuffer>(38),handle<VkDeviceMemory>(39),1,3,0,48,0};
        if(scenario==2) rec->barriers[0].images[0].declaration.dstAccessMask=0; // no visibility grant
        if(scenario==3) material.allocation=a.image.allocation;
        if(scenario==4) alpha.binding_generation=1;
        if(scenario==6) alpha.image.subresource.levelCount=3;
        PrivateCameraImageDependencies tracker;
        if(scenario>=7) {
            constexpr uint32_t levels=9;
            auto& target=alpha.image;
            target.image=handle<VkImage>(110);
            target.allocation=handle<VkDeviceMemory>(111);target.view=handle<VkImageView>(112);target.view_generation=2;
            target.extent={256,256,1};target.subresource.levelCount=levels;target.memory_size=1<<20;
            target.format=target.storage_format=VK_FORMAT_BC3_SRGB_BLOCK;
            target.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
            target.sharing=VK_SHARING_MODE_CONCURRENT;target.concurrent_family_count=3;
            target.concurrent_families={4,0,2};
            if(scenario>=27 && !fenced) {
                tracker.enable_alpha_history(true);
                if(scenario<47) mixed_alpha_upload(tracker,f.submission,target,scenario-27);
                else {
                    const auto [trial,format]=extra_uploads[scenario-47];
                    mixed_alpha_upload(tracker,f.submission,target,trial,format);
                }
                if(scenario==37) ++target.image_generation;
                if(scenario==48) tracker.retire_alpha_image(target.image);
            }
            else {
            const bool foreign=fenced || (scenario>=11 && scenario<=13) || scenario==22 || scenario==23;
            if(scenario==13) target.concurrent_families[0]=1;
            R::Submission upload;
            upload.sequence=1;upload.queue=foreign ? handle<VkQueue>(113) : f.submission.queue;
            upload.family=foreign ? 4 : 0;upload.recordings_current=upload.legacy_sync=true;upload.result=VK_SUCCESS;
            upload.batches.resize(1);
            const auto upload_rec=std::make_shared<R::CameraRecording>();upload_rec->generation=3;
            const auto upload_cb=handle<VkCommandBuffer>(114);
            upload.batches[0].commands.push_back({upload_cb,upload_rec});
            const auto barrier=[&](bool finish,uint32_t count) {
                R::BarrierCommand b;b.order=upload.execution_order.size()+1;b.declarations_complete=true;
                b.source_stages=finish ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                b.destination_stages=finish && foreign ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT :
                    finish ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
                auto range=target;range.view={};range.view_generation=0;range.subresource.levelCount=count;
                VkImageMemoryBarrier d{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                d.image=range.image;d.subresourceRange=range.subresource;
                d.srcQueueFamilyIndex=d.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                d.oldLayout=finish ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
                d.newLayout=finish ? alpha.layout : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                d.srcAccessMask=finish && scenario!=10 ? VK_ACCESS_TRANSFER_WRITE_BIT : 0;
                d.dstAccessMask=finish ? (foreign ? 0 : VK_ACCESS_SHADER_READ_BIT) : VK_ACCESS_TRANSFER_WRITE_BIT;
                b.images.push_back({d,range});
                upload.execution_order.push_back({b.order,0,upload_cb,upload_rec,b.order,E::Kind::Barrier,upload_rec->barriers.size()});
                upload_rec->barriers.push_back(b);
            };
            barrier(false,levels);
            R::ImageMutation copy;copy.order=2;copy.kind=R::ImageMutation::Kind::BufferUpload;copy.resources_complete=true;
            copy.destination=target.image;copy.layout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            copy.upload_source_usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            copy.source=R::BufferSlice{handle<VkBuffer>(115),handle<VkDeviceMemory>(116),1,1,0,1<<20,0};
            for(uint32_t n{};n<levels-(scenario==8 || scenario==25);++n) {
                auto mip=target;mip.view={};mip.view_generation=0;mip.subresource.baseMipLevel=n;mip.subresource.levelCount=1;
                mip.extent={256u>>n,256u>>n,1};
                copy.images.push_back(mip);
                VkBufferImageCopy region{};region.bufferOffset=65536*n;
                region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,n,0,1};region.imageExtent=mip.extent;
                if(n==3 && scenario==9) --region.imageExtent.height;
                if(n==7 && scenario==15) region.bufferOffset=copy.source->size;
                copy.regions.push_back(region);
            }
            upload_rec->image_mutations.push_back(copy);
            upload.execution_order.push_back({2,0,upload_cb,upload_rec,2,E::Kind::ImageMutation,0});
            barrier(true,levels);
            auto release=upload_rec->barriers.back();
            if(fenced) {
                upload.execution_order.pop_back();
                upload_rec->barriers.pop_back();
            } else if(scenario>=24) {
                upload.execution_order.resize(1);
                upload_rec->image_mutations.clear();
                upload_rec->barriers.pop_back();
            }
            if(scenario==14) {
                R::CameraRecording::BufferWrite alias{4,R::BufferSlice{handle<VkBuffer>(119),target.allocation,
                    1,target.allocation_generation,0,64,0}};
                upload_rec->buffer_writes.push_back(alias);
                upload.execution_order.push_back({4,0,upload_cb,upload_rec,4,E::Kind::BufferWrite,0});
            }
            require(tracker.submitted(upload).valid,"capture-shaped BC3 mip uploads are valid recorded operations");
            f.submission.sequence=2;f.submission.family=0;f.submission.legacy_sync=true;
            if(fenced) {
                R::Submission finalize=upload;
                finalize.sequence=2;
                const auto finalized=std::make_shared<R::CameraRecording>();
                finalized->generation=4;release.order=1;finalized->barriers={release};
                finalize.batches[0].commands={{upload_cb,finalized}};
                finalize.execution_order={{1,0,upload_cb,finalized,1,E::Kind::Barrier,0}};
                finalize.fence=handle<VkFence>(141);
                require(tracker.submitted(finalize).valid,"Detroit's later submit makes the uploaded mips sampled");
                StockTextureUploadFences fences;
                const auto device=handle<VkDevice>(142);
                const VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                fences.begin_device(device);
                fences.created(device,finalize.fence,info);
                fences.submitted(device,finalize.fence,fence_case==2 ? handle<VkQueue>(143) : upload.queue,
                    fence_case==3 ? 1 : upload.family,fence_case==1 ? 1 : fence_case==6 ? 3 : 2);
                StockTextureUploadFences::Observations observed;
                const auto found=fences.observe(device,{&finalize.fence,1},VK_TRUE,observed);
                if(fence_case==5) f.submission.alpha_upload_completions=fences.before_submit(device);
                fences.completed(device,{observed.data(),found},fence_case==4 ? VK_TIMEOUT : VK_SUCCESS);
                if(fence_case!=5) f.submission.alpha_upload_completions=fences.before_submit(device);
                f.submission.sequence=3;
            } else if(foreign) {
                const auto semaphore=handle<VkSemaphore>(117);
                auto& batch=f.submission.batches[0];
                batch.waits={semaphore};
                batch.wait_stages={VkPipelineStageFlags(scenario==12 || scenario==23 ? VK_PIPELINE_STAGE_TRANSFER_BIT :
                    scenario==22 ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT)};
                batch.binary_waits.push_back({semaphore,1,{upload.queue,1,upload.family,0},{f.submission.queue,2,0,0}});
            }
            if(scenario>=16 && !fenced) {
                R::Submission intervening;
                intervening.sequence=2;intervening.queue=f.submission.queue;intervening.family=0;
                intervening.recordings_current=intervening.legacy_sync=true;intervening.result=VK_SUCCESS;
                if(scenario==21) intervening.recordings_current=false;
                const auto other=std::make_shared<R::CameraRecording>();other->generation=9;
                const auto other_cb=handle<VkCommandBuffer>(120);
                auto resolve_scope=std::make_shared<R::RenderPassScope>(*f.pass);resolve_scope->single_subpass=true;
                auto resolve=resolve_scope->attachments.front();resolve.roles=R::Resolve;
                resolve.image.image=handle<VkImage>(121);resolve.image.allocation=handle<VkDeviceMemory>(122);
                resolve_scope->attachments.push_back(resolve);
                other->render_passes={{1,R::RenderPassBoundary::Kind::Begin,{},resolve_scope,{}},
                    {3,R::RenderPassBoundary::Kind::End,resolve_scope,{},{}}};
                auto unresolved=draw;unresolved.order=2;unresolved.render_scope=resolve_scope;
                unresolved.position_table.reset();unresolved.depth_alpha.reset();
                other->calls.push_back(unresolved);
                intervening.batches.resize(1);intervening.batches[0].commands.push_back({other_cb,other});
                if(foreign) {
                    auto& landing=intervening.batches[0];auto& actual=f.submission.batches[0];
                    landing.waits=std::move(actual.waits);landing.wait_stages=std::move(actual.wait_stages);
                    landing.binary_waits=std::move(actual.binary_waits);
                }
                auto& suffix=intervening.execution_order;
                suffix={{1,0,other_cb,other,1,E::Kind::RenderPass,0}, {2,0,other_cb,other,2,E::Kind::Shader,0},
                    {3,0,other_cb,other,3,E::Kind::RenderPass,1}};
                if(scenario==17 || scenario==19) {
                    const auto offset=scenario==17 ? target.memory_offset : target.memory_offset+target.memory_size;
                    other->buffer_writes.push_back({4,R::BufferSlice{handle<VkBuffer>(123),target.allocation,
                        1,target.allocation_generation,0,64,offset}});
                    suffix.push_back({4,0,other_cb,other,4,E::Kind::BufferWrite,0});
                }
                if(scenario==18) {
                    R::RecordedCameraCommand unreflected;unreflected.order=4;unreflected.potential_work=true;
                    unreflected.kind=R::ShaderCommand::Dispatch;other->calls.push_back(unreflected);
                    suffix.push_back({4,0,other_cb,other,4,E::Kind::Shader,1});
                }
                if(scenario==20) {
                    auto mutated=upload_rec->barriers.back();mutated.order=4;
                    auto& b=mutated.images.front().declaration;
                    b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.oldLayout=alpha.layout;
                    other->barriers.push_back(mutated);
                    suffix.push_back({4,0,other_cb,other,4,E::Kind::Barrier,0});
                }
                if(scenario>=24) {
                    copy.order=4;other->image_mutations.push_back(copy);
                    suffix.push_back({4,0,other_cb,other,4,E::Kind::ImageMutation,0});
                    release.order=5;
                    if(scenario==26) release.images.front().declaration.srcAccessMask=0;
                    other->barriers.push_back(release);
                    suffix.push_back({5,0,other_cb,other,5,E::Kind::Barrier,0});
                }
                const auto bad=tracker.submitted(intervening);
                require(!bad.valid && bad.failure_execution==(scenario==21 ? 0u : 2u) && bad.writes.empty(),
                    "the unrelated rejected submit must never publish scene outputs");
                f.submission.sequence=3;
            }
            }
        }
        if(scenario!=1) f.submission.submitted_depth_alpha[5]={{material},{alpha}};
        const auto report=tracker.submitted(f.submission);
        const bool proven=scenario==0 || scenario==7 || scenario==11 || scenario==16 || scenario==19 ||
            scenario==22 || scenario==24 || (scenario>=27 && scenario<=29) || scenario==38 || scenario==41 ||
            scenario==43 || scenario==45 ||
            (scenario>=47 && scenario<fence_trials && scenario!=48 && extra_uploads[scenario-47].first<21) ||
            (fenced && fence_case==0);
        require(report.valid,"an unknown read-only alpha mask invalidates only its attachment scope");
        require(report.depth_alpha_proven.size()==unsigned(proven) &&
            report.scene_depth_stores.size()==unsigned(proven),
            "depth STORE requires the selected live material, geometry, and visible alpha texture with no attachment alias");
        if(scenario==30) {
            const auto& miss=report.depth_alpha_visibility_miss;
            require(miss && miss->image==alpha.image.image && miss->trace_count && !miss->trace_capacity_exhausted,
                "a failed sampled image includes the bounded history of its exact generation");
            bool submitted_upload{},tracked_upload{},submitted_copy{};
            for(uint32_t n{};n<miss->trace_count;++n) {
                const auto& entry=miss->trace[n];
                submitted_upload |= std::string_view(entry.action)=="submit-buffer-upload" && entry.operation.submit==2;
                tracked_upload |= std::string_view(entry.action)=="ledger-upload-accepted" && entry.operation.submit==2;
                submitted_copy |= std::string_view(entry.action)=="submit-image-transfer" && entry.operation.submit==4;
            }
            require(submitted_upload && tracked_upload && submitted_copy,
                "history distinguishes submitted buffer upload, ledger acceptance and the later image copy");
        }
        if(scenario==37) require(report.depth_alpha_visibility_miss &&
            !report.depth_alpha_visibility_miss->trace_count,
            "a reused image handle never inherits another generation's trace");
        if(scenario==48) require(report.depth_alpha_visibility_miss && !report.depth_alpha_visibility_miss->trace_count &&
            std::string_view(report.depth_alpha_visibility_miss->reason)=="no-upload-record",
            "destroying a streamed image retires its content and diagnostics");
        if(scenario==42) {
            const auto& miss=report.depth_alpha_visibility_miss;
            bool seen_wait{};
            if(miss) for(uint32_t n{};n<miss->trace_count;++n)
                seen_wait |= std::string_view(miss->trace[n].action)=="submit-event-wait-barrier";
            require(seen_wait,"diagnostics distinguish event-wait barriers without certifying an unproven signal");
        }
        if(scenario==44) {
            const auto& miss=report.depth_alpha_visibility_miss;
            require(miss && std::string_view(miss->reason)=="layout-mismatch" && miss->mip==0 &&
                miss->copy.submit==2 && miss->copy.execution==2 && !miss->ready.execution &&
                miss->tracked==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                "the complete nine-mip BC3 copy is not visible to a cutout draw without its sampled transition");
        }
        if(scenario>=47 && scenario<fence_trials && extra_uploads[scenario-47].first==22) {
            const auto& miss=report.depth_alpha_visibility_miss;
            require(miss && std::string_view(miss->reason)=="no-current-mip-copy" && miss->mip==0 &&
                !report.depth_alpha_fence_read,"a fence first seen after the BC4 stitch cannot restore mip zero");
            const auto trace=std::span(miss->trace).first(miss->trace_count);
            require(std::ranges::any_of(trace,[](const auto& event) {
                return std::string_view(event.action)=="ledger-stitch-rejected" &&
                    event.operation.submit==4 && event.operation.execution==1;
            }),"report the specific layout transition that lost the seeded BC4 mip");
        }
        if(proven) require(!report.depth_alpha_visibility_miss,"a visible sample never retains a speculative rejection");
        if(fenced) {
            if(fence_case==0) {
                const auto& hit=report.depth_alpha_fence_read;
                require(hit && hit->image==alpha.image.image && hit->image_generation==alpha.image.image_generation &&
                    hit->draw.execution==5 && hit->element==255 && hit->mip==0 && hit->copy.submit==1 &&
                    hit->ready.submit==2 && hit->completion.fence==handle<VkFence>(141) && hit->completion.submit==2,
                    "the exact B12 read is protected by Detroit's fence covering both copy and final transition");
            } else {
                require(!report.depth_alpha_fence_read && report.depth_alpha_visibility_miss &&
                    std::string_view(report.depth_alpha_visibility_miss->reason)=="no-fragment-wait",
                    "an earlier, wrong-queue, timed-out, late or future fence cannot replace the fragment wait");
            }
        }
        if(scenario==8 || scenario==9 || scenario==12 || scenario==13) {
            const auto& miss=report.depth_alpha_visibility_miss;
            require(miss && miss->draw.execution==5 && miss->image==alpha.image.image && miss->element==255 &&
                miss->image_generation==alpha.image.image_generation && miss->format==VK_FORMAT_BC3_SRGB_BLOCK &&
                miss->mip==(scenario==8 ? 8u : scenario==9 ? 3u : 0u) &&
                std::string_view(miss->reason)==(scenario<11 ? "no-current-mip-copy" :
                    scenario==12 ? "no-fragment-wait" : "queue-family"),
                "report the exact rejected B12 image generation, mip and visibility step");
        }
        if(!scenario) require(report.scene_depth_stores[0].draws.size()==1 &&
            report.scene_depth_stores[0].draws[0].execution==5 && report.reads.size()==1 &&
            report.reads[0].binding==12 && report.reads[0].element==255 &&
            report.reads[0].source.operation.execution==2,"the same executed draw names the exact alpha dependency");
    }
}

int main(int argc,char** argv) {
    stock_texture_upload_bounds();
    stock_texture_fence_lifetime();
    stock_depth_alpha();
    for(unsigned scenario{};scenario<5;++scenario) {
        Fixture f;
        using E=R::Submission::Execution;
        auto& calls=f.recording->calls;
        auto& steps=f.submission.execution_order;
        calls.front().order=5;steps.back().ordinal=steps.back().event=5;
        R::RecordedCameraCommand skin;
        skin.order=4;skin.kind=R::ShaderCommand::Dispatch;skin.dispatch=std::array<uint32_t,3>{529,1,1};
        skin.potential_work=skin.access_reflected=skin.image_bindings_complete=true;
        skin.images=std::make_shared<R::ImageAccessList>();
        skin.pipeline=handle<VkPipeline>(77);skin.pipeline_generation=8;
        skin.skinning_writer=R::RecordedCameraCommand::SkinningWriter{handle<VkDescriptorSet>(78),9,10,1};
        calls.push_back(std::move(skin));
        steps.insert(steps.end()-1,{4,0,steps.front().command,f.recording,4,E::Kind::Shader,1});
        f.submission.legacy_sync=scenario!=3;
        std::array<R::BufferSlice,2> writes{{
            {handle<VkBuffer>(91),scenario==1 ? f.image.allocation : handle<VkDeviceMemory>(96),3,
                f.image.allocation_generation,0,64,0},
            {handle<VkBuffer>(92),handle<VkDeviceMemory>(97),4,4,0,64,0}
        }};
        if(scenario==4) writes[0].size=0;
        if(scenario!=2) f.submission.submitted_skinning_stores.emplace(4,writes);
        PrivateCameraImageDependencies deps;
        const auto report=deps.submitted(f.submission);
        require(report.valid==(scenario<2),"untracked or malformed skinning writes still reject the proof");
        if(scenario<2) {
            require(report.writes.size()==1 && report.reads.size()==(scenario==1 ? 0u : 1u),
                "skinning revokes overlapping images only and never manufactures an image producer");
        } else require(report.failure && std::string_view(report.failure)=="unproven-skinning-writes" &&
            report.failure_execution==4,"missing exact output footprint attributes the correct dispatch");
    }
    for(bool broken_barrier : {false,true}) {
        Fixture f;
        if(broken_barrier) f.recording->barriers.front().declarations_complete=false;
        f.recording->calls.front().image_bindings_complete=false;
        PrivateCameraImageDependencies deps;
        const auto report=deps.submitted(f.submission);
        require(!report.valid && report.failure && report.failure_execution==(broken_barrier ? 3u : 4u) &&
            std::string_view(report.failure)==(broken_barrier ? "incomplete-barrier" : "incomplete-shader-images"),
            "dependency report identifies the first rejected execution, not a later draw");
    }
    for(unsigned scenario{};scenario<10;++scenario) {
        Fixture f;
        using E=R::Submission::Execution;
        auto scope=std::make_shared<R::RenderPassScope>(*f.pass);
        scope->single_subpass=true;
        auto& target=scope->attachments.front().image;
        target.image=handle<VkImage>(31);target.image_generation=3;
        if(scenario!=1) target.allocation=handle<VkDeviceMemory>(32);
        auto& steps=f.submission.execution_order;
        auto read=steps.back();steps.pop_back();
        auto rec=f.recording;
        const auto cb=read.command;
        const bool secondary=scenario==5 || scenario==6;
        R::RenderPassBoundary begin{4,R::RenderPassBoundary::Kind::Begin,{},scope,{}};
        if(secondary) begin.contents=VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
        rec->render_passes.push_back(begin);
        steps.push_back({4,0,cb,rec,4,E::Kind::RenderPass,2});
        R::RecordedCameraCommand draw;
        draw.order=secondary ? 1 : 5;
        draw.kind=scenario==3 ? R::ShaderCommand::Dispatch : R::ShaderCommand::DrawIndexed;
        draw.potential_work=draw.access_reflected=true;
        draw.attachment_writes_only=scenario!=2;
        if (scenario==0) {
            draw.image_bindings_complete=true;
            draw.images=std::make_shared<R::ImageAccessList>();
        } else if (scenario==9) draw.buffer_bindings_complete=true;
        if(!secondary) {draw.inside_render_pass=true;draw.render_scope=scope;}
        auto child=secondary ? std::make_shared<R::CameraRecording>() : rec;
        if(secondary) child->generation=8;
        const auto index=child->calls.size();child->calls.push_back(draw);
        E step{5,0,secondary ? handle<VkCommandBuffer>(42) : cb,child,draw.order,E::Kind::Shader,index};
        if(secondary) {
            step.inherited_scope=scope;step.primary=cb;step.primary_recording=rec->generation+(scenario==6);
            step.execute_event=5;
        }
        steps.push_back(step);
        uint64_t event=5;
        if(scenario==8 || scenario==9) {
            draw.order=++event;
            draw.attachment_writes_only=scenario==9;
            steps.push_back({event,0,cb,rec,event,E::Kind::Shader,rec->calls.size()});
            rec->calls.push_back(draw);
        }
        if(scenario!=4) {
            ++event;
            rec->render_passes.push_back({event,R::RenderPassBoundary::Kind::End,scope,{},{}});
            steps.push_back({event,0,cb,rec,event,E::Kind::RenderPass,3});
            read.ordinal=read.event=++event;rec->calls.front().order=event;
            // Neither bound image in the incomplete pass nor a downstream reader may
            // cite its STORE; the first sample still has its original visibility grant.
            auto reads=std::make_shared<R::ImageAccessList>(*rec->calls.front().images);
            auto sample=reads->front();sample.image=target;sample.layout=scope->attachments.front().description.finalLayout;
            reads->push_back(sample);rec->calls.front().images=reads;
            steps.push_back(read);
        }
        if(scenario==7) f.submission.replacement.emplace();
        PrivateCameraImageDependencies deps;
        const auto report=deps.submitted(f.submission);
        const bool isolated=scenario==0 || scenario==1 || scenario==5 || scenario==9;
        require(report.valid==isolated,"only scoped original draws proven to write attachments alone can be isolated");
        if(isolated) {
            require(report.unknown_raster_passes==1 && report.writes.size()==1 && report.reads.size()==(scenario==1 ? 0u : 1u),
                "untracked read does not wipe unrelated image evidence or claim an unproven STORE");
            require(report.scene_depth_stores.empty() && report.attachment_color.empty(),"unknown raster output cannot own an eye");
        } else require(report.writes.empty() && report.reads.empty(),"unsafe scope still clears dependency evidence");
    }
    for (bool overlaps : {false,true}) {
        Fixture f;
        using E=R::Submission::Execution;
        auto opaque=std::make_shared<R::RenderPassScope>(*f.pass);
        opaque->has_opaque_alias=true;
        auto& image=opaque->attachments.front().image;
        image.image=handle<VkImage>(31);image.image_generation=31;
        image.format=VK_FORMAT_B8G8R8A8_SRGB;image.storage_format=VK_FORMAT_UNDEFINED;
        if(!overlaps) image.allocation=handle<VkDeviceMemory>(32);
        auto& steps=f.submission.execution_order;
        const auto cb=steps.front().command;
        f.recording->render_passes.push_back({4,R::RenderPassBoundary::Kind::Begin,{},opaque,{}});
        f.recording->render_passes.push_back({5,R::RenderPassBoundary::Kind::End,opaque,{},{}});
        auto read=steps.back();steps.pop_back();read.ordinal=read.event=6;f.recording->calls.front().order=6;
        steps.push_back({4,0,cb,f.recording,4,E::Kind::RenderPass,2});
        steps.push_back({5,0,cb,f.recording,5,E::Kind::RenderPass,3});
        steps.push_back(read);
        PrivateCameraImageDependencies deps;
        const auto report=deps.submitted(f.submission);
        require(report.valid && report.writes.size()==1 && report.writes.front().image.image==f.image.image,
            "opaque alias produces no content claim and does not discard independent writes");
        require(report.reads.size()==(overlaps ? 0u : 1u),
            "opaque access invalidates only proven overlapping storage, never relabels it");
    }
    for(bool overlaps:{false,true}) {
        Fixture f;
        using E=R::Submission::Execution;
        auto& steps=f.submission.execution_order;
        auto read=steps.back();steps.pop_back();
        read.ordinal=read.event=5;f.recording->calls.front().order=5;
        auto& dispatch=f.recording->calls.emplace_back();
        dispatch.order=4;dispatch.kind=R::ShaderCommand::Dispatch;
        dispatch.potential_work=dispatch.access_reflected=dispatch.buffer_bindings_complete=dispatch.image_bindings_complete=true;
        dispatch.scene_color.emplace();dispatch.scene_color->program=QuanticSceneColorShader::SsrComposite;
        auto storage=f.image;
        storage.image=handle<VkImage>(31);storage.image_generation=31;
        storage.format=VK_FORMAT_R32_UINT;storage.storage_format=VK_FORMAT_UNDEFINED;
        if(!overlaps) storage.allocation=handle<VkDeviceMemory>(32);
        auto access=std::make_shared<R::ImageAccessList>();
        access->push_back({storage,VK_IMAGE_LAYOUT_GENERAL,1,0,16,0,false,false,
            VK_SHADER_STAGE_COMPUTE_BIT,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE});
        dispatch.images=std::move(access);
        steps.push_back({4,0,steps.front().command,f.recording,4,E::Kind::Shader,1});
        steps.push_back(read);
        PrivateCameraImageDependencies deps;
        const auto report=deps.submitted(f.submission);
        require(report.valid && report.writes.size()==1 && report.scene_color.empty() &&
            report.reads.size()==(overlaps ? 0u : 1u),
            "opaque SSR storage writes revoke aliasing proof without publishing packed color");
    }
    for(unsigned scenario=0;scenario<10;++scenario) {
        Fixture f;auto& recording=*f.recording;auto& order=f.submission.execution_order;
        using E=R::Submission::Execution;using M=R::ImageMutation;
        const auto cb=order.front().command;
        auto dep=std::make_shared<R::BarrierCommand>(recording.barriers.front());
        // Scenario 6 keeps an independent, real barrier for the sampled image.
        order.resize(scenario==6 ? 3 : 2);
        auto emit=[&](M::Kind kind,VkEvent handle) -> M& {
            auto& m=recording.image_mutations.emplace_back();m.kind=kind;m.event=handle;
            m.resources_complete=true;m.order=order.size()+1;m.event_stages=dep->source_stages;
            order.push_back({m.order,0,cb,f.recording,m.order,E::Kind::ImageMutation,
                static_cast<uint32_t>(recording.image_mutations.size()-1)});
            return m;
        };
        const auto event=handle<VkEvent>(22);
        if(scenario!=1) emit(M::Kind::EventReset,event);
        if(scenario!=7) {
            auto& b=recording.barriers.emplace_back(); b.order=order.size()+1;b.declarations_complete=true;
            b.source_stages=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            b.destination_stages=scenario==8 ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            order.push_back({b.order,0,cb,f.recording,b.order,E::Kind::Barrier,recording.barriers.size()-1});
        }
        auto& signal=emit(M::Kind::EventSet,scenario==2 ? handle<VkEvent>(23) : event);
        if(scenario==3) signal.event_stages=VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        auto& wait=emit(M::Kind::EventWait,scenario==6 ? VK_NULL_HANDLE : event);
        wait.event_dependency=dep;dep->order=wait.order;
        if(scenario==4) dep->source_stages|=VK_PIPELINE_STAGE_HOST_BIT;
        if(scenario==5) order[order.size()-2].command=handle<VkCommandBuffer>(42);
        if(scenario==9) {
            auto& b=dep->buffers.emplace_back();
            b.declaration.srcQueueFamilyIndex=0;b.declaration.dstQueueFamilyIndex=1;
        }
        if(scenario==6) {
            auto& other=*dep->images[0].resource;
            other.image=handle<VkImage>(37);other.allocation=handle<VkDeviceMemory>(38);
            dep->images[0].declaration.image=other.image;
        }
        const auto last=recording.calls.front().order=order.size()+1;
        order.push_back({last,0,cb,f.recording,last,E::Kind::Shader,0});
        PrivateCameraImageDependencies resolver;
        const auto report=resolver.submitted(f.submission);
        require(report.valid==(scenario!=9) && report.reads.size()==(scenario==0 || scenario==6 ? 1u : 0u),
            "only an ordered device reset/set/wait grants visibility; an unrelated transition preserves prior proof");
    }
    if(argc==6 && std::string_view(argv[1])=="--parents") {
        CapturedClusterOperands data{argv[2],argv[3],argv[4],uint32_t(std::stoul(argv[5]))};
        reflection_cluster_handoffs(&data);
        std::cout<<"Archived grid, mip fills and probe rows passed the cluster ownership check.\n";
        return 0;
    }
    ssr_producers();
    ssr_fog_visibility();
    sss_snapshot_receipt();
    reflection_lens_receipt();
    reflection_cluster_handoffs();
    {
        using namespace PrivateHbaoProjection;
        Constants source{};
        constexpr std::array<uint32_t,8> header{0x37280000u,0x3727c61au,0x3dcccd52u,0xb51fff98u,
            0xbf3340cdu,0xbec9a8e7u,0xc61c4000u,0xb8d1b717u};
        std::memcpy(source.data(),header.data(),sizeof(header));
        const float focal=5.012044429779053f;
        std::memcpy(source.data()+focal_y_offset,&focal,sizeof(focal));
        const auto projection=std::array<float,16>{1.4281480312347412f,0,0,0,0,2.5389299392700195f,0,0,
            0,0,std::bit_cast<float>(header[0]),-1,0,0,std::bit_cast<float>(header[2]),0};
        Constants result{};
        require(prepare(source,projection,projection,result) && result==source,
            "captured symmetric HBAO reproduces original UBO byte for byte");
        for(float direction:{-1.0f,1.0f}) {
            auto eye=projection;
            eye[0]*=0.8f;eye[5]*=0.9f;eye[8]=direction*0.24f;eye[9]=0.09f;
            require(prepare(source,projection,eye,result),"asymmetric HBAO validates the original reverse-depth mapping");
            const auto get=[&](size_t offset) {
                float v;std::memcpy(&v,result.data()+offset,sizeof(v));return v;
            };
            constexpr float point[]{1.2f,-0.3f,-5.0f};
            for(unsigned i{};i<2;++i) {
                const float ndc=(eye[i*5]*point[i]+eye[8+i]*point[2])/-point[2];
                const float reconstructed=(ndc+get(center_offset+4*i))*(get(ray_scale_offset+4*i)*point[2]);
                require(std::abs(reconstructed-point[i])<0.000001f,"the shader ray inverts the applied projection on both axes");
            }
            auto restored=result;
            std::memcpy(restored.data()+ray_scale_offset,source.data()+ray_scale_offset,8);
            std::memcpy(restored.data()+center_offset,source.data()+center_offset,8);
            std::memcpy(restored.data()+focal_y_offset,source.data()+focal_y_offset,4);
            require(restored==source && get(focal_y_offset)<focal,"only private reconstruction and focal lanes change");
            const auto last=result;
            eye[14]*=2;
            require(!prepare(source,projection,eye,result) && result==last,"do not patch across incompatible depth projections");
        }
        auto wrong=source;wrong[center_offset]=std::byte{1};
        require(!prepare(wrong,projection,projection,result),"do not overwrite native data in an unsupported layout");
    }
    {
        const std::array<uint32_t,8> original{960,540,480,270,0x3a888889,0x3af2b9d6,0,0};
        const auto bytes=std::as_bytes(std::span(original));
        require(PrivateOcclusionFootprint::downsample(bytes,960,540,480,270,{60,34,1}) &&
            !PrivateOcclusionFootprint::downsample(bytes,960,540,480,270,{60,33,1}),
            "captured B52 covers the padded last row only with the original dispatch extent");
    }
    {
        using namespace PrivateOcclusionFootprint;
        // Original B52 bytes from the walking export, events 150285/150289/150293.
        std::array<uint32_t,48> prep{
            0x37280000u,0x3727c61au,0x3dcccd52u,0xb51fff98u,0xbf3340cdu,0xbec9a8e7u,0xc61c4000u,0xb8d1b717u,
            0x3f800000u,0x3f800000u,0,0,1,1,2,2,
            0x42c80000u,0xc0800000u,0x461c4000u,0x42aa0000u,0x3e860a91u,0x3e8930a2u,0x3f800000u,0x3fcccccdu,
            0x40346f00u,0x40a062abu,0x3eb59b63u,0x3e4c4ecfu,0x44f00000u,0x44870000u,0x3a088889u,0x3a72b9d6u,
            0x44f00000u,0x44870000u,0x3a088889u,0x3a72b9d6u,0x44700000u,0x44070000u,0x3f800000u,0x41a00000u,
            0x44c5c000u,0x40800000u,0x41800000u};
        std::array<uint32_t,8> reduce{120,68,121,69,255};
        std::array<uint32_t,8> filter{1920,1080,0x3a088889u,0x3a72b9d6u,0x3e800000u};
        const auto check=[&](Groups tile,Extent reduced=Extent{240,135}) {
            return compute({1920,1080},{240,135},reduced,std::as_bytes(std::span(prep)),
                std::as_bytes(std::span(reduce)),std::as_bytes(std::span(filter)),{120,68,1},tile,{240,135,1});
        };
        require(check({16,9,1})==ComputeCoverage{{1920,1080},{120,68},{121,69},{1920,1080}},
            "the walking capture initializes only the authored tile rectangles, but the entire filtered output");
        require(!check({15,9,1}) && !check({16,9,1},{120,68}),
            "neither the old dispatch guess nor an undersized outlined backing is valid");
        reduce[0]=240;
        require(!check({16,9,1}),"a tile clamp cannot read initialized data outside the prepare dispatch");
        reduce[0]=120;
        filter[3]=0x3a72b9d5u;
        require(!check({16,9,1}),"the packed gather must use the captured inverse dimensions");
        filter[3]=0x3a72b9d6u;
        prep[15]=1;
        require(!check({16,9,1}),"a different depth sampling scale has no authorized footprint");
    }
    {
        std::array<float,24> filter{1,1,0,0,0.5f/1920,0.5f/1080,0,0,-1,-1,-1,1,1,-1,1,1};
        require(PrivateOcclusionFootprint::quarter_texels(std::as_bytes(std::span(filter)),1920,1080),
            "original four taps land at the centers of the four source texels");
        filter[15]=-1;
        require(!PrivateOcclusionFootprint::quarter_texels(std::as_bytes(std::span(filter)),1920,1080),
            "a duplicated tap cannot certify this 2x2 reduction");
        const std::array<float,8> constants{std::bit_cast<float>(0x37280000u),
            std::bit_cast<float>(0x3727c61au),std::bit_cast<float>(0x3dcccd52u)};
        const auto depth=PrivateOcclusionFootprint::depth_projection(std::as_bytes(std::span(constants)));
        std::array<float,16> projection{1,0,0,0,0,1,0,0,0,0,depth.offset,-1,0,0,depth.scale,0};
        constexpr float inverse_far=1.0f/10000.0f;
        require(depth.matches(projection,inverse_far),"captured normalized reverse depth matches the projection and far normalization");
        projection[8]=0.5f;
        require(depth.matches(projection,inverse_far) && !depth.matches(projection,2*inverse_far),
            "off-axis FOV does not select an eye, but a different normalization must reject");
        projection[14]*=2;
        require(!depth.matches(projection,inverse_far),"a different near plane must invalidate the depth mapping");
    }
    for(unsigned scenario{};scenario<26;++scenario) {
        Fixture f;
        using K=R::Submission::Execution::Kind;
        const auto graphics=f.submission.queue;
        const auto compute=handle<VkQueue>(401);
        const auto cmd=handle<VkCommandBuffer>(402);
        auto base=f.image;base.format=base.storage_format=VK_FORMAT_R32_SFLOAT;
        base.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        base.sharing=VK_SHARING_MODE_CONCURRENT;base.concurrent_family_count=3;base.concurrent_families={0,2,4};
        if(scenario==11) base.concurrent_families={0,1,4};
        auto& a=f.pass->attachments.front();a.image=base;
        auto producer=f.submission;producer.sequence=12;producer.legacy_sync=true;
        producer.execution_order.resize(2);
        PrivateCameraImageDependencies journal;
        const auto result=journal.submitted(producer);
        require(result.valid && result.writes.size()==1,"graphics STORE supplies the mip-0 source, not mip 1");
        auto r=std::make_shared<R::CameraRecording>();r->generation=9;
        auto full=base;full.subresource.levelCount=10;full.view=handle<VkImageView>(403);full.view_generation=4;
        auto next=base;next.extent={32,32,1};next.subresource.baseMipLevel=1;
        next.view=handle<VkImageView>(404);next.view_generation=5;
        constexpr auto color=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
        constexpr auto sample=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        constexpr auto rw=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
        const auto transition=[&](uint64_t order,VkImageLayout old,VkImageLayout now,VkAccessFlags access){
            auto b=f.recording->barriers.front();b.order=order;
            b.source_stages=b.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            auto& d=b.images.front().declaration;d.subresourceRange=full.subresource;
            d.subresourceRange.levelCount=VK_REMAINING_MIP_LEVELS;d.oldLayout=old;d.newLayout=now;
            d.srcAccessMask=rw;d.dstAccessMask=access;
            b.images.front().resource=full;
            return b;
        };
        r->barriers={transition(1,color,general,rw),transition(3,general,sample,VK_ACCESS_SHADER_READ_BIT)};
        if(scenario==2) {
            auto& barrier=r->barriers[0].images[0];barrier.declaration.subresourceRange.levelCount=1;
            barrier.resource->subresource.levelCount=1;
        }
        if(scenario==5) r->barriers[1].images.front().declaration.srcAccessMask=VK_ACCESS_SHADER_READ_BIT;
        if(scenario==12) r->barriers[1].destination_stages=VK_PIPELINE_STAGE_TRANSFER_BIT;
        if(scenario==17 || scenario==18) {
            auto& barrier=r->barriers[scenario-17].images.front();
            barrier.declaration.subresourceRange.levelCount=2;barrier.resource->subresource.levelCount=2;
        }
        if(scenario==19) {
            auto& barrier=r->barriers[0].images.front();
            barrier.declaration.subresourceRange.levelCount=4;barrier.resource->subresource.levelCount=4;
        }
        auto down=f.recording->calls.front();down.order=2;down.occlusion_downsample=scenario!=3;
        down.kind=R::ShaderCommand::Dispatch;down.dispatch=std::array<uint32_t,3>{4,4,1};
        if(scenario==13) (*down.dispatch)[0]=3;
        auto in=down.images->front();in.set=in.binding=in.element=0;
        in.layout=general;in.image=full;in.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        in.stages=VK_SHADER_STAGE_COMPUTE_BIT;in.descriptor_set=handle<VkDescriptorSet>(405);
        in.binding_generation=in.descriptor_generation=in.sampler_generation=1;in.sampler=handle<VkSampler>(406);
        in.sampler_nearest_clamp=in.sampler_lod_zero_and_one=true;
        if(scenario==19) in.image.subresource.levelCount=4;
        auto out=in;out.binding=16;out.image=next;out.type=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;out.read_only=false;
        if(scenario==4) out.image.subresource.baseMipLevel=0;
        if(scenario==6) ++out.image.image_generation;
        if(scenario==14) out.image.allocation=handle<VkDeviceMemory>(407);
        if(scenario==16) out.image.subresource.baseArrayLayer=1;
        down.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{in,out});
        auto uniform=downsample_uniform(base.extent.width,base.extent.height,out,down);
        if(scenario==21) uniform.bytes[0]=std::byte{};
        if(scenario==22) uniform.bytes[8]=std::byte{};
        if(scenario==23) uniform.bytes[17]=std::byte{0xff};
        if(scenario==24) ++uniform.slice.allocation_generation;
        if(scenario==25) ++down.buffers.front().descriptor_generation;
        auto ao=down;ao.order=4;ao.occlusion_downsample=false;ao.occlusion_preparation=true;
        auto input=in;input.binding=2;input.layout=sample;
        if(scenario==19) input.image.subresource.levelCount=10;
        if(scenario==7) input.update_after_bind=true;
        if(scenario==8) input.sampler_lod_zero_and_one=false;
        if(scenario==9) input.image.subresource.levelCount=1;
        if(scenario==15) ++input.image.allocation_generation;
        ao.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{input});r->calls={down,ao};
        auto submission=f.submission;submission.sequence=13;submission.queue=compute;submission.family=2;submission.legacy_sync=true;
        if(scenario!=1) submission.batches[0].binary_waits.push_back({handle<VkSemaphore>(408),3,
            {graphics,scenario==10 ? 11u : 12u,0,0},{compute,13,2,0}});
        submission.execution_order={{1,0,cmd,r,1,K::Barrier,0},{2,0,cmd,r,2,K::Shader,0},
            {3,0,cmd,r,3,K::Barrier,1},{4,0,cmd,r,4,K::Shader,1}};
        if(scenario!=20) submission.submitted_downsample_uniforms.emplace(2,uniform);
        const auto observed=journal.submitted(submission);
        require(observed.valid && observed.writes.empty() && observed.reads.empty() &&
            observed.occlusion_low_depth.size()==size_t(scenario==0),
            "the audited two-mip route needs the exact wait, barriers, dispatch and immutable views, not generic content proof");
        if(!scenario) {
            const auto& edge=observed.occlusion_low_depth.front();
            require(edge.mip0.version==result.writes.front().version && edge.mip0.operation.submit==12 &&
                edge.to_general.event==1 && edge.mip1_dispatch.event==2 && edge.to_sample.event==3 &&
                edge.consumer.event==4 && edge.mip1.image.subresource.baseMipLevel==1 && edge.descriptor.binding==2 &&
                edge.constants==uniform.slice && !edge.mip0_raw_depth,
                "retain exact original mip routes and distinct writer versions");
        }
    }
    // Same ordering as the walking capture: compute submit 13, empty
    // graphics wait 17, first consuming draw 20, with later readers too.
    for(unsigned scenario{};scenario<17;++scenario) {
        Fixture f;auto& recording=*f.recording;
        using K=R::Submission::Execution::Kind;
        const auto graphics=f.submission.queue;
        const auto compute=handle<VkQueue>(22);
        const auto sem=handle<VkSemaphore>(23);
        const auto cb=f.submission.execution_order.front().command;
        auto image=f.image;image.format=image.storage_format=VK_FORMAT_R8_UNORM;
        image.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT;
        image.sharing=scenario==3 ? VK_SHARING_MODE_EXCLUSIVE : VK_SHARING_MODE_CONCURRENT;
        image.concurrent_families={0,2,4};image.concurrent_family_count=3;
        image.view=handle<VkImageView>(24);image.view_generation=1;
        auto read=recording.calls.front().images->front();
        read.image=image;read.image.view=handle<VkImageView>(25);read.image.view_generation=2;
        read.layout=VK_IMAGE_LAYOUT_GENERAL;read.set=1;read.binding=17;read.element=11;
        read.descriptor_set=handle<VkDescriptorSet>(26);read.binding_generation=1;read.descriptor_generation=2;
        if(scenario==4) ++read.image.image_generation;
        if(scenario==5 || scenario>=15) read.update_after_bind=true;
        if(scenario==12) read.element=10;
        auto storage=read;storage.image=image;storage.set=storage.element=0;storage.binding=16;
        storage.read_only=storage.update_after_bind=false;
        storage.type=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;storage.stages=VK_SHADER_STAGE_COMPUTE_BIT;
        storage.descriptor_set=handle<VkDescriptorSet>(27);
        auto& barrier=recording.barriers.front();barrier.order=1;
        barrier.images.front().resource=image;
        auto& decl=barrier.images.front().declaration;
        decl.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;decl.newLayout=VK_IMAGE_LAYOUT_GENERAL;
        auto writer=recording.calls.front();writer.order=2;writer.kind=R::ShaderCommand::Dispatch;
        writer.occlusion_writer=scenario!=8;writer.dispatch=std::array<uint32_t,3>{8,8,1};
        writer.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{storage});
        recording.calls.front().images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{read});
        recording.calls.push_back(writer);
        R::Submission produce=f.submission;
        produce.sequence=13;produce.queue=compute;produce.family=2;produce.legacy_sync=true;produce.batches.resize(2);
        const uint32_t writer_batch=scenario==6 ? 1 : 0;
        produce.execution_order={{1,0,cb,f.recording,1,K::Barrier,0},{2,writer_batch,cb,f.recording,2,K::Shader,1}};
        if(scenario==11) produce.execution_order={{1,0,cb,f.recording,2,K::Shader,1}}; // no observed layout
        PrivateCameraImageDependencies journal;
        const auto producer=journal.submitted(produce);
        require(producer.valid && producer.writes.empty(),"AO dispatch must not assert full footprint");

        R::Submission await=f.submission;await.sequence=17;await.legacy_sync=scenario!=10;
        await.execution_order.clear();
        if(scenario!=1 && scenario!=13 && scenario!=14) await.batches.front().binary_waits.push_back({sem,1,
            {compute,scenario==2 ? 12u : 13u,2,0},{graphics,17,scenario==7 ? 4u : 0u,0}});
        journal.submitted(await);
        if(scenario==9) {
            R::Submission overwrite=produce;overwrite.sequence=18;
            // A different storage write to the same allocation invalidates
            // the transferred version even on another queue.
            recording.calls[1].occlusion_writer=false;
            overwrite.execution_order={{1,0,cb,f.recording,2,K::Shader,1}};
            require(journal.submitted(overwrite).valid,"observed storage overwrite");
        }
        auto consume=f.submission;consume.sequence=20;consume.legacy_sync=true;
        consume.execution_order={{1,0,cb,f.recording,4,K::Shader,0}};
        if(scenario==13 || scenario==14) {
            // A wait in a later batch of the same vkQueueSubmit is too late.
            const uint32_t wait_batch=scenario==13 ? 1 : 0;
            consume.batches.resize(2);
            consume.batches[wait_batch].binary_waits.push_back({sem,1,{compute,13,2,0},{graphics,20,0,wait_batch}});
        }
        if(scenario>=15) {
            auto snapshot=read;++snapshot.descriptor_generation;
            if(scenario==16) ++snapshot.binding_generation; // recycled set handle
            consume.submitted_occlusion_samples.emplace(1,snapshot);
        }
        const auto result=journal.submitted(consume);
        require(result.valid && result.reads.empty() && result.occlusion.size()==((scenario==0 || scenario==14 || scenario==15) ? 1u : 0u),
            "only the exact observed concurrent image crosses the accepted signal/wait");
        if(!scenario) {
            const auto& edge=result.occlusion.front();
            require(edge.dispatch.submit==13 && edge.draw.submit==20 && edge.handoff.wait.submit==17 &&
                edge.storage.image.image==edge.sample.image.image && edge.storage.image.view!=edge.sample.image.view,
                "separate producer/consumer views, dispatch, draw, and semaphore wait identities");
            consume.sequence=26;
            require(journal.submitted(consume).occlusion.size()==1,"later graphics batches inherit the wait");
        }
    }
    for(unsigned scenario{};scenario<10;++scenario) {
        Fixture f;auto& recording=*f.recording;
        using K=R::Submission::Execution::Kind;
        const auto command=f.submission.execution_order.front().command;
        const auto event=[&](uint64_t order,K kind,size_t index) {
            return R::Submission::Execution{order,0,command,f.recording,order,kind,index};
        };
        auto packed=f.image;packed.format=packed.storage_format=VK_FORMAT_D32_SFLOAT_S8_UINT;
        packed.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        auto& src=f.pass->attachments.front();src.roles=R::DepthStencil;src.image=packed;
        src.layout=src.description.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        auto raw=packed;raw.format=raw.storage_format=VK_FORMAT_D32_SFLOAT;
        raw.image=handle<VkImage>(90);raw.allocation=handle<VkDeviceMemory>(91);raw.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
        raw.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        raw.sharing=VK_SHARING_MODE_CONCURRENT;raw.concurrent_families={0,2,4};raw.concurrent_family_count=3;
        auto pass=std::make_shared<R::RenderPassScope>(*f.pass);pass->single_subpass=true;
        auto& out=pass->attachments.front();out.image=raw;out.description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
        out.layout=out.description.initialLayout=out.description.finalLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        if(scenario==6) out.description.storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        auto border=recording.barriers.front();
        const auto setup=[&](auto& b,R::ImageSlice image,VkImageLayout before) {
            b.source_stages=VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;b.images.front().resource=image;
            auto& d=b.images.front().declaration;d.image=image.image;d.subresourceRange=image.subresource;
            d.oldLayout=before;d.srcAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        };
        setup(recording.barriers.front(),packed,VK_IMAGE_LAYOUT_GENERAL);
        setup(border,raw,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);border.order=7;
        if(scenario==1) recording.barriers.front().source_stages=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        if(scenario==2) border.images.front().declaration.dstAccessMask=0;
        recording.barriers.push_back(border);
        recording.render_passes.push_back({4,R::RenderPassBoundary::Kind::Begin,{},pass,{}});
        recording.render_passes.push_back({6,R::RenderPassBoundary::Kind::End,pass,{},{}});
        auto draw=recording.calls.front();draw.order=5;draw.render_scope=pass;draw.inside_render_pass=true;
        draw.motion_program=scenario==3 ? QuanticMotionShader::Unknown : QuanticMotionShader::RawDepthCopy;
        draw.draw=R::RecordedCameraCommand::DrawArguments{3,1,0,0};
        draw.display_raster=PrivateDisplayRaster{VkViewport{0,0,64,64,0,1},pass->area};
        if(!scenario) {
            draw.raw_depth_uv.emplace();
            auto vertices=std::make_shared<R::DisplayVertices>();
            vertices->slice.size=PrivateDepthFootprint::buffer_bytes;
            constexpr std::array<float,18> triangle{-1,3,0,1,0,2,3,-1,0,1,2,0,-1,-1,0,1,0,0};
            std::memcpy(vertices->bytes.data(),triangle.data(),sizeof(triangle));draw.display_vertices=vertices;
        }
        auto sample=draw.images->front();sample.set=sample.binding=0;sample.image=packed;
        sample.image.subresource.aspectMask=scenario==4 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        sample.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        sample.sampler_lod_zero=sample.sampler_nearest_clamp=true;
        draw.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{sample});recording.calls[0]=draw;
        draw.order=8;draw.motion_program=QuanticMotionShader::VelocityReprojection;draw.render_scope.reset();
        sample.image=raw;sample.binding=1;
        if(scenario==5) ++sample.image.view_generation,++sample.image.image_generation;
        draw.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{sample});recording.calls.push_back(draw);
        f.submission.execution_order={event(1,K::RenderPass,0),event(2,K::RenderPass,1),event(3,K::Barrier,0),
            event(4,K::RenderPass,2),event(5,K::Shader,0),event(6,K::RenderPass,3),event(7,K::Barrier,1),event(8,K::Shader,1)};
        if(scenario>=7) {
            auto motion=f.image;motion.format=motion.storage_format=VK_FORMAT_R16G16_SFLOAT;
            motion.image=handle<VkImage>(101);motion.allocation=handle<VkDeviceMemory>(102);
            auto snapshot=motion;snapshot.image=handle<VkImage>(103);snapshot.allocation=handle<VkDeviceMemory>(104);
            auto source=std::make_shared<R::RenderPassScope>(*pass);
            auto& a=source->attachments.front();a.image=motion;a.roles=R::Color;a.color_slot=0;
            a.description.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;a.description.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
            a.layout=a.description.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
            auto target=std::make_shared<R::RenderPassScope>(*source);
            target->attachments.front().description.initialLayout=VK_IMAGE_LAYOUT_GENERAL;
            target->attachments.front().description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            recording.render_passes.insert(recording.render_passes.end(),{
                {8,R::RenderPassBoundary::Kind::Begin,{},source,{}},{9,R::RenderPassBoundary::Kind::End,source,{},{}},
                {13,R::RenderPassBoundary::Kind::Begin,{},target,{}},{15,R::RenderPassBoundary::Kind::End,target,{},{}}
            });
            const auto transition=[](const R::ImageSlice& i,VkImageLayout from,VkImageLayout to,VkAccessFlags src,VkAccessFlags dst) {
                VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                b.image=i.image;b.subresourceRange=i.subresource;
                b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                b.oldLayout=from;b.newLayout=to;b.srcAccessMask=src;b.dstAccessMask=dst;
                return R::ImageBarrier{b,i};
            };
            constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
            constexpr auto dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            constexpr auto readable=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            R::BarrierCommand before;before.order=10;before.declarations_complete=true;
            before.source_stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            before.destination_stages=VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            before.images={transition(motion,general,general,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|(scenario==8 ? 0 : VK_ACCESS_TRANSFER_READ_BIT)),
                transition(snapshot,VK_IMAGE_LAYOUT_UNDEFINED,dst,0,VK_ACCESS_TRANSFER_WRITE_BIT)};
            R::BarrierCommand after;after.order=12;after.declarations_complete=true;
            after.source_stages=VK_PIPELINE_STAGE_TRANSFER_BIT;after.destination_stages=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            after.images={transition(snapshot,dst,readable,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT)};
            recording.barriers.push_back(before);recording.barriers.push_back(after);
            R::ImageTransfer transfer;transfer.order=11;transfer.kind=R::ImageTransfer::Kind::Copy;
            transfer.source=motion.image;transfer.destination=snapshot.image;
            transfer.source_layout=general;transfer.destination_layout=dst;transfer.resources_complete=true;
            transfer.resources.emplace_back(motion,snapshot);
            transfer.copies.push_back({{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},motion.extent});
            recording.transfers.push_back(transfer);
            auto velocity=sample;velocity.binding=0;velocity.image=snapshot;
            draw.order=14;draw.render_scope=target;
            draw.original_motion_sample=velocity;draw.original_motion_sample->image=motion;
            R::RecordedCameraCommand::Redirection redirect;
            redirect.transaction=453;redirect.motion.emplace();draw.redirections={redirect};
            if(scenario==9) ++sample.image.image_generation;
            draw.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{velocity,sample});
            recording.calls.back()=draw;
            auto& order=f.submission.execution_order;order.pop_back();
            order.insert(order.end(),{event(8,K::RenderPass,4),event(9,K::RenderPass,5),event(10,K::Barrier,2),
                event(11,K::Transfer,0),event(12,K::Barrier,3),event(13,K::RenderPass,6),event(14,K::Shader,1),
                event(15,K::RenderPass,7)});
        }
        PrivateCameraImageDependencies tracker;const auto report=tracker.submitted(f.submission);
        require(report.valid && report.neutral_clears.empty() && report.copies.size()==size_t(scenario>=7 && scenario!=8),
            "raw depth never becomes neutral or a color copy");
        const bool copy=scenario==0 || scenario==2 || scenario==5 || scenario>=7;
        require(report.raw_depth_copies.size()==size_t(copy),"raw depth requires the exact shader, depth-aspect grant and STORE");
        if(copy) {
            const auto& c=report.raw_depth_copies.front();
            require(c.sample.source.operation.event==2 && c.sample.operation.event==5 &&
                c.sample.source.image.subresource.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT && c.store.operation.event==6,
                "depth/stencil attachment STORE joins its separate depth-only sampled view");
        }
        const auto verified=std::any_of(report.reads.begin(),report.reads.end(),[](const auto& r) {
            return r.operation.event==8 && r.binding==1 &&
                r.source.encoding==PrivateCameraImageDependencies::Encoding::RawDepthCopy;
        });
        require(verified==(scenario==0),"b1 tracks the exact raw copy only through the required stage and generation");
        require(report.motion_snapshots.size()==size_t(scenario==7),"one exact draw needs both the retained velocity version and raw depth");
        if(!scenario) for(unsigned variant{};variant<36;++variant) {
            auto producer=f.submission;producer.sequence=12;producer.legacy_sync=true;
            if(variant==2) {
                // The wait can cover the STORE but cannot retroactively
                // cover the producer's transition in a later signal batch.
                producer.batches.resize(2);
                producer.execution_order[6].batch=producer.execution_order[7].batch=1;
            }
            auto mip0=f.image;mip0.format=mip0.storage_format=VK_FORMAT_R32_SFLOAT;
            mip0.image=handle<VkImage>(60);mip0.allocation=handle<VkDeviceMemory>(61);mip0.extent={32,32,1};
            mip0.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
            mip0.sharing=VK_SHARING_MODE_CONCURRENT;mip0.concurrent_families={0,2,4};mip0.concurrent_family_count=3;
            if(variant>=7) {
                auto r=std::make_shared<R::CameraRecording>(recording);
                for(auto& e:producer.execution_order) e.recording=r;
                auto scope=std::make_shared<R::RenderPassScope>(*pass);scope->area.extent={32,32};
                auto z=scope->attachments.front();z.index=1;z.image.extent=mip0.extent;
                z.image.image=handle<VkImage>(62);z.image.allocation=handle<VkDeviceMemory>(63);
                auto a=f.pass->attachments.front();a.roles=R::Color;a.color_slot=0;a.image=mip0;
                a.layout=a.description.initialLayout=a.description.finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                a.description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
                scope->attachments={a,z};
                auto mip_draw=recording.calls.front();
                mip_draw.order=9;mip_draw.render_scope=scope;mip_draw.raw_depth_uv.reset();
                mip_draw.motion_program=variant==8 ? QuanticMotionShader::Unknown : QuanticMotionShader::AoReduceFragment;
                mip_draw.display_vertices.reset();
                auto b0=sample;b0.binding=0;b0.image=raw;b0.image.view=handle<VkImageView>(56);b0.image.view_generation=8;
                b0.descriptor_set=handle<VkDescriptorSet>(64);b0.descriptor_generation=b0.binding_generation=3;
                b0.sampler=handle<VkSampler>(65);b0.sampler_generation=4;
                mip_draw.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{b0});
                r->calls[1]=mip_draw;
                r->render_passes.push_back({8,R::RenderPassBoundary::Kind::Begin,{},scope,{}});
                r->render_passes.push_back({10,R::RenderPassBoundary::Kind::End,scope,{},{}});
                producer.execution_order.pop_back();
                const auto append=[&](uint64_t order,K kind,size_t index) {
                    producer.execution_order.push_back({order,0,command,r,order,kind,index});
                };
                append(8,K::RenderPass,4);append(9,K::Shader,1);append(10,K::RenderPass,5);
                if(variant!=11) {
                    R::Submission::Mip0Footprint proof;
                    proof.projection={0.001f,0.0001f,0.1f};proof.source_extent={variant==12 ? 32u : 64u,64};
                    producer.submitted_mip0_footprints.emplace(9,proof);
                }
                if(variant==9) {
                    // Same image and view, but a second fully proved raw STORE
                    // occurs after the mip-0 draw and before HBAO.
                    auto copy_draw=r->calls[0];copy_draw.order=13;r->calls.push_back(copy_draw);
                    auto prep=border;prep.order=11;
                    auto& b=prep.images.front().declaration;
                    std::swap(b.oldLayout,b.newLayout);b.srcAccessMask=VK_ACCESS_SHADER_READ_BIT;
                    b.dstAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                    r->barriers.push_back(prep);auto finish=border;finish.order=15;r->barriers.push_back(finish);
                    r->render_passes.push_back({12,R::RenderPassBoundary::Kind::Begin,{},pass,{}});
                    r->render_passes.push_back({14,R::RenderPassBoundary::Kind::End,pass,{},{}});
                    append(11,K::Barrier,2);append(12,K::RenderPass,6);append(13,K::Shader,2);
                    append(14,K::RenderPass,7);append(15,K::Barrier,3);
                }
            }
            PrivateCameraImageDependencies journal;
            if(variant<24) require(journal.submitted(producer).raw_depth_copies.front().full_footprint,
                "original pinned raw depth copy and footprint");
            auto compute=std::make_shared<R::CameraRecording>();compute->generation=13;
            auto ao=recording.calls.front();
            ao.order=1;ao.inside_render_pass=false;ao.render_scope.reset();ao.kind=R::ShaderCommand::Dispatch;
            ao.dispatch=std::array<uint32_t,3>{4,4,1};ao.occlusion_preparation=variant!=3;
            auto input=sample;input.set=input.binding=input.element=0;input.image=raw;
            input.stages=VK_SHADER_STAGE_COMPUTE_BIT;input.image.view=handle<VkImageView>(56);input.image.view_generation=8;
            input.descriptor_set=handle<VkDescriptorSet>(57);input.descriptor_generation=input.binding_generation=3;
            if(variant==4) ++input.image.allocation_generation;
            if(variant==5) input.update_after_bind=true;
            if(variant==6) input.image.subresource.levelCount=2;
            ao.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{input});compute->calls={ao};
            auto consumer=producer;consumer.sequence=13;consumer.queue=handle<VkQueue>(58);consumer.family=2;
            consumer.batches.resize(1);
            if(variant!=1) consumer.batches.front().binary_waits.push_back({handle<VkSemaphore>(59),6,
                {producer.queue,12,0,0},{consumer.queue,13,2,0}});
            consumer.execution_order={{1,0,command,compute,1,K::Shader,0}};
            if(variant>=7) {
                auto view=mip0;view.view=handle<VkImageView>(66);view.view_generation=3;view.subresource.levelCount=6;
                if(variant==7 || variant==8 || variant==9 || variant==11 || variant==12) {
                    const auto witness=journal.hbao_depth_inputs(producer.queue,input.image,view);
                    require(bool(witness)==(variant==7),"record-time AO cannot borrow a stale raw copy or missing mip-0 proof");
                    if(witness) {
                        require(witness->raw.version==witness->mip0_input.source.version &&
                            witness->raw.operation.event==6 && witness->mip0.operation.event==10,
                            "record-time AO names the exact executed depth stores");
                        auto recycled=view;++recycled.allocation_generation;
                        require(!journal.hbao_depth_inputs(producer.queue,input.image,recycled) &&
                            !journal.hbao_depth_inputs(consumer.queue,input.image,view),
                            "a recycled allocation or foreign graphics queue cannot issue the witness");
                    }
                }
                auto next=mip0;next.view=handle<VkImageView>(67);next.view_generation=3;next.subresource.baseMipLevel=1;
                next.extent={16,16,1};
                constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;
                constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                constexpr auto rw=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
                const auto transition=[&](uint64_t order,VkImageLayout old,VkImageLayout now,VkAccessFlags access) {
                    auto change=border;change.order=order;change.source_stages=change.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
                    auto& b=change.images.front().declaration;
                    b.image=view.image;b.subresourceRange=view.subresource;
                    b.oldLayout=old;b.newLayout=now;b.srcAccessMask=rw;b.dstAccessMask=access;
                    change.images.front().resource=view;
                    return change;
                };
                compute->barriers={transition(1,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,general,rw),
                    transition(3,general,sampled,VK_ACCESS_SHADER_READ_BIT)};
                auto mips=input;mips.image=view;mips.layout=general;
                mips.sampler=handle<VkSampler>(68);mips.sampler_generation=4;
                mips.sampler_lod_zero=false;mips.sampler_lod_zero_and_one=true;
                auto mip1=mips;mip1.binding=16;mip1.image=next;mip1.read_only=false;mip1.type=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                auto down=ao;down.order=2;down.occlusion_preparation=false;down.occlusion_downsample=true;
                down.dispatch=std::array<uint32_t,3>{2,2,1};
                down.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{mips,mip1});
                auto constants=downsample_uniform(32,32,mip1,down);
                if(variant!=10) consumer.submitted_downsample_uniforms.emplace(2,constants);
                mips.binding=2;mips.layout=sampled;ao.order=4;
                ao.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{input,mips});compute->calls={down,ao};
                consumer.execution_order={{1,0,command,compute,1,K::Barrier,0},{2,0,command,compute,2,K::Shader,0},
                    {3,0,command,compute,3,K::Barrier,1},{4,0,command,compute,4,K::Shader,1}};
                if(variant>=13) {
                    constexpr auto r=VK_ACCESS_SHADER_READ_BIT,w=VK_ACCESS_SHADER_WRITE_BIT;
                    const auto target=[&](unsigned n,VkFormat format,uint32_t width,uint32_t height) {
                        auto image=mip0;image.format=image.storage_format=format;image.extent={width,height,1};
                        image.image=handle<VkImage>(600+n);image.allocation=handle<VkDeviceMemory>(610+n);
                        image.view=handle<VkImageView>(620+n);image.view_generation=2;
                        return image;
                    };
                    const auto packed=target(0,VK_FORMAT_R16_UINT,64,64),tiles=target(1,VK_FORMAT_R8_UINT,8,8);
                    const auto reduced=target(2,VK_FORMAT_R8_UINT,8,8),out=target(3,VK_FORMAT_R8_UNORM,64,64);
                    auto noise=target(4,VK_FORMAT_R8_UNORM,16,16);
                    noise.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                    noise.subresource.levelCount=5;
                    auto filter_noise=target(5,VK_FORMAT_R8_UNORM,variant==23 ? 16u : 32u,32);
                    filter_noise.usage=noise.usage;
                    if(variant==31) ++filter_noise.allocation_generation;
                    const auto access=[&](uint32_t binding,R::ImageSlice image,bool read) {
                        auto i=mips;i.binding=binding;i.image=image;i.read_only=read;
                        i.type=read ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                        i.layout=read ? sampled : general;
                        return i;
                    };
                    ao.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{
                        input,mips,access(3,noise,true),access(16,packed,false),access(17,tiles,false)});
                    compute->calls[1]=ao;
                    auto reduced_sample=reduced;reduced_sample.format=VK_FORMAT_R8_UNORM;
                    if(variant==14) ++reduced_sample.allocation_generation;
                    auto tile=ao;tile.order=6;tile.occlusion_preparation=false;tile.occlusion_tile_reduce=variant!=16;
                    tile.dispatch=std::array<uint32_t,3>{1,1,1};
                    tile.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{access(0,tiles,true),access(16,reduced,false)});
                    auto filter=tile;filter.order=8;filter.occlusion_tile_reduce=false;filter.occlusion_writer=true;
                    if(variant==22) tile.dispatch=std::array<uint32_t,3>{2,1,1};
                    filter.dispatch=std::array<uint32_t,3>{variant==17 ? 7u : 8u,8,1};
                    auto gather=access(1,packed,true);
                    gather.sampler_linear_clamp=variant!=19;gather.sampler_lod_zero=true;
                    filter.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{access(0,reduced_sample,true),
                        gather,access(2,filter_noise,true),access(16,out,false)});
                    auto tile_constants=downsample_uniform(64,64,tile.images->back(),tile);
                    constexpr std::array<uint32_t,8> tile_words{4,4,5,5,255};
                    std::memcpy(tile_constants.bytes.data(),tile_words.data(),tile_constants.bytes.size());
                    if(variant!=21) consumer.submitted_ao_tail_uniforms.emplace(6,tile_constants);
                    auto filter_constants=downsample_uniform(64,64,filter.images->back(),filter);
                    constexpr auto reciprocal=std::bit_cast<uint32_t>(1.f/64);
                    constexpr std::array<uint32_t,8> filter_words{64,64,reciprocal,reciprocal};
                    std::memcpy(filter_constants.bytes.data(),filter_words.data(),filter_constants.bytes.size());
                    if(variant==20) ++filter_constants.slice.memory_offset;
                    consumer.submitted_ao_tail_uniforms.emplace(8,filter_constants);
                    R::HbaoUniform prep_constants;
                    prep_constants.groups=*ao.dispatch;
                    std::array<uint32_t,48> prep_words{};
                    prep_words[14]=prep_words[15]=2;
                    prep_words[28]=prep_words[29]=std::bit_cast<uint32_t>(64.f);
                    prep_words[30]=prep_words[31]=prep_words[34]=prep_words[35]=reciprocal;
                    std::memcpy(prep_constants.bytes.data(),prep_words.data(),prep_constants.bytes.size());
                    consumer.submitted_hbao_uniforms.emplace(4,prep_constants);
                    compute->calls.push_back(tile);compute->calls.push_back(filter);
                    const auto change=[](const R::ImageSlice& i,VkImageLayout from,VkImageLayout to,
                        VkAccessFlags src,VkAccessFlags dst) {
                        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                        b.image=i.image;b.subresourceRange=i.subresource;
                        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                        b.oldLayout=from;b.newLayout=to;b.srcAccessMask=src;b.dstAccessMask=dst;
                        return R::ImageBarrier{b,i};
                    };
                    for(auto i:{packed,tiles,out}) compute->barriers[1].images.push_back(change(i,sampled,general,r,r|w));
                    auto first=compute->barriers.front();first.order=5;
                    first.images={change(tiles,general,sampled,variant==15 ? r : r|w,r),change(reduced,sampled,general,r,r|w)};
                    auto second=first;second.order=7;
                    second.images={change(reduced,general,sampled,r|w,r),change(packed,general,sampled,r|w,r)};
                    compute->barriers.push_back(first);compute->barriers.push_back(second);
                    consumer.execution_order.insert(consumer.execution_order.end(),{
                        {5,0,command,compute,5,K::Barrier,2},{6,0,command,compute,6,K::Shader,2},
                        {7,0,command,compute,7,K::Barrier,3},{8,0,command,compute,8,K::Shader,3}});
                    if(variant==18) { // Output may no longer be used as the published compute result.
                        auto later=first;later.order=9;later.images={change(out,general,sampled,w,r)};
                        compute->barriers.push_back(later);
                        consumer.execution_order.push_back({9,0,command,compute,9,K::Barrier,4});
                    }
                    if(variant>=24) {
                        auto uploads=std::make_shared<R::CameraRecording>();uploads->generation=16;
                        auto init=R::Submission{};
                        init.sequence=11;init.result=VK_SUCCESS;init.legacy_sync=init.recordings_current=true;
                        const bool cross=variant==25 || variant==26 || variant==32 || variant==35;
                        // Variant 35 shares the graphics signal that comes after both uploads.
                        init.queue=variant==35 ? producer.queue : cross ? handle<VkQueue>(640) : consumer.queue;
                        init.family=variant==35 ? 0 : cross ? 4 : 2;
                        init.batches.resize(variant==32 ? 2 : 1);
                        const auto emit=[&](K kind,size_t index,uint32_t batch=0) {
                            const auto n=init.execution_order.size()+1;
                            init.execution_order.push_back({n,batch,command,uploads,n,kind,index});
                            return n;
                        };
                        constexpr auto dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                        for(auto image:{noise,filter_noise}) {
                            const bool prep=image.image==noise.image;
                            if(variant==31 && !prep) --image.allocation_generation;
                            auto barrier=R::BarrierCommand{};barrier.declarations_complete=true;
                            barrier.source_stages=VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                            barrier.destination_stages=VK_PIPELINE_STAGE_TRANSFER_BIT;
                            barrier.images={change(image,VK_IMAGE_LAYOUT_UNDEFINED,dst,0,VK_ACCESS_TRANSFER_WRITE_BIT)};
                            barrier.order=emit(K::Barrier,uploads->barriers.size());
                            uploads->barriers.push_back(barrier);
                            image.subresource.levelCount=1;
                            R::ImageMutation upload;upload.kind=R::ImageMutation::Kind::BufferUpload;
                            upload.destination=image.image;upload.layout=dst;upload.resources_complete=true;
                            upload.source=R::BufferSlice{handle<VkBuffer>(636),handle<VkDeviceMemory>(637),1,1,0,2048,0};
                            const VkBufferImageCopy whole{32,variant==29 && !prep ? 64u : 0u,0,
                                {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},image.extent};
                            upload.regions={whole};upload.images={image};
                            upload.order=emit(K::ImageMutation,uploads->image_mutations.size());
                            if(variant!=28 || prep) init.submitted_ao_noise_uploads.push_back(upload.order);
                            uploads->image_mutations.push_back(std::move(upload));
                            barrier.source_stages=VK_PIPELINE_STAGE_TRANSFER_BIT;
                            barrier.destination_stages=cross ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
                            barrier.images[0].declaration.oldLayout=dst;
                            barrier.images[0].declaration.newLayout=sampled;
                            barrier.images[0].declaration.srcAccessMask=variant==27 ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT;
                            barrier.images[0].declaration.dstAccessMask=cross ? 0 : VK_ACCESS_SHADER_READ_BIT;
                            // Put the later texture's transition beyond the signaled batch.
                            barrier.order=emit(K::Barrier,uploads->barriers.size(),variant==32 && !prep ? 1 : 0);
                            uploads->barriers.push_back(barrier);
                        }
                        if(variant==30 || variant==33) {
                            auto barrier=uploads->barriers.back();
                            auto& d=barrier.images.front().declaration;
                            if(variant==33) {
                                // An unrelated allocation alias can destroy the certified contents.
                                auto alias=filter_noise;alias.image=handle<VkImage>(638);
                                d.image=alias.image;barrier.images.front().resource=alias;
                            }
                            d.oldLayout=variant==30 ? sampled : VK_IMAGE_LAYOUT_UNDEFINED;d.newLayout=dst;
                            d.srcAccessMask=r;d.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
                            barrier.order=emit(K::Barrier,uploads->barriers.size());
                            uploads->barriers.push_back(barrier);
                        }
                        if(variant==34) {
                            auto mip=noise;mip.subresource={VK_IMAGE_ASPECT_COLOR_BIT,1,1,0,1};mip.extent={8,8,1};
                            auto barrier=uploads->barriers[0];
                            barrier.images={change(mip,sampled,dst,r,VK_ACCESS_TRANSFER_WRITE_BIT)};
                            barrier.order=emit(K::Barrier,uploads->barriers.size());
                            uploads->barriers.push_back(barrier);
                            auto upload=uploads->image_mutations.front();
                            upload.regions={{512,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,1,0,1},{},mip.extent}};
                            upload.images={mip};upload.order=emit(K::ImageMutation,uploads->image_mutations.size());
                            uploads->image_mutations.push_back(upload);
                            barrier.source_stages=VK_PIPELINE_STAGE_TRANSFER_BIT;
                            barrier.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
                            barrier.images={change(mip,dst,sampled,VK_ACCESS_TRANSFER_WRITE_BIT,r)};
                            barrier.order=emit(K::Barrier,uploads->barriers.size());
                            uploads->barriers.push_back(barrier);
                        }
                        if(cross && variant!=26 && variant!=35) consumer.batches[0].binary_waits.push_back({handle<VkSemaphore>(639),7,
                            {init.queue,11,init.family,0},{consumer.queue,13,2,0}});
                        require(journal.submitted(init).valid,"noise initialization executes before world depth");
                        require(journal.submitted(producer).raw_depth_copies.front().full_footprint,
                            "noise evidence does not interfere with the original eye-depth route");
                    }
                    const auto after=journal.submitted(consumer);
                    const bool has_chain=variant==13 || variant>=18;
                    require(after.valid && after.occlusion_chains.size()==size_t(has_chain),
                        "HBAO lineage requires both exact visibility barriers, reducers, identities and extents");
                    if(has_chain) require(after.occlusion_chains.front()->coverage.has_value()==(variant==13 || variant==18 || variant>=24),
                        "HBAO coverage requires submitted B52, exact resource addressing and the logical tile dispatch");
                    if(has_chain) {
                        const auto& chain=*after.occlusion_chains.front();
                        if(chain.noise_reads.has_value()!=(variant==24 || variant==25 || variant==34 || variant==35)) {
                            std::cerr<<"Unexpected AO noise receipt for variant "<<variant<<'\n';
                            require(false,"both exact mip-zero uploads must survive through the two compute reads");
                        }
                        if(chain.noise_reads) {
                            const auto& reads=*chain.noise_reads;
                            require(reads[0].read==chain.full.dispatch && reads[1].read==chain.filter &&
                                reads[0].upload.submit==11 && reads[1].upload.submit==11 &&
                                bool(reads[0].handoff)==(variant==25 || variant==35) &&
                                bool(reads[1].handoff)==(variant==25 || variant==35),
                                "reads retain their own upload and original compute visibility");
                        }
                    }
                    auto reader=std::make_shared<R::CameraRecording>();reader->generation=15;
                    auto reads=recording.calls[0];reads.order=1;
                    auto sample=access(17,out,true);sample.layout=general;sample.set=1;sample.element=11;
                    sample.stages=VK_SHADER_STAGE_FRAGMENT_BIT;
                    reads.images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{sample});reader->calls={reads};
                    auto receiver=producer;receiver.sequence=14;receiver.queue=producer.queue;
                    receiver.batches[0].binary_waits={{handle<VkSemaphore>(635),7,{consumer.queue,13,2,0},{producer.queue,14,0,0}}};
                    receiver.execution_order={{1,0,command,reader,1,K::Shader,0}};
                    const auto graphics=journal.submitted(receiver);
                    require(graphics.valid && graphics.occlusion.size()==size_t(variant!=18),
                        "only the original live writer has a compute-to-graphics read");
                    if(variant!=18) require(bool(graphics.occlusion.front().chain)==has_chain,
                        "a final writer and binary wait cannot substitute for the internal HBAO chain");
                    continue;
                }
            }
            const auto depths=journal.submitted(consumer);
            require(depths.valid && depths.occlusion_full_depth.size()==size_t(variant==0 || variant>=7),
                "AO full depth requires the exact cross-queue write, completed layout scope and immutable binding");
            if(!variant) require(depths.occlusion_full_depth.front().source.operation.event==6 &&
                depths.occlusion_full_depth.front().descriptor.binding==0 && depths.reads.empty(),
                "the full depth edge is not generalized to other mip levels or generic image reads");
            if(variant>=7) {
                require(depths.occlusion_low_depth.size()==size_t(variant!=10),"mip-1 coverage requires submitted b52");
                if(variant!=10) {
                    const auto& joined=depths.occlusion_low_depth.front().mip0_raw_depth;
                    require(bool(joined)==(variant==7 || variant>=11),"matching allocations alone cannot unite two different raw depth versions");
                    require(bool(depths.occlusion_low_depth.front().mip0_footprint)==(variant==7),
                        "a stale or missing mip-0 footprint cannot ride on a valid depth route");
                    if(joined) require(joined->source.version==depths.occlusion_full_depth.front().source.version &&
                        depths.occlusion_full_depth.front().scene_depth &&
                        depths.occlusion_full_depth.front().scene_depth->source.operation.event==2,
                        "both AO branches trace back to the same original scene-depth STORE");
                }
            }
        }
    }
    for(unsigned scenario{};scenario<20;++scenario) {
        Fixture f;auto& b=f.recording->barriers[0];auto& d=b.images[0].declaration;
        if(scenario==1) d.srcAccessMask=0;
        if(scenario==2) b.source_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        if(scenario==3) d.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        if(scenario==4) b.destination_stages=VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
        if(scenario==5) b.flags=VK_DEPENDENCY_BY_REGION_BIT;
        if(scenario==6) d.dstQueueFamilyIndex=1;
        if(scenario==7) d.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        if(scenario==8) f.pass->area.extent.width=32;
        if(scenario==9) f.pass->attachments[0].description.storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if(scenario==10) d.oldLayout=VK_IMAGE_LAYOUT_GENERAL;
        if(scenario==11 || scenario==12 || scenario==13) {
            auto images=std::make_shared<R::ImageAccessList>(*f.recording->calls[0].images);
            if(scenario==11) images->front().update_after_bind=true;
            if(scenario==12) ++images->front().image.image_generation;
            if(scenario==13) images->front().image.subresource.baseMipLevel=1;
            f.recording->calls[0].images=images;
        }
        if(scenario==14) f.submission.result=VK_ERROR_DEVICE_LOST;
        if(scenario==15) f.recording->calls[0].potential_work=false;
        if(scenario==16) {b.source_stages=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;b.destination_stages=VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;d.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;d.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT;}
        if(scenario==17) {VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};memory.srcAccessMask=d.srcAccessMask;memory.dstAccessMask=d.dstAccessMask;b.memory.push_back(memory);d.srcAccessMask=d.dstAccessMask=0;}
        if(scenario==18) {f.submission.execution_order[3].ordinal=3;}
        if(scenario==19) {f.recording->calls[0].image_bindings_complete=false;}
        PrivateCameraImageDependencies resolver;const auto report=resolver.submitted(f.submission);
        if(scenario==0 || scenario==16 || scenario==17) {
            require(report.valid && report.reads.size()==1,"actual matching barrier makes the stored image visible");
            const auto& r=report.reads[0];require(r.token && r.source.version && r.source.operation.event==2 && r.dependency.event==3 && r.operation.event==4 &&
                r.set==2 && r.binding==7 && r.element==0 && r.descriptor_read,"exact source, dependency, read and descriptor coordinates retained");
        } else require(report.reads.empty(),"order alone, wrong scope, stale resource, partial store, mutable descriptor or failed submit supplies no read proof");
        if(scenario==14 || scenario==18 || scenario==19) require(!report.valid,"bad submission/recording cannot issue partial successful report");
    }
    for(unsigned scenario{};scenario<5;++scenario) {
        Fixture f;PrivateCameraImageDependencies resolver;
        auto first=f.submission;first.execution_order.resize(2);
        const auto stored=resolver.submitted(first);require(stored.valid && stored.writes.size()==1,"original STORE observed");
        f.submission.sequence=2;f.submission.execution_order.erase(f.submission.execution_order.begin(),f.submission.execution_order.begin()+2);
        for(size_t i{};i<f.submission.execution_order.size();++i) f.submission.execution_order[i].ordinal=i+1;
        if(scenario==1) f.submission.queue=handle<VkQueue>(22);
        if(scenario==2) f.submission.sequence=1;
        if(scenario==3) f.submission.recordings_current=false;
        if(scenario==4) {auto other=std::make_shared<R::CameraRecording>(*f.recording);other->generation=8;
            for(auto& e:f.submission.execution_order){e.command=handle<VkCommandBuffer>(31);e.recording=other;}}
        const auto read=resolver.submitted(f.submission);
        require((scenario==0 || scenario==4) ? read.valid && read.reads.size()==1 : !read.valid && read.reads.empty(),
            "actual later submit/independent recording can synchronize prior write; queue/order/generation guesses cannot");
    }
    for(unsigned scenario{};scenario<7;++scenario) {
        Fixture f;
        PrivateCameraImageDependencies journal;
        auto original=f.submission;
        original.legacy_sync=true;
        original.execution_order.resize(2);
        const auto stored=journal.submitted(original);
        require(stored.valid && stored.writes.size()==1,"retained graphics STORE");
        auto foreign=f.submission;
        foreign.legacy_sync=scenario!=3;
        foreign.sequence=2;
        foreign.family=2;
        foreign.queue=handle<VkQueue>(22);
        foreign.execution_order.clear();
        if(scenario==1 || scenario==2 || scenario==5) {
            auto changed=std::make_shared<R::CameraRecording>(*f.recording);
            auto& barrier=changed->barriers.front();
            auto& image=*barrier.images.front().resource;
            if(scenario!=5) {
                image.image=handle<VkImage>(100);
                barrier.images.front().declaration.image=image.image;
            }
            if(scenario==2) image.memory_offset=f.image.memory_size; // disjoint interval
            if(scenario==5) barrier.flags=VK_DEPENDENCY_BY_REGION_BIT;
            auto event=f.submission.execution_order[2];event.recording=changed;event.ordinal=1;
            foreign.execution_order={event};
        }
        const auto between=journal.submitted(foreign);
        require(between.valid==(scenario!=3),"observe intervening original foreign recording or revoke the journal");
        auto read=f.submission;
        read.legacy_sync=scenario!=6;
        read.sequence=3;
        read.execution_order.erase(read.execution_order.begin(),read.execution_order.begin()+2);
        for(size_t n{};n<read.execution_order.size();++n) read.execution_order[n].ordinal=n+1;
        if(scenario==4) read.queue=foreign.queue;
        const auto report=journal.submitted(read);
        require(report.reads.size()==size_t(scenario==0 || scenario==2),
            "retain same-queue versions across complete disjoint work, not aliases, queue jumps, or coverage loss");
        if(!report.reads.empty()) require(report.reads.front().source.version==stored.writes.front().version &&
            report.reads.front().source.operation==stored.writes.front().operation,
            "no substitute version or invented semaphore provenance");
    }
    for(unsigned scenario{};scenario<8;++scenario) {
        Fixture f;
        using Kind=R::Submission::Execution::Kind;
        using Boundary=R::RenderPassBoundary::Kind;
        constexpr auto both=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        constexpr VkFormat formats[]{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
            VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
        f.pass->single_subpass=true;
        const auto pattern=f.pass->attachments.front();
        f.pass->attachments.clear();
        for(uint32_t n{};n<6;++n) {
            auto a=pattern;a.index=n;a.color_slot=n;
            a.image.image=handle<VkImage>(100+n);a.image.allocation=handle<VkDeviceMemory>(110+n);
            a.image.format=a.image.storage_format=a.description.format=formats[n];
            if(n==4) a.image.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
            if(n==5) {
                a.roles=R::DepthStencil;a.image.subresource.aspectMask=both;
                a.layout=a.description.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
                a.description.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
                a.description.stencilStoreOp=scenario==2 ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
            }
            if(scenario==1 && n==4) a.description.storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
            f.pass->attachments.push_back(a);
        }
        const auto prior=f.submission.execution_order.front();
        auto initial=f.submission;initial.legacy_sync=true;initial.execution_order.resize(2);
        if(scenario==7) {
            auto image=f.pass->attachments[4].image;
            R::ImageMutation upload;
            upload.kind=R::ImageMutation::Kind::BufferUpload;upload.order=3;upload.resources_complete=true;
            upload.destination=image.image;upload.layout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            upload.source=R::BufferSlice{handle<VkBuffer>(290),handle<VkDeviceMemory>(291),1,1,0,4096,0};
            upload.regions={{0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},image.extent}};
            upload.images={image};f.recording->image_mutations={upload};
            initial.execution_order.push_back({3,0,prior.command,f.recording,3,Kind::ImageMutation,0});
        }
        PrivateCameraImageDependencies resolver;
        require(resolver.submitted(initial,true).valid,"initial MRT stores");
        auto away=initial;away.execution_order.clear();away.sequence=2;away.queue=handle<VkQueue>(45);
        require(resolver.submitted(away).valid,"complete unrelated compute batch");
        auto consume=f.submission;consume.sequence=3;consume.legacy_sync=true;
        auto target=std::make_shared<R::RenderPassScope>(*f.pass);
        for(auto& a:target->attachments) {
            a.description.initialLayout=a.layout;
            a.description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            a.description.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
            if(a.roles==R::DepthStencil) a.description.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            if(a.roles==R::DepthStencil) a.description.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
        }
        if(scenario==3) {
            target->attachments[4].image.allocation=target->attachments[0].image.allocation;
        }
        if(scenario==4) target->attachments[5].description.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        auto recording=std::make_shared<R::CameraRecording>();
        recording->generation=9;
        recording->render_passes={{2,Boundary::Begin,{},target,{}},{3,Boundary::End,target,{},{}}};
        auto barrier=f.recording->barriers.front();
        barrier.order=1;barrier.images.clear();
        barrier.source_stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        barrier.destination_stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        memory.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        if(scenario==6) memory.dstAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        barrier.memory.push_back(memory);
        if(scenario==5) {
            auto depth=target->attachments[5].image;depth.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
            VkImageMemoryBarrier only_depth{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            only_depth.srcQueueFamilyIndex=only_depth.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            only_depth.image=depth.image;only_depth.subresourceRange=depth.subresource;
            only_depth.oldLayout=only_depth.newLayout=VK_IMAGE_LAYOUT_GENERAL;
            only_depth.srcAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            only_depth.dstAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            barrier.images.push_back({only_depth,depth});
        }
        recording->barriers={barrier};
        consume.execution_order={{1,0,prior.command,recording,1,Kind::Barrier,0},
            {2,0,prior.command,recording,2,Kind::RenderPass,0},{3,0,prior.command,recording,3,Kind::RenderPass,1}};
        const auto r=resolver.submitted(consume,true);
        require(r.valid && r.world_loads.size()==size_t(scenario!=3 && scenario!=4),
            "only the exact unaliased six-attachment LOAD scope is inventoried");
        if(r.world_loads.empty()) {require(r.scene_zone.empty(),"wrong MRT cannot report a zone");continue;}
        const auto& loads=r.world_loads.front();
        require(loads.begin.event==2 && loads.end.event==3,"matching begin and end coordinates");
        require(r.scene_zone.size()==1,"trace only the scene-zone slot, not the other R8 attachment");
        const auto& zone=r.scene_zone.front();
        require(zone.operation==loads.begin && zone.stored && zone.stored->operation==loads.end &&
            zone.image.image==target->attachments[4].image.image &&
            zone.prior.has_value()==(scenario!=1 && scenario!=7) &&
            zone.visible.has_value()==(scenario!=1 && scenario!=6 && scenario!=7),
            "trace distinguishes a visibility gap from a missing or invalidated prior STORE");
        if(zone.prior) require(zone.prior->operation.submit==1,"later STORE cannot masquerade as the predecessor");
        if(scenario==7) require(zone.invalidated.submit==1 && zone.invalidated.event==3 &&
            zone.invalidation_kind==Kind::ImageMutation,"opaque upload revokes the earlier STORE");
        for(uint32_t n{};n<6;++n) {
            const auto& a=loads.attachments[n];
            const auto expected=n==5 ? ((scenario==2 || scenario==5) ? VK_IMAGE_ASPECT_DEPTH_BIT : both)
                : (scenario==6 || ((scenario==1 || scenario==7) && n==4) ? 0u : VK_IMAGE_ASPECT_COLOR_BIT);
            require(a.index==n && a.store && a.visible==expected && bool(a.load)==bool(expected),
                "a missing color root or stencil dependency cannot borrow another plane's evidence");
            if(a.load) require(a.load->operation==loads.begin && a.load->source.operation.submit==1 &&
                a.store->operation==loads.end,"original LOAD and replacement STORE retain distinct versions");
        }
    }
    for(unsigned scenario{};scenario<7;++scenario) {
        using D=PrivateCameraImageDependencies;
        using Site=D::Report::SceneZoneAccess::Site;
        using K=R::Submission::Execution::Kind;
        using B=R::RenderPassBoundary::Kind;
        constexpr auto color=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        Fixture f;
        auto zone=f.image;
        zone.format=zone.storage_format=VK_FORMAT_R8_UNORM;
        zone.view=handle<VkImageView>(711);zone.view_generation=4;
        zone.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        constexpr std::array main_formats{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
            VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
        constexpr std::array before_formats{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
            VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
        constexpr std::array after_formats{VK_FORMAT_R16G16_SFLOAT,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
        const auto pass=[&](std::span<const VkFormat> formats,uint32_t slot,uint64_t base) {
            auto result=std::make_shared<R::RenderPassScope>(*f.pass);
            result->single_subpass=true;result->attachments.clear();
            for(uint32_t n{};n<formats.size();++n) {
                auto a=f.pass->attachments.front();
                a.index=n;a.color_slot=n;
                a.image.image=handle<VkImage>(base+n);a.image.allocation=handle<VkDeviceMemory>(base+n+10);
                a.image.view=handle<VkImageView>(base+n+30);a.image.view_generation=4;
                if(n==slot) a.image=zone;
                a.image.format=a.image.storage_format=a.description.format=formats[n];
                a.description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
                a.description.initialLayout=a.description.finalLayout=a.layout;
                if(n+1==formats.size()) {
                    a.roles=R::DepthStencil;
                    a.image.subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
                    a.description.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
                    a.description.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;
                    a.layout=a.description.initialLayout=a.description.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
                }
                result->attachments.push_back(a);
            }
            return result;
        };
        auto main=pass(main_formats,4,100),before=pass(before_formats,5,200),after=pass(after_formats,1,300);
        if(scenario==1) before->attachments[5].image.image_generation++;
        if(scenario==2) before->attachments[4].image.allocation=zone.allocation;
        if(scenario==3) after->attachments[1].description.storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if(scenario==4) after->attachments[1].image.allocation_generation++;
        if(scenario==5) before->attachments[4].color_slot=5;
        if(scenario==6) before->attachments[5].description.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        if(scenario==0) {
            camera_gpu_test::reset_images();
            camera_gpu_test::fake.next=8000;
            PrivateCameraGpuBatch batch(camera_gpu_test::image_dispatch());
            PrivateCameraSharedImage private_zone;
            require(batch.scene_zone_image({64,64},private_zone)==VK_SUCCESS,"exact private zone format");
            for(const auto& [scope,slot]:std::array{std::pair{main,4u},std::pair{before,5u},std::pair{after,1u}}) {
                std::vector<VkImageView> views;
                for(const auto& a:scope->attachments) views.push_back(a.image.view);
                VkFramebufferCreateInfo original{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                original.renderPass=scope->render_pass;original.width=original.height=64;
                original.layers=1;original.attachmentCount=uint32_t(views.size());original.pAttachments=views.data();
                const auto recipe=D::scene_zone_framebuffer(*scope,original,zone,private_zone);
                require(recipe && recipe->zone_index==slot && recipe->original==scope->framebuffer,
                    "all three scopes have their exact replacement slot");
                const auto clone=recipe->create_info();
                require(clone.attachmentCount==views.size() && clone.renderPass==scope->render_pass,
                    "framebuffer retains native declaration shape");
                for(size_t n=0;n<views.size();++n)
                    require(clone.pAttachments[n]==(n==slot ? private_zone.view() : views[n]),
                        "keep every other native view, especially the other R8 target");
                auto different=zone;++different.allocation_generation;
                require(!D::scene_zone_framebuffer(*scope,original,different,private_zone),"reused allocation cannot seed route");
                auto stale=original;stale.width--;
                require(!D::scene_zone_framebuffer(*scope,stale,zone,private_zone),"resize invalidates route");
                auto foreign_view=views[slot];views[slot]=handle<VkImageView>(4000);
                require(!D::scene_zone_framebuffer(*scope,original,zone,private_zone),"framebuffer declaration must agree");
                views[slot]=foreign_view;
                VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
                inheritance.renderPass=scope->render_pass;inheritance.framebuffer=scope->framebuffer;
                const auto replacement=handle<VkFramebuffer>(2000);
                const auto remapped=recipe->inheritance(inheritance,replacement);
                require(remapped && remapped->framebuffer==replacement && inheritance.framebuffer==scope->framebuffer,
                    "exact explicit framebuffer must also be replaced for new secondary");
                inheritance.framebuffer=VK_NULL_HANDLE;
                const auto general=recipe->inheritance(inheritance,replacement);
                require(general && !general->framebuffer,"generic inheritance stays generic");
                inheritance.framebuffer=handle<VkFramebuffer>(1999);
                require(!recipe->inheritance(inheritance,replacement),"foreign secondary framebuffer rejected");
            }
            auto shader=f.recording->calls.front();
            auto lists=std::make_shared<R::ImageAccessList>();
            auto sample=shader.images->front();
            sample.image=zone;sample.image.view=handle<VkImageView>(715);sample.image.view_generation=5;
            sample.image.components={VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_G,
                VK_COMPONENT_SWIZZLE_B,VK_COMPONENT_SWIZZLE_A};
            sample.set=0;sample.binding=9;sample.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            sample.descriptor_set=handle<VkDescriptorSet>(64);sample.binding_generation=5;
            sample.sampler=handle<VkSampler>(77);sample.sampler_generation=5;
            lists->push_back(sample);shader.images=lists;
            shader.scene_zone_reflection=true;shader.pipeline=handle<VkPipeline>(97);shader.pipeline_generation=3;
            const auto binding=D::scene_zone_sample(shader,zone,private_zone);
            require(binding && binding->binding==9 && binding->image.same_allocation(private_zone) &&
                binding->sampler==sample.sampler && binding->layout==sample.layout,"reflection uses same private image as framebuffer");
            lists->front().update_after_bind=true;
            require(!D::scene_zone_sample(shader,zone,private_zone),"mutable sample rejected");
            lists->front()=sample;lists->front().image.image_generation++;
            require(!D::scene_zone_sample(shader,zone,private_zone),"same handle different image generation rejected");
            lists->front()=sample;lists->front().image.components.r=VK_COMPONENT_SWIZZLE_ZERO;
            require(!D::scene_zone_sample(shader,zone,private_zone),"different red mapping is not the captured fetch");
            lists->front()=sample;lists->push_back(sample);
            require(!D::scene_zone_sample(shader,zone,private_zone),"ambiguous binding rejected");
            lists->pop_back();shader.scene_zone_reflection=false;
            require(!D::scene_zone_sample(shader,zone,private_zone),"similar unpinned shader stays untouched");
        }
        const auto cmd=handle<VkCommandBuffer>(21);
        auto submit=f.submission;
        submit.legacy_sync=true;
        const auto draw=f.recording->calls.front();
        const auto barrier=f.recording->barriers.front();
        const auto begin_submit=[&](uint64_t sequence) {
            submit.sequence=sequence;submit.execution_order.clear();
            auto recording=std::make_shared<R::CameraRecording>();
            recording->generation=sequence+100;
            submit.batches[0].commands={{cmd,recording}};
            return recording;
        };
        const auto track=[&](const std::shared_ptr<R::CameraRecording>& rec,K kind,size_t index) {
            const auto n=submit.execution_order.size()+1;
            submit.execution_order.push_back({n,0,cmd,rec,n,kind,index});
        };
        const auto set_pass=[&](const std::shared_ptr<R::CameraRecording>& rec,const auto& scope) {
            track(rec,K::RenderPass,rec->render_passes.size());
            rec->render_passes.push_back({submit.execution_order.size(),B::Begin,{},scope,{}});
            track(rec,K::RenderPass,rec->render_passes.size());
            rec->render_passes.push_back({submit.execution_order.size(),B::End,scope,{},{}});
        };
        const auto sync=[&](const std::shared_ptr<R::CameraRecording>& rec,VkImageLayout old,VkImageLayout next,
            VkAccessFlags src,VkAccessFlags dst) {
            track(rec,K::Barrier,rec->barriers.size());
            auto b=barrier;b.order=submit.execution_order.size();
            b.source_stages=old==sampled ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            b.destination_stages=next==sampled ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            auto& m=b.images.front();m.resource=zone;m.declaration.image=zone.image;
            m.declaration.oldLayout=old;m.declaration.newLayout=next;
            m.declaration.srcAccessMask=src;m.declaration.dstAccessMask=dst;
            rec->barriers.push_back(std::move(b));
        };
        D resolver;
        auto rec=begin_submit(1);
        set_pass(rec,main);
        const auto root=resolver.submitted(submit,true);
        require(root.valid && root.scene_zone.size()==1 && root.scene_zone[0].stored &&
            !root.scene_zone[0].visible,"first captured STORE is not proof of initialized contents");
        rec=begin_submit(2);
        sync(rec,color,color,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
        set_pass(rec,before);
        const auto pre=resolver.submitted(submit,true);
        const bool pre_valid=scenario==0 || scenario==3 || scenario==4;
        require(pre.valid && pre.scene_zone.size()==size_t(pre_valid),
            "only the matching nonaliased seven-attachment scope on the known zone generation is recorded");
        if(pre_valid) require(pre.scene_zone[0].site==Site::BeforeReflectionLoad && pre.scene_zone[0].visible &&
            pre.scene_zone[0].visible->source.version==root.scene_zone[0].stored->version &&
            pre.scene_zone[0].stored->version!=root.scene_zone[0].stored->version,"the additional STORE has its own version");
        if(!pre_valid) continue;

        rec=begin_submit(3);
        sync(rec,color,sampled,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
        auto call=draw;call.order=2;call.scene_zone_reflection=true;
        call.render_scope=f.pass;
        auto sampled_images=std::make_shared<R::ImageAccessList>(*call.images);
        auto& input=sampled_images->front();input.image=zone;input.image.view=handle<VkImageView>(55);
        input.set=0;input.binding=9;input.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;call.images=sampled_images;
        track(rec,K::Shader,0);rec->calls={call};
        const auto reflection=resolver.submitted(submit,true);
        require(reflection.valid && reflection.scene_zone.size()==1 && reflection.scene_zone[0].site==Site::ReflectionFetch &&
            reflection.scene_zone[0].visible && reflection.scene_zone[0].visible->source.version==pre.scene_zone[0].stored->version,
            "B9 reads the intermediate STORE through a separate view of the same image");
        rec=begin_submit(4);
        sync(rec,sampled,color,VK_ACCESS_SHADER_READ_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
        set_pass(rec,after);
        const auto late=resolver.submitted(submit,true);
        require(late.valid && late.scene_zone.size()==size_t(scenario==0),"late write must preserve the exact tracked zone lifetime");
        if(scenario!=0) continue;
        require(late.scene_zone[0].site==Site::AfterReflectionLoad && late.scene_zone[0].stored &&
            !late.scene_zone[0].visible,"the late LOAD does not inherit visibility from a shader-read-only source mask");
        rec=begin_submit(5);
        sync(rec,color,color,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
        set_pass(rec,main);
        const auto next=resolver.submitted(submit,true);
        require(next.valid && next.scene_zone.size()==1 && next.scene_zone[0].visible &&
            next.scene_zone[0].visible->source.version==late.scene_zone[0].stored->version,
            "next world pass loads the late writer, not the previous main or reflection scope");
    }
    for(unsigned scenario{};scenario<6;++scenario) {
        Fixture f;
        auto image=f.image;image.format=image.storage_format=VK_FORMAT_R8_UNORM;
        image.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        f.pass->attachments.front().image=image;
        f.recording->barriers.front().images.front().resource=image;
        auto list=std::make_shared<R::ImageAccessList>(*f.recording->calls.front().images);
        auto& i=list->front();i.image=image;i.set=0;i.binding=scenario==2 ? 8 : 9;
        i.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;i.update_after_bind=scenario==4;
        if(scenario==5) ++i.image.image_generation;
        auto& draw=f.recording->calls.front();draw.images=list;draw.scene_zone_reflection=scenario!=3;
        auto scope=std::make_shared<R::RenderPassScope>(*f.pass);scope->attachments.clear();
        draw.render_scope=scope;
        PrivateCameraImageDependencies resolver;
        const auto report=resolver.submitted(f.submission,scenario!=1);
        const bool seen=scenario==0 || scenario==4 || scenario==5;
        require(report.valid && report.scene_zone.size()==size_t(seen),"only a traced exact reflection and binding is reported");
        if(seen) require(report.scene_zone.front().visible.has_value()==(scenario==0),
            "a mutable descriptor or recycled image cannot inherit the visibility receipt");
    }
    for(unsigned scenario{};scenario<10;++scenario) {
        Fixture f;auto images=std::make_shared<R::ImageAccessList>(*f.recording->calls[0].images);
        auto& image=images->front();auto& call=f.recording->calls[0];call.images=images;
        if(scenario==0) call.buffer_bindings_complete=false;
        if(scenario==1) image.type=VK_DESCRIPTOR_TYPE_MAX_ENUM;
        if(scenario==2 || scenario==3 || scenario==4) image.type=VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        if(scenario==3 || scenario==4) f.recording->barriers[0].images[0].declaration.dstAccessMask=VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
        if(scenario==4) image.stages=VK_SHADER_STAGE_VERTEX_BIT;
        if(scenario==5) {image.type=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;image.read_only=false;image.update_after_bind=true;}
        if(scenario==6 || scenario==7) {
            R::ShaderBufferAccess write;write.allocation=f.image.allocation;write.allocation_generation=f.image.allocation_generation;
            write.range=f.image.memory_size;write.update_after_bind=scenario==7;call.buffers.push_back(write);
        }
        if(scenario==8 || scenario==9) {
            // The actual outgoing subpass dependency covers the STORE itself;
            // an unrelated earlier dependency does not.
            f.pass->attachments[0].description.finalLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            f.pass->dependencies.push_back({0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT,0});
            if(scenario==9) f.pass->dependencies[0].srcSubpass=VK_SUBPASS_EXTERNAL;
            f.submission.execution_order.erase(f.submission.execution_order.begin()+2);
            f.submission.execution_order.back().ordinal=3;
        }
        PrivateCameraImageDependencies resolver;auto report=resolver.submitted(f.submission);
        if(scenario==3 || scenario==8) require(report.valid && report.reads.size()==1,"descriptor-specific access and actual external STORE dependency");
        if(scenario==2 || scenario==9) require(report.valid && report.reads.empty(),"unrelated access class/dependency gives no read");
        if(scenario==0 || scenario==1 || scenario==4 || scenario==5 || scenario==7) require(!report.valid && report.reads.empty(),"incomplete or mutable writes must reject every partial proof");
        if(scenario==6) {
            require(report.valid && report.unknown.back().operation.event==4,"aliased buffer write keeps original operation coordinates");
            f.submission.sequence=2;f.submission.execution_order.erase(f.submission.execution_order.begin(),f.submission.execution_order.begin()+3);
            f.submission.execution_order[0].ordinal=1;
            require(resolver.submitted(f.submission).reads.empty(),"buffer allocation write erases earlier image visibility");
        }
    }
    for(unsigned scenario{};scenario<5;++scenario) {
        Fixture f;PrivateCameraImageDependencies resolver;
        f.image.allocation={};f.image.allocation_generation=0;f.image.memory_size=0;
        f.image.swapchain=handle<VkSwapchainKHR>(100);f.image.swapchain_generation=20;f.image.swapchain_index=2;
        f.pass->attachments[0].image=f.image;f.recording->barriers[0].images[0].resource=f.image;
        auto images=std::make_shared<R::ImageAccessList>(*f.recording->calls[0].images);images->front().image=f.image;f.recording->calls[0].images=images;
        f.submission.acquisitions_complete=true;f.submission.acquisitions={{f.image.swapchain,23,100,f.image.image,2}};
        auto first=f.submission;first.execution_order.resize(3);
        require(resolver.submitted(first).valid,"WSI store/barrier in first original submit");
        f.submission.sequence=2;f.submission.execution_order.erase(f.submission.execution_order.begin(),f.submission.execution_order.begin()+3);
        f.submission.execution_order[0].ordinal=1;
        if(scenario==1) ++f.submission.acquisitions[0].sequence;
        if(scenario==2) ++f.submission.acquisitions[0].generation;
        if(scenario==3) f.submission.acquisitions.clear();
        if(scenario==4) f.submission.acquisitions_complete=false;
        const auto result=resolver.submitted(f.submission);
        require(result.valid && (scenario==0 ? result.reads.size()==1 : result.reads.empty()),"WSI dependency cannot cross a new or unknown acquire ticket");
        if(scenario) require(!result.unknown.empty() && !result.unknown[0].operation.event,"reacquire invalidation occurs before submitted commands");
    }
    for(unsigned scenario{};scenario<7;++scenario) {
        Fixture f;PrivateCameraImageDependencies resolver;
        auto first=f.submission;first.execution_order.resize(3);
        require(resolver.submitted(first).valid,"prior visible image");
        if(scenario>=5) {
            ++f.image.image_generation;
            f.image.memory_offset=4*f.image.memory_size;
            f.pass->attachments[0].image=f.image;
            f.recording->barriers[0].images[0].resource=f.image;
            auto images=std::make_shared<R::ImageAccessList>(*f.recording->calls[0].images);
            images->front().image=f.image;f.recording->calls[0].images=images;
            first.sequence=2;
            require(resolver.submitted(first).valid,"same heap can reuse the image handle at a different offset");
        }
        R::BufferSlice slice; slice.buffer=handle<VkBuffer>(77);slice.buffer_generation=9;
        slice.allocation=f.image.allocation;slice.allocation_generation=f.image.allocation_generation;
        slice.size=16;slice.memory_offset=scenario==1 ? f.image.memory_size : 0;
        if(scenario==4 || scenario==6) slice.memory_offset=f.image.memory_offset+f.image.memory_size-1;
        f.recording->buffer_writes.push_back({5,slice});
        f.recording->calls[0].order=6;
        f.submission.sequence=scenario>=5 ? 3 : 2;f.submission.execution_order={
            {1,0,handle<VkCommandBuffer>(21),f.recording,5,R::Submission::Execution::Kind::BufferWrite,0},
            {2,0,handle<VkCommandBuffer>(21),f.recording,6,R::Submission::Execution::Kind::Shader,0}};
        if(scenario==2) f.recording->buffer_writes[0].resource.reset();
        if(scenario==3) f.recording->buffer_writes[0].order=9;
        const auto report=resolver.submitted(f.submission);
        require(report.valid==(scenario!=2 && scenario!=3),"exact buffer write metadata required");
        require(scenario==1 || scenario==5 ? report.reads.size()==1 : report.reads.empty(),
            "copy/query/fill/update invalidate the exact live range, including a one-byte overlap after reuse");
        if(scenario==0) require(report.unknown.back().operation.event==5,"buffer mutation has actual submitted coordinates");
    }
    for(unsigned scenario{};scenario<10;++scenario) {
        Fixture f;PrivateCameraImageDependencies resolver;
        auto first=f.submission;first.execution_order.resize(3);
        require(resolver.submitted(first).valid,"prior scene dependency before explicit mutation");
        R::ImageMutation mutation;mutation.order=5;mutation.resources_complete=scenario!=5;
        mutation.kind=scenario==1 ? R::ImageMutation::Kind::BufferUpload : R::ImageMutation::Kind::ClearColor;
        mutation.images={f.image};mutation.ranges={f.image.subresource};
        mutation.source=R::BufferSlice{handle<VkBuffer>(78),handle<VkDeviceMemory>(79),2,3,0,16384,0};
        VkBufferImageCopy region{};region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.imageExtent={4,4,1};
        mutation.regions={region};
        if(scenario==2 || scenario==3 || scenario==6) {
            mutation.kind=R::ImageMutation::Kind::Attachments;
            mutation.attachments={{VK_IMAGE_ASPECT_COLOR_BIT,0,{}}};mutation.rectangles={{{{1,1},{3,3}},0,1}};
            if(scenario==2) mutation.render_scope=f.pass;
        }
        if(scenario==4) {mutation.images[0].image=handle<VkImage>(99);mutation.images[0].allocation=handle<VkDeviceMemory>(100);}
        if(scenario==7) {
            mutation.kind=R::ImageMutation::Kind::ClearDepthStencil;
            mutation.images[0].image=handle<VkImage>(99);mutation.images[0].format=VK_FORMAT_D32_SFLOAT;
            mutation.images[0].subresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
            mutation.ranges[0]=mutation.images[0].subresource; // Aliased allocation is also invalidated.
        }
        if(scenario==8) mutation.ranges.clear();
        if(scenario==9) mutation.order=8;
        f.recording->image_mutations.push_back(mutation);f.recording->calls[0].order=6;
        f.submission.sequence=2;f.submission.execution_order={
            {1,0,handle<VkCommandBuffer>(21),f.recording,5,R::Submission::Execution::Kind::ImageMutation,0},
            {2,0,handle<VkCommandBuffer>(21),f.recording,6,R::Submission::Execution::Kind::Shader,0}};
        if(scenario==3) f.submission.execution_order[0].inherited_scope=f.pass;
        const auto report=resolver.submitted(f.submission);
        require(report.valid==(scenario<5 || scenario==7),"mutation resources, coordinates and inherited scope must be complete");
        require(scenario==4 ? report.reads.size()==1 : report.reads.empty(),"clear/upload cannot preserve prior visible scene label");
        require(report.writes.empty(),"explicit overwrite is never promoted to camera output");
        if(scenario<4 || scenario==7) require(!report.unknown.empty() && report.unknown.back().operation.event==5,
            "mutation invalidation retains submitted operation, including partial clears");
    }
    for(unsigned scenario{};scenario<9;++scenario) {
        Fixture f;
        const auto storage=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
        // A stored image version accessed through two compatible views. This
        // fixture proves identity/visibility, not a full TAA dispatch's coverage.
        f.pass->attachments[0].image.storage_format=storage;
        f.pass->attachments[0].image.format=VK_FORMAT_R32_UINT;
        f.recording->barriers[0].images[0].resource->storage_format=storage;
        f.recording->barriers[0].images[0].resource->format=storage;
        auto images=std::make_shared<R::ImageAccessList>(*f.recording->calls[0].images);
        auto& sampled=images->front().image;
        sampled.storage_format=storage;sampled.format=storage;
        sampled.view=handle<VkImageView>(301);sampled.view_generation=302;
        f.recording->calls[0].images=images;
        if(scenario==1) sampled.storage_format=VK_FORMAT_R16_SFLOAT;
        if(scenario==2) ++sampled.image_generation;
        if(scenario==3) ++sampled.allocation_generation;
        if(scenario==4) ++sampled.memory_offset;
        if(scenario==5) sampled.subresource.baseArrayLayer=1;
        if(scenario==6) sampled.storage_format=VK_FORMAT_UNDEFINED;
        if(scenario==7) f.recording->barriers[0].images[0].declaration.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        if(scenario==8) f.recording->barriers[0].images[0].declaration.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        PrivateCameraImageDependencies resolver;
        const auto report=resolver.submitted(f.submission);
        require(scenario==0 ? report.valid && report.reads.size()==1 : report.reads.empty(),
            "compatible view format is not a resource change; generation, allocation, subresource and barriers still matter");
        if(scenario==0) {
            const auto& read=report.reads.front();
            require(read.source.image.format==VK_FORMAT_R32_UINT && read.accessed_image.format==storage &&
                read.source.image.storage_format==storage && read.accessed_image.storage_format==storage &&
                read.accessed_image.view==sampled.view && read.accessed_image.view_generation==sampled.view_generation,
                "writer encoding and reader view are separately retained, not silently reinterpreted as equivalent colors");
        }
    }
    using Color=QuanticSceneColorShader;
    for(unsigned scenario{};scenario<6;++scenario) {
        Fixture f;auto& cb=*f.recording;
        auto packed=f.image;
        packed.storage_format=packed.format=VK_FORMAT_R32_UINT;
        auto motion=packed;motion.image=handle<VkImage>(30);motion.allocation=handle<VkDeviceMemory>(31);
        motion.storage_format=motion.format=VK_FORMAT_R16G16B16A16_SFLOAT;
        auto dof=motion;dof.image=handle<VkImage>(32);dof.allocation=handle<VkDeviceMemory>(33);
        auto sampler=packed;sampler.format=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
        sampler.subresource.levelCount=11;sampler.subresource.baseMipLevel=scenario==2 ? 1 : 0;
        const auto storage=[](auto image, uint32_t binding) {
            return R::ShaderImageAccess{image,VK_IMAGE_LAYOUT_GENERAL,1,0,binding,0,false,false,
                VK_SHADER_STAGE_COMPUTE_BIT,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        };
        const auto sampled=[](auto image, uint32_t binding) {
            return R::ShaderImageAccess{image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,1,0,binding,0,true,false,
                VK_SHADER_STAGE_COMPUTE_BIT,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
        };
        const auto call=[](uint64_t order,std::initializer_list<R::ShaderImageAccess> images,Color color) {
            R::RecordedCameraCommand c;
            c.order=order;c.kind=R::ShaderCommand::Dispatch;c.potential_work=c.access_reflected=c.image_bindings_complete=
                c.buffer_bindings_complete=true;
            c.images=std::make_shared<R::ImageAccessList>(images);
            if(color!=Color::Unknown) c.scene_color=R::RecordedCameraCommand::SceneColorPublication{color};
            return c;
        };
        const auto barrier=[](uint64_t order,std::initializer_list<R::ImageSlice> images,bool initial) {
            R::BarrierCommand b;b.order=order;b.declarations_complete=true;
            b.source_stages=initial ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            b.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            for(const auto& image:images) {
                VkImageMemoryBarrier d{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                d.image=image.image;d.subresourceRange=image.subresource;
                d.srcQueueFamilyIndex=d.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                d.oldLayout=initial ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
                d.newLayout=initial ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                d.srcAccessMask=initial ? 0 : VK_ACCESS_SHADER_WRITE_BIT;
                d.dstAccessMask=initial ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
                b.images.push_back({d,image});
            }
            return b;
        };
        auto packed_range=packed;packed_range.subresource.levelCount=11;
        cb.barriers={barrier(1,{packed_range,motion,dof},true),barrier(3,{packed_range},false),barrier(5,{motion},false)};
        if(scenario==3) cb.barriers[1].images.front().declaration.srcAccessMask=0;
        if(scenario==5) cb.barriers[1].images.front().declaration.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        cb.calls={call(2,{storage(packed,scenario==1 ? 17u : 16u)},Color::Unknown),
            call(4,{sampled(sampler,0),storage(motion,16)},Color::MotionBlurFinish),
            call(6,{sampled(motion,scenario==4 ? 0u : 2u),storage(dof,16)},Color::DepthOfFieldFinish)};
        cb.calls[0].temporal_program=QuanticTemporalShader::CurrentOnlyReset;
        cb.calls[0].temporal_redirection.emplace().full_reset_outputs=true;
        cb.calls[0].temporal_redirection->transaction=51;
        using K=R::Submission::Execution::Kind;
        f.submission.execution_order.clear();
        for(uint64_t n{};n<6;++n)
            f.submission.execution_order.push_back({n+1,0,handle<VkCommandBuffer>(21),f.recording,n+1,
                n%2==0 ? K::Barrier : K::Shader,size_t(n/2)});
        PrivateCameraImageDependencies resolver;const auto report=resolver.submitted(f.submission);
        require(report.valid,"both post-temporal passes have known dispatch footprints");
        const auto mb=std::count_if(report.scene_color.begin(),report.scene_color.end(),
            [](const auto& e){return e.program==Color::MotionBlurFinish;});
        const auto df=std::count_if(report.scene_color.begin(),report.scene_color.end(),
            [](const auto& e){return e.program==Color::DepthOfFieldFinish;});
        require(mb==(scenario==0 || scenario==4) && df==(scenario!=4),
            "typed packed b0 and HDR b2 each require the exact barrier, format and operand");
        if(scenario==0) {
            const auto& edge=report.scene_color.front();
            require(edge.input.source.encoding==PrivateCameraImageDependencies::Encoding::PackedRgb9e5 &&
                edge.input.accessed_image.subresource.levelCount==1 && edge.input.source.operation.event==2 &&
                edge.input.source.reset_binding==16 && edge.input.source.reset_transaction==51 &&
                report.scene_color.back().input.source.version==edge.output.version,
                "mip-0 packed reset color reaches DOF through the exact motion write");
        }
    }
    {
        std::array<std::byte,144> constants{};
        const std::array<int32_t,4> full_hd{0,0,1920,1080};
        std::memcpy(constants.data()+32,full_hd.data(),sizeof(full_hd));
        require(quantic_full_scene_color_dispatch(Color::ViewportGrade,constants,1920,1080,{241,136,1}),
            "captured grade dispatch has one inactive group per aligned axis");
        require(!quantic_full_scene_color_dispatch(Color::ViewportGrade,constants,1920,1080,{242,136,1}) &&
            !quantic_full_scene_color_dispatch(Color::ViewportGrade,constants,1920,1080,{241,136,2}),
            "grade does not admit arbitrary overdispatch or another Z invocation");
    }
    for(auto program:{Color::BloomComposite,Color::ViewportGrade}) {
        for(unsigned scenario{};scenario<8;++scenario) {
            std::array<std::byte,144> bytes{};
            std::array<int32_t,4> rect{0,0,65,64};
            if(scenario==1) rect[0]=1;
            if(scenario==2) rect[2]=64;
            std::memcpy(bytes.data()+32,rect.data(),sizeof(rect));
            if(program==Color::BloomComposite) {
                const float floor=scenario==3 ? 0.f : scenario==7 ? -1.f : 0.1f;
                std::memcpy(bytes.data()+48,&floor,sizeof(floor));
            } else {
                const int32_t mode=scenario==3 ? 1 : scenario==7 ? 3 : 0;
                std::memcpy(bytes.data()+48,&mode,sizeof(mode));
            }
            auto block=std::span<const std::byte>(bytes);
            if(scenario==4) block=block.first(63);
            auto kind=scenario==6 ? Color::Unknown : program;
            require(quantic_full_scene_color_dispatch(kind,block,65,64,{scenario==5 ? 8u : 9u,8,1})==(scenario==0),
                "full dispatch requires pinned constants, non-replacing mode and exact rounded groups");
        }
    }
    for(unsigned scenario{};scenario<7;++scenario) {
        Fixture f;
        auto& barrier=f.recording->barriers[0];
        auto& call=f.recording->calls[0];
        auto& d=barrier.images[0];
        d.resource->format=d.resource->storage_format=VK_FORMAT_R16G16B16A16_SFLOAT;
        f.pass->attachments[0].image=*d.resource;
        barrier.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        auto out=d;
        out.resource->image=out.declaration.image=handle<VkImage>(50);
        out.resource->allocation=handle<VkDeviceMemory>(51);
        out.declaration.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        out.declaration.newLayout=VK_IMAGE_LAYOUT_GENERAL;
        out.declaration.srcAccessMask=0;
        out.declaration.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        if(scenario!=3) barrier.images.push_back(out);
        call.kind=scenario==6 ? R::ShaderCommand::DispatchIndirect : R::ShaderCommand::Dispatch;
        auto images=std::make_shared<R::ImageAccessList>(*call.images);
        auto& in=images->front();
        in.image=f.pass->attachments[0].image;
        in.set=0;in.binding=scenario==4 ? 1 : 0;
        in.stages=VK_SHADER_STAGE_COMPUTE_BIT;in.type=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if(scenario==2) in.update_after_bind=true;
        images->push_back({*out.resource,VK_IMAGE_LAYOUT_GENERAL,1,0,16,0,false,false,
            VK_SHADER_STAGE_COMPUTE_BIT,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE});
        call.images=images;
        if(scenario!=1) call.scene_color=R::RecordedCameraCommand::SceneColorPublication{
            scenario==5 ? Color::ViewportGrade : Color::BloomComposite};
        PrivateCameraImageDependencies resolver;
        const auto report=resolver.submitted(f.submission);
        require(report.valid,"a missing color dependency is not a bad submission");
        const bool linked=scenario==0 || scenario==5;
        require(report.scene_color.size()==size_t(linked),
            "known scene-color edges require a direct covered dispatch with synchronized b0 and GENERAL b16");
        if(linked) {
            const auto& edge=report.scene_color[0];
            require(edge.input.source.image.image==f.image.image && edge.output.image.image==out.resource->image &&
                edge.input.operation==edge.output.operation && edge.output.version>edge.input.source.version,
                "color transition retains the exact synchronized input and output versions");
        }
    }
    for(unsigned scenario{};scenario<8;++scenario) {
        Fixture f;
        auto& b=f.recording->barriers[0];
        auto base=f.image;base.format=base.storage_format=VK_FORMAT_R16G16B16A16_SFLOAT;
        auto avg=base;avg.image=handle<VkImage>(301);avg.allocation=handle<VkDeviceMemory>(303);
        avg.view=handle<VkImageView>(305);avg.view_generation=8;
        auto bloom=avg;bloom.image=handle<VkImage>(302);bloom.allocation=handle<VkDeviceMemory>(304);
        bloom.view=handle<VkImageView>(306);
        auto target=bloom;target.image=handle<VkImage>(310);target.allocation=handle<VkDeviceMemory>(311);
        f.pass->attachments[0].image=base;
        for(const auto& image:{avg,bloom}) {
            auto a=f.pass->attachments.front();a.image=image;
            f.pass->attachments.push_back(a);
        }
        b.destination_stages=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        b.images.front().resource=base;
        const auto add_barrier=[&](const auto& image,bool output=false) {
            auto d=b.images.front();d.declaration.image=image.image;d.resource=image;
            if(output) {
                d.declaration.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;d.declaration.newLayout=VK_IMAGE_LAYOUT_GENERAL;
                d.declaration.srcAccessMask=0;d.declaration.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
            }
            b.images.push_back(d);
        };
        add_barrier(avg);
        if(scenario!=1) add_barrier(bloom);
        add_barrier(target,true);
        const auto sampler=[&](const auto& image,uint32_t binding) {
            R::ShaderImageAccess access{image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,9,0,binding,0,true,false,
                VK_SHADER_STAGE_COMPUTE_BIT,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
            access.descriptor_set=handle<VkDescriptorSet>(9);access.binding_generation=7;
            return access;
        };
        auto images=std::make_shared<R::ImageAccessList>(R::ImageAccessList{
            sampler(base,0),sampler(avg,1),sampler(bloom,2),
            {target,VK_IMAGE_LAYOUT_GENERAL,9,0,16,0,false,false,VK_SHADER_STAGE_COMPUTE_BIT,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}});
        if(scenario==2) (*images)[2].update_after_bind=true;
        if(scenario==3) ++(*images)[2].image.allocation_generation;
        if(scenario==4) images->push_back(sampler(avg,2));
        if(scenario==5) (*images)[2].binding_generation=0;
        if(scenario==6) (*images)[2].image.view_generation=0;
        if(scenario==7) images->push_back(sampler(avg,0));
        auto& call=f.recording->calls[0];call.images=images;call.kind=R::ShaderCommand::Dispatch;
        call.scene_color=R::RecordedCameraCommand::SceneColorPublication{Color::BloomComposite};
        PrivateCameraImageDependencies resolver;
        const auto report=resolver.submitted(f.submission);
        require(report.valid && report.scene_color.size()==size_t(scenario!=7),
            "an ambiguous main operand cannot supply a color edge");
        if(scenario==7) continue;
        const auto& edge=report.scene_color.front();
        require(edge.required_auxiliary_mask==6 && edge.unresolved_auxiliary_mask==(scenario==0 ? 0u : 4u) &&
            edge.auxiliary.size()==(scenario==0 ? 2u : 1u) && edge.auxiliary.front().binding==1 &&
            edge.auxiliary.front().binding_generation==7 && edge.auxiliary.front().descriptor_generation==9 &&
            edge.auxiliary.front().source.image.image==avg.image && edge.auxiliary.front().operation==edge.output.operation,
            "postprocess side read needs original descriptor identity, barrier, allocation and unique element");
    }
    for(unsigned scenario{};scenario<5;++scenario) {
        Fixture f;
        auto image=f.image;image.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        auto begin=f.recording->barriers[0];auto end=begin;
        begin.order=1;begin.source_stages=VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;begin.destination_stages=VK_PIPELINE_STAGE_TRANSFER_BIT;
        auto& first=begin.images.front();first.resource=image;first.declaration.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        first.declaration.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;first.declaration.srcAccessMask=0;
        first.declaration.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        end.source_stages=VK_PIPELINE_STAGE_TRANSFER_BIT;end.images.front().resource=image;
        end.images.front().declaration.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        end.images.front().declaration.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        f.recording->barriers={begin,end};
        R::ImageMutation clear;clear.order=2;clear.kind=R::ImageMutation::Kind::ClearColor;clear.destination=image.image;
        clear.layout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;clear.resources_complete=true;
        clear.images={image};clear.ranges={image.subresource};
        if(scenario==1) clear.clear.color.uint32[0]=1;
        if(scenario==2) clear.layout=VK_IMAGE_LAYOUT_GENERAL;
        if(scenario==3) clear.images.front().usage=0;
        if(scenario==4) clear.ranges.push_back(image.subresource);
        f.recording->image_mutations={clear};
        const auto command=handle<VkCommandBuffer>(21);
        using K=R::Submission::Execution::Kind;
        f.submission.execution_order={{1,0,command,f.recording,1,K::Barrier,0},
            {2,0,command,f.recording,2,K::ImageMutation,0},{3,0,command,f.recording,3,K::Barrier,1},
            {4,0,command,f.recording,4,K::Shader,0}};
        PrivateCameraImageDependencies deps;const auto actual=deps.submitted(f.submission);
        require(actual.valid && actual.neutral_clears.size()==size_t(scenario==0) &&
            actual.reads.size()==size_t(scenario==0),"only the exact synchronized neutral clear certifies independent contents");
    }
    for(unsigned scenario{};scenario<12;++scenario) {
        Fixture f;
        f.image.format=f.image.storage_format=VK_FORMAT_R16G16_SFLOAT;
        f.pass->attachments[0].image=f.image;
        PrivateCameraImageDependencies deps;
        // First original STORE, then a second submit with the retained pass.
        auto first=f.submission;first.execution_order.resize(2);
        require(deps.submitted(first).valid,"velocity previous store");
        auto pass=std::make_shared<R::RenderPassScope>(*f.pass);
        pass->single_subpass=scenario!=3;
        auto& a=pass->attachments[0];
        a.index=2;a.color_slot=scenario==10 ? UINT32_MAX : 0;
        a.description.initialLayout=a.description.finalLayout=a.layout=VK_IMAGE_LAYOUT_GENERAL;
        a.description.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
        if(scenario<4 || scenario==7 || scenario==10) {
            auto sibling=a;sibling.index=1;sibling.color_slot=1;sibling.image.format=sibling.image.storage_format=VK_FORMAT_R8_UNORM;
            sibling.image.image=handle<VkImage>(152);
            if(scenario!=7) sibling.image.allocation=handle<VkDeviceMemory>(53);
            pass->attachments.push_back(sibling);
        }
        if(scenario==2) pass->area.extent.width=63;
        auto rec=std::make_shared<R::CameraRecording>();
        rec->generation=9;
        auto barrier=f.recording->barriers.front();barrier.order=1;barrier.destination_stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        barrier.images.front().resource=f.image;
        barrier.images.front().declaration.newLayout=VK_IMAGE_LAYOUT_GENERAL;
        barrier.images.front().declaration.dstAccessMask=scenario==1 || scenario==4 ? 0 : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        rec->barriers.push_back(barrier);
        rec->render_passes={{2,R::RenderPassBoundary::Kind::Begin,{},pass,{}},
            {5,R::RenderPassBoundary::Kind::End,pass,{},{}}};
        auto draw=f.recording->calls.front();draw.order=3;draw.render_scope.reset();
        draw.images=std::make_shared<R::ImageAccessList>();
        if(scenario>=4 && scenario!=7 && scenario!=8 && scenario!=9 && scenario!=10) {
            draw.neutral_velocity=std::make_shared<const std::array<R::RecordedCameraCommand::UniformWitness,2>>();
            draw.display_raster=PrivateDisplayRaster{{0,0,64,64,0,1},{{0,0},{scenario==11 ? 63u : 64u,64}}};
        }
        if(scenario==6 || scenario==9) {
            R::ShaderBufferAccess buffer;
            buffer.allocation=f.image.allocation;buffer.allocation_generation=f.image.allocation_generation;buffer.range=4;
            buffer.read_only=scenario!=9;draw.buffers.push_back(buffer);
        }
        rec->calls.push_back(draw);
        const auto cmd=handle<VkCommandBuffer>(21),secondary=handle<VkCommandBuffer>(22);
        using K=R::Submission::Execution::Kind;
        f.submission.sequence=2;
        f.submission.execution_order={{1,0,cmd,rec,1,K::Barrier,0},{2,0,cmd,rec,2,K::RenderPass,0},
            {3,0,secondary,rec,3,K::Shader,0,scenario==8 ? f.pass : pass}};
        if(scenario==5) {
            draw.order=4;draw.neutral_velocity.reset();rec->calls.push_back(draw);
            f.submission.execution_order.push_back({4,0,secondary,rec,4,K::Shader,1,pass});
        }
        f.submission.execution_order.push_back({f.submission.execution_order.size()+1,0,cmd,rec,5,K::RenderPass,1});
        const auto report=deps.submitted(f.submission);
        const bool known=scenario==0 || scenario==1 || scenario==4 || scenario==5 || scenario==6 || scenario==11;
        require(report.valid && report.velocity_stores.size()==size_t(known),"exact R16G16 pass scope and alias isolation");
        require(report.neutral_clears.size()==size_t(scenario==4),"only a sole full overwrite creates neutral velocity");
        if(known) {
            const auto& entry=report.velocity_stores.front();
            require(entry.attachment==2 && !entry.color_slot && entry.draws.size()==(scenario==5 ? 2u : 1u) &&
                entry.draws.front().command==22 && entry.store.operation.command==21 &&
                bool(entry.load)==(scenario!=1 && scenario!=4),"match attachment index, color slot, exact secondary execution and LOAD independently");
            if(entry.load) require(entry.load->source.operation.submit==1 && entry.load->dependency.event==1 &&
                entry.load->operation==entry.begin,"LOAD must resolve previous version with exact color read access");
        }
    }
    using Blend=PrivateAttachmentColor;
    for(unsigned scenario{};scenario<9;++scenario) {
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.colorWriteMask=scenario==3 ? VK_COLOR_COMPONENT_A_BIT : 15;
        attachment.blendEnable=scenario!=4;attachment.srcColorBlendFactor=VK_BLEND_FACTOR_ONE;
        attachment.dstColorBlendFactor=scenario==1 ? VK_BLEND_FACTOR_SRC_ALPHA :
            scenario==2 ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : scenario==5 ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
        attachment.colorBlendOp=VK_BLEND_OP_ADD;
        blend.attachmentCount=1;blend.pAttachments=&attachment;
        if(scenario==6)blend.logicOpEnable=true;
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        const auto state=scenario==7 ? VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT : VK_DYNAMIC_STATE_BLEND_CONSTANTS;
        dynamic.dynamicStateCount=1;dynamic.pDynamicStates=&state;
        info.renderPass=handle<VkRenderPass>(12);info.pColorBlendState=&blend;info.pMultisampleState=&samples;info.pDynamicState=&dynamic;
        if(scenario==8)info.pNext=&dynamic;
        require(private_attachment_color(info)==(scenario==0 ? Blend::AddDestination :
            scenario==1 || scenario==2 ? Blend::AlphaDestination : scenario==3 ? Blend::NoRgbWrite : Blend::Unknown),
            "only supported static color equations carry a destination operand");
    }
    for(unsigned scenario{};scenario<10;++scenario) {
        Fixture f;
        f.image.format=f.image.storage_format=VK_FORMAT_R16G16B16A16_SFLOAT;
        f.pass->attachments[0].image=f.image;
        auto load=std::make_shared<R::RenderPassScope>(*f.pass);
        auto& attachment=load->attachments[0];
        attachment.description.initialLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.description.loadOp=scenario==3 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        if(scenario==4)load->area.extent.width=32;
        if(scenario==9)attachment.description.storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        auto& barrier=f.recording->barriers[0];
        barrier.destination_stages=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        barrier.images[0].resource=f.image;
        barrier.images[0].declaration.newLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        barrier.images[0].declaration.dstAccessMask=scenario==5 ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        auto& call=f.recording->calls[0];
        call.images=std::make_shared<R::ImageAccessList>();
        call.render_scope=scenario==6 ? f.pass : load;
        call.attachment_color=scenario==0 || scenario==6 || scenario==7 || scenario==8 ? Blend::AddDestination :
            scenario==1 ? Blend::AlphaDestination : Blend::Unknown;
        call.order=5;
        f.recording->render_passes.push_back({4,R::RenderPassBoundary::Kind::Begin,{},load,{}});
        f.recording->render_passes.push_back({6,R::RenderPassBoundary::Kind::End,load,{},{}});
        using K=R::Submission::Execution::Kind;
        auto& events=f.submission.execution_order;
        events[3].kind=K::RenderPass;events[3].index=2;
        if(scenario!=2 && scenario!=9) events.push_back({5,0,events[0].command,f.recording,5,K::Shader,0});
        events.push_back({events.size()+1,0,events[0].command,f.recording,6,K::RenderPass,3});
        if(scenario==7) {
            R::ImageMutation m;m.order=7;m.kind=R::ImageMutation::Kind::Attachments;m.resources_complete=true;
            m.render_scope=load;m.attachments.resize(1);m.attachments[0].aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
            m.rectangles.resize(1);m.rectangles[0].rect.extent={2,2};
            f.recording->image_mutations.push_back(m);
            events.insert(events.end()-1,{6,0,events[0].command,f.recording,7,K::ImageMutation,0});
            events.back().ordinal=7;
        }
        if(scenario==8) {
            call.buffers.resize(1);
            auto& alias=call.buffers[0];alias.allocation=f.image.allocation;alias.allocation_generation=f.image.allocation_generation;
            alias.range=16;alias.read_only=false;
        }
        PrivateCameraImageDependencies resolver;
        const auto report=resolver.submitted(f.submission);
        require(report.valid && report.attachment_color.size()==size_t(scenario<3),
            "only a visible LOAD and known-scope writers can attribute the matching STORE");
        if(scenario<3) {
            const auto& edge=report.attachment_color[0];
            require(edge.load.source.operation.event==2 && edge.load.dependency.event==3 &&
                edge.load.operation.event==4 && edge.store.operation.event==6 &&
                edge.mode==(scenario==0 ? Blend::AddDestination : scenario==1 ? Blend::AlphaDestination : Blend::NoRgbWrite),
                "STORE preserves exact LOAD identity and explicitly labels possibly occluding blends");
        }
    }
    std::cout<<"63 original dependency, 23 color coverage and 19 attachment cases passed\n";
}
