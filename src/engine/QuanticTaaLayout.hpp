#pragma once

#include "PrivateCameraResources.hpp"
#include "common/QuanticTemporalCamera.hpp"

// Shape validation is shared; only the original private path can construct
// a route for redirection. A stock observation carries no recording rights.
namespace detroitvr::taa_layout {
using R=PrivateCameraResources;
inline constexpr uint32_t previous_bindings[]{2,0,7};
inline constexpr VkFormat storage_formats[]{VK_FORMAT_R32_UINT,VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_UINT};
inline constexpr VkFormat sampled_formats[]{VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_UINT};
inline bool extent(VkExtent3D a,VkExtent3D b) {return a.width==b.width && a.height==b.height && a.depth==b.depth;}
inline bool identity(VkComponentMapping c) {
    return (c.r==VK_COMPONENT_SWIZZLE_IDENTITY || c.r==VK_COMPONENT_SWIZZLE_R) &&
        (c.g==VK_COMPONENT_SWIZZLE_IDENTITY || c.g==VK_COMPONENT_SWIZZLE_G) &&
        (c.b==VK_COMPONENT_SWIZZLE_IDENTITY || c.b==VK_COMPONENT_SWIZZLE_B) &&
        (c.a==VK_COMPONENT_SWIZZLE_IDENTITY || c.a==VK_COMPONENT_SWIZZLE_A);
}
inline bool full(const R::ImageSlice& i,bool mip_zero_color) {
    return i.image && i.view && i.image_generation && i.view_generation && i.allocation && i.allocation_generation &&
        i.storage_format!=VK_FORMAT_UNDEFINED && i.memory_size && i.memory_offset<=UINT64_MAX-i.memory_size &&
        !i.swapchain && i.extent.width && i.extent.height &&
        i.extent.depth==1 && i.samples==VK_SAMPLE_COUNT_1_BIT && !i.subresource.baseMipLevel &&
        i.subresource.levelCount && (i.subresource.levelCount==1 || mip_zero_color) &&
        !i.subresource.baseArrayLayer && i.subresource.layerCount==1 &&
        (i.sharing==VK_SHARING_MODE_EXCLUSIVE || i.sharing==VK_SHARING_MODE_CONCURRENT) && identity(i.components);
}
inline bool aliases(const R::ImageSlice& a,const R::ImageSlice& b) {
    if(a.image==b.image) return true;
    return a.allocation==b.allocation && a.allocation_generation==b.allocation_generation &&
        a.memory_offset<b.memory_offset+b.memory_size && b.memory_offset<a.memory_offset+a.memory_size;
}

template<class Layout>
std::optional<Layout> inspect(const R::RecordedCameraCommand& c,QuanticTemporalShader expected,
        R::DrawSubmitWindow::TemporalObservation* observation=nullptr) try {
    const auto reject=[&](const char* reason,uint32_t binding=UINT32_MAX)->std::optional<Layout> {
        if(observation && !observation->rejection) {
            observation->rejection=reason;
            observation->missing=binding;
        }
        return {};
    };
    if((expected!=QuanticTemporalShader::MonoTaa && !stock_current_taa(expected)) ||
        c.temporal_program!=expected || c.kind!=R::ShaderCommand::Dispatch || !c.dispatch ||
        !c.potential_work || !c.access_reflected || !c.buffer_bindings_complete || !c.image_bindings_complete ||
        !c.images || c.images->size()!=12 || c.buffers.size()!=1 || !c.pipeline || !c.pipeline_generation || !c.order ||
        c.render_scope || c.inside_render_pass || !c.redirections.empty() || c.temporal_redirection ||
        !(*c.dispatch)[0] || !(*c.dispatch)[1] || (*c.dispatch)[2]!=1) return reject("dispatch-state");
    const auto& b=c.buffers.front();
    if(!b.buffer || !b.allocation || !b.buffer_generation || !b.allocation_generation || !b.descriptor_set ||
        !b.descriptor_generation || !b.binding_generation || b.set || b.binding!=52 || b.element || !b.read_only ||
        b.update_after_bind || b.stages!=VK_SHADER_STAGE_COMPUTE_BIT || b.range!=stereo::kQuanticTaaConstantsSize ||
        b.offset%4 || b.offset>UINT64_MAX-b.range || b.allocation_offset>UINT64_MAX-b.range ||
        !(b.usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) return reject("constants",52);
    Layout out;out.constants=b;out.pipeline=c.pipeline;out.pipeline_generation=c.pipeline_generation;
    out.event=c.order;out.groups=*c.dispatch;
    std::array<bool,12> seen{};
    for(const auto& a:*c.images) {
        const bool input=a.binding<8;const auto index=input ? a.binding : a.binding-8;
        if((!input && (a.binding<16 || a.binding>19)) || seen[index] || a.set || a.element ||
            a.descriptor_set!=b.descriptor_set || a.descriptor_generation!=b.descriptor_generation ||
            a.binding_generation!=b.binding_generation || a.update_after_bind || a.stages!=VK_SHADER_STAGE_COMPUTE_BIT)
            return reject("descriptor",a.binding);
        if(input && (!a.sampler || !a.sampler_generation || !a.sampler_lod_zero))
            return reject("sampler",a.binding);
        if(!full(a.image,a.binding==2 && a.sampler_lod_zero)) return reject("image-slice",a.binding);
        if(a.read_only!=input || a.type!=(input ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) ||
            (input && a.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && a.layout!=VK_IMAGE_LAYOUT_GENERAL) ||
            (!input && a.layout!=VK_IMAGE_LAYOUT_GENERAL) ||
            !(a.image.usage&(input ? VK_IMAGE_USAGE_SAMPLED_BIT : VK_IMAGE_USAGE_STORAGE_BIT)))
            return reject("image-state",a.binding);
        seen[index]=true;
        if(input) out.inputs[a.binding]=a;else out.outputs[a.binding-16]=a;
    }
    for(size_t n{};n<4;++n) {
        const auto& o=out.outputs[n].image;
        if(o.subresource.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || o.format!=(n<3 ? storage_formats[n] : VK_FORMAT_R8_UINT) ||
            o.storage_format!=o.format) return reject("output-format",uint32_t(16+n));
        if(n<3 && !extent(o.extent,out.outputs[0].image.extent)) return reject("output-size",uint32_t(16+n));
        if(o.allocation==b.allocation && o.allocation_generation==b.allocation_generation &&
            o.memory_offset<b.allocation_offset+b.range && b.allocation_offset<o.memory_offset+o.memory_size)
            return reject("constants-alias",uint32_t(16+n));
        for(const auto& i:out.inputs) if(aliases(o,i.image)) return reject("input-alias",i.binding);
        for(size_t j{};j<n;++j) if(aliases(o,out.outputs[j].image)) return reject("output-alias",uint32_t(16+n));
    }
    for(size_t n{};n<3;++n) {
        const auto& p=out.inputs[previous_bindings[n]].image;
        if(p.subresource.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT || p.format!=sampled_formats[n] ||
            !extent(p.extent,out.outputs[n].image.extent)) return reject("history-format-or-size",previous_bindings[n]);
    }
    return out;
} catch(...) {return {};}

struct Observation {
    PrivateCameraResources::ShaderBufferAccess constants;
    std::array<PrivateCameraResources::ShaderImageAccess,8> inputs;
    std::array<PrivateCameraResources::ShaderImageAccess,4> outputs;
    VkPipeline pipeline{};
    uint64_t pipeline_generation{}, event{};
    std::array<uint32_t,3> groups{};
};
} // namespace detroitvr::taa_layout
