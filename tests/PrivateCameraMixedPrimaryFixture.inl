struct MixedTrace {
    const R::CameraRecording* source{};
    std::array<VkDescriptorSet,5> sets{};
    std::array<std::vector<uint32_t>,5> offsets;
    std::array<std::array<VkBuffer,2>,5> eye_buffers{};
    VkImage mask{}, original_zone{};
    VkImage sss_source{}, sss_snapshot{};
    size_t copy_barriers{}, copies{};
    size_t step{}, barriers{}, draws{}, dispatches{}, streams{};
    VkCommandBuffer command{};
    VkPipeline pipeline{};
    VkDescriptorSet set{};
    bool inside{};
} mixed_trace;

VkDescriptorSetLayout mixed_layout{};
VkDescriptorSet mixed_private_set{};
std::array<VkDescriptorBufferInfo,5> mixed_buffers{};
VKAPI_ATTR void VKAPI_CALL mixed_support(VkDevice,const VkDescriptorSetLayoutCreateInfo* info,VkDescriptorSetLayoutSupport* out) {
    constexpr uint32_t slots[]{4,5,6,7,8,9,24,25,52,53,54};
    require(!info->flags && !info->pNext && info->bindingCount==std::size(slots),"only create a compact legal layout");
    for(size_t i{};i<std::size(slots);++i) require(info->pBindings[i].binding==slots[i] &&
        (i<8 || info->pBindings[i].descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER),"private b52/b53/b54 are static UBOs");
    out->supported=VK_TRUE;
}
VKAPI_ATTR VkResult VKAPI_CALL mixed_create_layout(VkDevice,const VkDescriptorSetLayoutCreateInfo*,
    const VkAllocationCallbacks*,VkDescriptorSetLayout* out) {
    *out=mixed_layout=handle<VkDescriptorSetLayout>(++fake.next);return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL mixed_destroy_layout(VkDevice,VkDescriptorSetLayout layout,const VkAllocationCallbacks*) {
    require(layout==mixed_layout && !mixed_private_layout,"retire pipeline layout before descriptor layout");mixed_layout={};
}
VKAPI_ATTR VkResult VKAPI_CALL mixed_create_pipeline_layout(VkDevice,const VkPipelineLayoutCreateInfo* info,
    const VkAllocationCallbacks*,VkPipelineLayout* out) {
    require(info->setLayoutCount==1 && info->pSetLayouts[0]==mixed_layout && !info->pushConstantRangeCount,"private set at slot zero");
    *out=mixed_private_layout=handle<VkPipelineLayout>(++fake.next);return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL mixed_destroy_pipeline_layout(VkDevice,VkPipelineLayout layout,const VkAllocationCallbacks*) {
    require(layout==mixed_private_layout,"retire only the owned layout");mixed_private_layout={};
}
VKAPI_ATTR void VKAPI_CALL mixed_write_sets(VkDevice device,uint32_t count,const VkWriteDescriptorSet* writes,
    uint32_t copies,const VkCopyDescriptorSet* copy) {
    if(count!=11) {
        for(uint32_t i{};i<copies;++i) require(copy[i].srcSet!=native_set,"no Vulkan copies from the invalid native layout");
        update_images(device,count,writes,copies,copy);return;
    }
    require(writes && !copies,"static set uses only explicit descriptor writes");
    mixed_private_set=writes[0].dstSet;
    for(size_t n{};n<count;++n) {
        const auto& w=writes[n];
        require(w.dstSet==mixed_private_set && w.dstSet!=native_set,"never modify a game descriptor");
        if(n<6) for(uint32_t i{};i<w.descriptorCount;++i) image_fake.descriptors[w.dstSet][{w.dstBinding,i}]=w.pImageInfo[i];
        else mixed_buffers[n-6]=*w.pBufferInfo;
    }
}
void mixed_gpu_api(PrivateCameraGpuDispatch& api) {
    auto& l=api.limits;
    l.maxBoundDescriptorSets=1;
    l.maxPerStageDescriptorSamplers=l.maxDescriptorSetSamplers=l.maxPerStageDescriptorSampledImages=
        l.maxDescriptorSetSampledImages=l.maxPerStageResources=256;
    l.maxPerStageDescriptorStorageBuffers=l.maxDescriptorSetStorageBuffers=2;
    l.maxPerStageDescriptorUniformBuffers=l.maxDescriptorSetUniformBuffers=3;
    l.maxStorageBufferRange=l.maxUniformBufferRange=16384;
    l.minStorageBufferOffsetAlignment=l.minUniformBufferOffsetAlignment=256;
    api.descriptor_layout_support=mixed_support;api.create_descriptor_layout=mixed_create_layout;
    api.destroy_descriptor_layout=mixed_destroy_layout;api.create_pipeline_layout=mixed_create_pipeline_layout;
    api.destroy_pipeline_layout=mixed_destroy_pipeline_layout;api.update_sets=mixed_write_sets;
}

void mixed_command(VkCommandBuffer cb) {
    require(cb && packed_commands.at(cb)==VK_COMMAND_BUFFER_LEVEL_PRIMARY &&
        (!mixed_trace.command || mixed_trace.command==cb),"all mixed commands use one new private primary");
    mixed_trace.command=cb;
}

VKAPI_ATTR void VKAPI_CALL mixed_barrier(VkCommandBuffer cb,VkPipelineStageFlags src,VkPipelineStageFlags dst,
    VkDependencyFlags flags,uint32_t memory,const VkMemoryBarrier*,uint32_t buffers,const VkBufferMemoryBarrier*,
    uint32_t size,const VkImageMemoryBarrier* images) {
    mixed_command(cb);auto& trace=mixed_trace;
    require(!trace.inside && !memory && !buffers && trace.barriers<=5,"barrier outside every render pass");
    if(trace.sss_source && trace.step==3 && trace.barriers==4) {
        require(!flags && size==2 && images[0].image==trace.sss_source &&
            images[0].oldLayout==VK_IMAGE_LAYOUT_GENERAL && images[0].newLayout==VK_IMAGE_LAYOUT_GENERAL,
            "snapshot does not change the native color layout");
        if(!trace.copy_barriers++) {
            require(dst==VK_PIPELINE_STAGE_TRANSFER_BIT && images[1].oldLayout==VK_IMAGE_LAYOUT_UNDEFINED &&
                images[1].newLayout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
                images[0].dstAccessMask==VK_ACCESS_TRANSFER_READ_BIT,"prepare the exact pre-composite copy");
            trace.sss_snapshot=images[1].image;
        } else require(trace.copies==1 && trace.copy_barriers==2 && (dst&VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) &&
            images[1].image==trace.sss_snapshot && images[1].srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT &&
            images[1].dstAccessMask==VK_ACCESS_SHADER_READ_BIT && images[1].newLayout==VK_IMAGE_LAYOUT_GENERAL,
            "publish the snapshot to the fragment stage after the copy");
        return;
    }
    if(trace.barriers==5) {
        require(trace.dispatches==1 && size==1 && images->image==trace.mask &&
            images->oldLayout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
            images->newLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,"only private image closes after the dispatch");
    } else {
        require(trace.step==trace.barriers,"native barrier stays before its own work");
        const auto& b=trace.source->barriers[trace.step];
        require(src==b.source_stages && dst==b.destination_stages && flags==b.flags &&
            size==b.images.size()+(trace.step==0),"preserve each native dependency scope");
        for(size_t i{};i<b.images.size();++i) {
            const auto& a=images[i];const auto& original=b.images[i].declaration;
            const auto& x=a.subresourceRange;const auto& y=original.subresourceRange;
            require(a.image==original.image && a.oldLayout==original.oldLayout && a.newLayout==original.newLayout &&
                a.srcAccessMask==original.srcAccessMask && a.dstAccessMask==original.dstAccessMask &&
                a.srcQueueFamilyIndex==original.srcQueueFamilyIndex && a.dstQueueFamilyIndex==original.dstQueueFamilyIndex &&
                x.aspectMask==y.aspectMask && x.baseMipLevel==y.baseMipLevel && x.levelCount==y.levelCount &&
                x.baseArrayLayer==y.baseArrayLayer && x.layerCount==y.layerCount,"native dependency declarations are unchanged");
        }
        if(!trace.step) require(images[4].image==trace.original_zone && images[7].image==trace.mask &&
            images[7].oldLayout==images[4].oldLayout && images[7].newLayout==images[4].newLayout,
            "mirror the zone without removing the original transition");
    }
    ++trace.barriers;
}

VKAPI_ATTR void VKAPI_CALL mixed_copy(VkCommandBuffer cb,VkImage source,VkImageLayout from,VkImage destination,
    VkImageLayout to,uint32_t count,const VkImageCopy* r) {
    mixed_command(cb);auto& trace=mixed_trace;
    require(!trace.inside && trace.step==3 && trace.copy_barriers==1 && !trace.copies++ &&
        source==trace.sss_source && destination==trace.sss_snapshot && source!=destination &&
        from==VK_IMAGE_LAYOUT_GENERAL && to==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
        count==1 && r->extent.width==1920 && r->extent.height==1080 && r->extent.depth==1 &&
        r->srcSubresource.mipLevel==0 && r->dstSubresource.mipLevel==0,
        "copy the original mip 0 exactly once before beginning SSS");
}

VKAPI_ATTR void VKAPI_CALL mixed_begin(VkCommandBuffer cb,const VkRenderPassBeginInfo* info,VkSubpassContents contents) {
    mixed_command(cb);auto& t=mixed_trace;
    require(!t.inside && t.step<4 && t.barriers==t.step+1,"begin only after original barrier");
    const auto& p=t.source->render_passes[2*t.step];
    require(contents==VK_SUBPASS_CONTENTS_INLINE && info->renderPass==p.after->render_pass &&
        info->framebuffer==p.after->framebuffer && info->renderArea.extent.width==p.after->area.extent.width &&
        info->renderArea.extent.height==p.after->area.extent.height && info->clearValueCount==1 &&
        info->pClearValues[0].color.uint32[0]==100+t.step,"exact original render pass, clear value and framebuffer");
    t.inside=true;t.pipeline={};t.set={};
}

VKAPI_ATTR void VKAPI_CALL mixed_pipeline(VkCommandBuffer cb,VkPipelineBindPoint point,VkPipeline pipeline) {
    mixed_command(cb);auto& t=mixed_trace;
    require(point==(t.step<4 ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE) &&
        pipeline==(t.step ? t.source->calls[t.step].pipeline : packed_reader),"only the reflection pipeline changes");
    t.pipeline=pipeline;
}

VKAPI_ATTR void VKAPI_CALL mixed_set(VkCommandBuffer cb,VkPipelineBindPoint point,VkPipelineLayout layout,
    uint32_t index,uint32_t n,const VkDescriptorSet* sets,uint32_t count,const uint32_t* offsets) {
    mixed_command(cb);auto& t=mixed_trace;
    const bool private_static=!t.step && mixed_private_layout;
    require(t.pipeline && !t.set && !index && n==1 && (private_static ? !count && !offsets : t.offsets[t.step].size()==count) &&
        layout==(private_static ? mixed_private_layout : t.source->calls[t.step].draw_bindings->layout) &&
        point==(t.step<4 ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE),"exact bind point and dynamic offset count");
    if(t.step>=2 && mixed_private_layout) {
        require(*sets!=t.sets[t.step] && count==2 && offsets[0]==(t.step==4 ? 0u : t.offsets[t.step][0]) && !offsets[1],
            "rebase only the captured eye-dependent dynamic slots");
        const auto& values=fake.descriptors.at(*sets);
        require(values.at({53,0}).buffer==t.eye_buffers[t.step][1],"auxiliary b53 belongs to the selected eye");
        if(t.step==4) require(values.at({52,0}).buffer==t.eye_buffers[t.step][0],"volumetric b52 uses the same eye");
        if(t.step==3 && t.sss_source) {
            const auto& after=image_fake.descriptors.at(*sets).at({5,0});
            const auto& prior=image_fake.descriptors.at(t.sets[3]).at({5,0});
            require(after.imageView!=prior.imageView && after.sampler==prior.sampler &&
                after.imageLayout==prior.imageLayout && t.copy_barriers==2,"only the clone samples the copied image");
        }
    } else if(t.step) require(*sets==t.sets[t.step] && std::ranges::equal(std::span(offsets,count),t.offsets[t.step]),
        "auxiliary descriptor and all dynamic offsets are unchanged");
    else require(*sets!=t.sets[0] && image_fake.descriptors.at(*sets).at({9,0}).imageView==packed_view,
        "only reflection consumes the paired private descriptor");
    t.set=*sets;
}

VKAPI_ATTR void VKAPI_CALL mixed_vertices(VkCommandBuffer cb,uint32_t slot,uint32_t count,const VkBuffer* b,const VkDeviceSize* offset) {
    mixed_command(cb);auto& t=mixed_trace;
    require(t.inside && (t.step==2 || t.step==3) && !slot && count==1 && *b==handle<VkBuffer>(629) &&
        *offset==16*t.step,"keep the auxiliary vertex slice for each draw");
    ++t.streams;
}

VKAPI_ATTR void VKAPI_CALL mixed_draw(VkCommandBuffer cb,uint32_t vertices,uint32_t instances,uint32_t fv,uint32_t fi) {
    mixed_command(cb);auto& t=mixed_trace;
    require(t.inside && t.draws==t.step && t.set && vertices==(t.step ? 3 : 4) && instances==1 && !fv && !fi,
        "four graphics draws in original order");
    ++t.draws;
}

VKAPI_ATTR void VKAPI_CALL mixed_end(VkCommandBuffer cb) {
    mixed_command(cb);auto& t=mixed_trace;
    require(t.inside && t.draws==t.step+1,"end only after the original draw");
    t.inside=false;++t.step;t.pipeline={};t.set={};
}

VKAPI_ATTR void VKAPI_CALL mixed_viewport(VkCommandBuffer cb,uint32_t first,uint32_t n,const VkViewport* view) {
    mixed_command(cb);require(mixed_trace.inside && !mixed_trace.step && !first && n==1 && view->height==-16.f,
        "replay the native reflection viewport");
}
VKAPI_ATTR void VKAPI_CALL mixed_scissor(VkCommandBuffer cb,uint32_t first,uint32_t n,const VkRect2D* rect) {
    mixed_command(cb);require(mixed_trace.inside && !mixed_trace.step && !first && n==1 && rect->extent.width==32,
        "replay the native reflection scissor");
}

VKAPI_ATTR void VKAPI_CALL mixed_dispatch(VkCommandBuffer cb,uint32_t x,uint32_t y,uint32_t z) {
    mixed_command(cb);auto& t=mixed_trace;
    require(!t.inside && t.step==4 && t.barriers==5 && t.set && x==30 && y==17 && z==64 && !t.dispatches,
        "native compute groups preserved after all four render passes");
    ++t.dispatches;
}

void test_mixed_primary(R& resources,Fixture& f,PackedZone& pair,PrivateCameraGpuBatch& batch,const PackedZone::Eye& eye,
    const R::RenderPassScope& world,const R::RenderPassScope& middle,const PackedZone::Pass& reflection,
    const R::RenderPassScope& ref,std::span<const uint32_t> source,std::span<const uint32_t> replacement,
    const char* shader_dir,bool hybrid) {
    const auto root=handle<VkCommandBuffer>(800);
    const auto pool=handle<VkDescriptorPool>(801);
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    if(hybrid) pool_info.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    resources.pool(pool,pool_info);
    resources.commands(handle<VkCommandPool>(802),VK_COMMAND_BUFFER_LEVEL_PRIMARY,{&root,1});
    const VkCommandBufferBeginInfo begin_command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    const auto make_image=[&](const R::ImageSlice& a) {
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};alloc.allocationSize=4096;
        resources.memory(a.allocation,alloc);
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType=VK_IMAGE_TYPE_2D;info.format=a.format;info.extent=a.extent;
        info.mipLevels=info.arrayLayers=1;info.samples=VK_SAMPLE_COUNT_1_BIT;info.usage=a.usage;
        resources.image(a.image,info);resources.bind_image_memory(a.image,a.allocation,0,alloc.allocationSize);
        VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        v.image=a.image;v.viewType=VK_IMAGE_VIEW_TYPE_2D;v.format=a.format;v.subresourceRange=a.subresource;
        resources.image_view(a.view,v);
    };
    auto aux=f.image;aux.image=handle<VkImage>(803);aux.view=handle<VkImageView>(804);aux.allocation=handle<VkDeviceMemory>(805);
    aux.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT;make_image(aux);
    const auto sampler=handle<VkSampler>(806);
    resources.sampler(sampler,VkSamplerCreateInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO});
    std::array<R::RenderPassScope,4> scopes{ref,ref,ref,ref};
    for(size_t n{};n<4;++n) {
        auto& scope=scopes[n];
        if(hybrid && n==3) scope.area.extent={1920,1080};
        if(n) scope.framebuffer=handle<VkFramebuffer>(810+n);
        scope.render_pass=n ? handle<VkRenderPass>(820+n) : reflection.handle;
        auto attachments=reflection.attachments;attachments[0].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        auto color=reflection.colors.front();
        if(hybrid && n==3) {
            color.layout=VK_IMAGE_LAYOUT_GENERAL;
            attachments[0].format=VK_FORMAT_R16G16B16A16_SFLOAT;
            attachments[0].loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            attachments[0].initialLayout=attachments[0].finalLayout=color.layout;
        }
        VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1;sub.pColorAttachments=&color;sub.pDepthStencilAttachment=&reflection.depth;
        VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        pass.subpassCount=1;pass.pSubpasses=&sub;pass.attachmentCount=uint32_t(attachments.size());pass.pAttachments=attachments.data();
        resources.render_pass(scope.render_pass,pass);
        std::array<VkImageView,2> views{};
        for(auto& a:scope.attachments) {
            a.image.image=handle<VkImage>(840+2*n+a.index);a.image.view=handle<VkImageView>(850+2*n+a.index);
            a.image.allocation=handle<VkDeviceMemory>(860+2*n+a.index);
            a.image.usage=a.index ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if(hybrid && n==3) {
                a.image.extent={1920,1080,1};
                if(!a.index) {
                    a.image.format=attachments[0].format;
                    a.image.usage|=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
                }
            }
            make_image(a.image);views[a.index]=a.image.view;
        }
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fb.renderPass=scope.render_pass;
        fb.attachmentCount=uint32_t(views.size());fb.pAttachments=views.data();fb.layers=1;
        fb.width=scope.area.extent.width;fb.height=scope.area.extent.height;
        resources.framebuffer(scope.framebuffer,fb);
    }

    const int shader_ids[5][2]={{1716,1717},{211,209},{195,1785},{195,1786},{1463,0}};
    const std::filesystem::path dir(shader_dir);
    std::array<VkPipeline,5> pipelines{};
    std::array<VkPipelineLayout,5> layouts{};
    auto& trace=mixed_trace;trace={};
    if(hybrid) trace.sss_source=scopes[3].attachments.front().image.image;
    uint32_t ids=1000;
    std::map<VkDeviceMemory,std::vector<std::byte>> optics_host_uploads;
    const auto load=[&](int id){return program((dir/("VkShaderModule_uid_"+std::to_string(id)+".spv")).string().c_str());};
    for(size_t n{};n<5;++n) {
        const bool compute=n==4;
        std::array<VkPipelineShaderStageCreateInfo,2> stages{};
        auto contract_layout=std::map<uint32_t,VkDescriptorSetLayoutBinding>{};
        for(size_t s{};s<(compute?1u:2u);++s) {
            const auto module=!n ? f.stages[s].module : handle<VkShaderModule>(++ids);
            const auto code=load(shader_ids[n][s]);
            const auto c=reflect_quantic_camera_contract(code);
            require(c.access_complete,"capture shader resource accesses reflected");
            for(const auto& r:c.resources) {
                const bool cube_array=!n && r.binding==4 && r.runtime_array;
                require(!r.set && ((r.count && r.count<=128 && !r.runtime_array) || cube_array),
                    "captured shaders use set zero, including reflection's runtime cube array");
                auto& b=contract_layout[r.binding];
                const auto t=r.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && r.binding>=52 ?
                    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VkDescriptorType(r.type);
                b={r.binding,t,cube_array ? 128u : r.count,b.stageFlags|c.stage,nullptr};
            }
            VkShaderModuleCreateInfo sh{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};sh.pCode=code.data();sh.codeSize=code.size()*4;
            resources.shader(module,sh);
            stages[s]={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VkShaderStageFlagBits(c.stage),module,"main"};
        }
        if(!n && hybrid) {
            contract_layout[2]={2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,8000,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
            contract_layout[3]={3,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,200,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
        }
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        std::vector<VkDescriptorBindingFlags> binding_flags;
        for(const auto& [_,b]:contract_layout) bindings.push_back(b);
        const auto sl=handle<VkDescriptorSetLayout>(++ids);
        VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        si.bindingCount=uint32_t(bindings.size());si.pBindings=bindings.data();
        VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        if(!n && hybrid) {
            for(const auto& b:bindings) binding_flags.push_back(b.binding<52 ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0);
            flags.bindingCount=si.bindingCount;flags.pBindingFlags=binding_flags.data();
            si.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;si.pNext=&flags;
        }
        resources.layout(sl,si);
        VkPipelineLayoutCreateInfo lp{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};lp.setLayoutCount=1;lp.pSetLayouts=&sl;
        const auto pl=layouts[n]=n ? handle<VkPipelineLayout>(++ids) : native_layout;
        resources.pipeline_layout(pl,lp);
        const auto ds=trace.sets[n]=n ? handle<VkDescriptorSet>(++ids) : native_set;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&sl;resources.allocated(ai,{&ds,1});
        for(const auto& b:bindings) {
            if(!n && hybrid && (b.binding==2 || b.binding==3)) continue;
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet=ds;write.dstBinding=b.binding;write.descriptorType=b.descriptorType;write.descriptorCount=b.descriptorCount;
            std::vector<VkDescriptorBufferInfo> bytes;
            std::vector<VkDescriptorImageInfo> images;
            for(uint32_t i{};i<b.descriptorCount;++i) {
                if(b.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
                    b.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                    const auto buffer=handle<VkBuffer>(++ids);const auto mem=handle<VkDeviceMemory>(++ids);
                    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};alloc.allocationSize=16384;
                    VkBufferCreateInfo desc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};desc.size=alloc.allocationSize;
                    desc.usage=b.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT :
                        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
                    const auto optics=hybrid && ((!n && b.binding==53) || ((n==2 || n==3) && b.binding==53) ||
                        (n==4 && (b.binding==52 || b.binding==53)));
                    constexpr auto host_properties=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
                    resources.buffer(buffer,desc);resources.memory(mem,alloc,optics?host_properties:0);resources.bind_memory(buffer,mem,0);
                    const auto size=optics ? (!n ? 192u : n<4 ? 48u : b.binding==52 ? 560u : 4096u) : 4096u;
                    if(optics) {
                        auto& host=optics_host_uploads[mem];
                        host.resize(static_cast<size_t>(alloc.allocationSize));
                        const auto offset=256u*(b.binding-50);
                        std::fill_n(host.begin()+offset,size,std::byte{static_cast<unsigned char>(n<4 && n ? 2 : n+b.binding)});
                        resources.mapped(mem,0,alloc.allocationSize,reinterpret_cast<uintptr_t>(host.data()));
                    }
                    bytes.push_back({buffer,b.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? 256u : 0u,size});
                    if(b.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC) trace.offsets[n].push_back(256*(b.binding-50));
                } else {
                    const bool alias=hybrid && n==3 && b.binding==5;
                    const auto view=!n && b.binding==9 ? f.image.view : alias ? scopes[3].attachments[0].image.view : aux.view;
                    const auto storage=b.descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                    images.push_back({storage ? VK_NULL_HANDLE : sampler,view,
                        storage || alias ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
                    image_fake.descriptors[ds][{b.binding,i}]=images.back();
                }
            }
            write.pBufferInfo=bytes.data();write.pImageInfo=images.data();resources.updated({&write,1},{});
        }
        const auto p=pipelines[n]=n ? handle<VkPipeline>(++ids) : native_pipeline;
        resources.pipeline(p,pl,compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS,
            {stages.data(),compute?1u:2u},true);
        if(!compute) {
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            const VkVertexInputBindingDescription binding{0,12,VK_VERTEX_INPUT_RATE_VERTEX};
            const VkVertexInputAttributeDescription attribute{0,0,VK_FORMAT_R32G32B32_SFLOAT,0};
            if(n>=2) {
                vi.vertexBindingDescriptionCount=vi.vertexAttributeDescriptionCount=1;
                vi.pVertexBindingDescriptions=&binding;vi.pVertexAttributeDescriptions=&attribute;
            }
            VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount=vp.scissorCount=1;
            auto info=f.pipeline;info.renderPass=scopes[n].render_pass;info.layout=pl;
            info.pVertexInputState=&vi;info.pViewportState=&vp;
            VkPipelineInputAssemblyStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            input.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
            VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            raster.lineWidth=1.f;
            VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo stencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            stencil.stencilTestEnable=VK_TRUE;
            VkPipelineColorBlendAttachmentState attachment{};attachment.colorWriteMask=VK_COLOR_COMPONENT_R_BIT;
            VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            blend.attachmentCount=1;blend.pAttachments=&attachment;
            VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
            const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                nullptr,0,2,states};
            info.pStages=stages.data();info.pInputAssemblyState=&input;info.pRasterizationState=&raster;
            info.pMultisampleState=&samples;info.pDepthStencilState=&stencil;info.pColorBlendState=&blend;
            if(hybrid && !n) info.pDynamicState=&dynamic;
            resources.graphics_raster(p,info);
            states[1]=VK_DYNAMIC_STATE_LINE_WIDTH;attachment.colorWriteMask=0;stencil.stencilTestEnable=VK_FALSE;
        }
    }
    if(hybrid) {
        resources.destroy_shader(native_vertex);resources.destroy_shader(native_fragment);
    }

    const auto record=[&](bool invalid) {
        resources.begin(root,VK_SUCCESS,&begin_command);
        constexpr size_t counts[]{7,1,4,4,1};
        for(size_t n{};n<5;++n) {
            std::array<VkImageMemoryBarrier,7> bs{};
            for(size_t i{};i<counts[n];++i) {
                auto& b=bs[i];b.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                const auto zone=i==4 && !n;
                const auto& img=zone ? f.image : i<4 ? scopes[i].attachments[0].image : world.attachments[i-5].image;
                b.image=img.image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,VK_REMAINING_MIP_LEVELS,0,VK_REMAINING_ARRAY_LAYERS};
                b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                b.oldLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;b.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                b.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
            }
            resources.pipeline_barrier(root,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,{},{},{bs.data(),counts[n]});
            const auto point=n==4 ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
            VkClearValue clear{};clear.color.uint32[0]=100+uint32_t(n);
            if(n<4) {
                VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                info.renderPass=scopes[n].render_pass;info.framebuffer=scopes[n].framebuffer;info.renderArea=scopes[n].area;
                info.clearValueCount=1;info.pClearValues=&clear;
                resources.begin_render_pass(root,info,invalid && n==2 ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS : VK_SUBPASS_CONTENTS_INLINE);
            }
            resources.bind_pipeline(root,point,pipelines[n]);
            resources.bind(root,point,layouts[n],0,{&trace.sets[n],1},trace.offsets[n]);
            if(hybrid && !n) {
                const VkViewport viewport{0,16,32,-16,0,1};
                resources.set_viewports(root,0,{&viewport,1});
                resources.set_scissors(root,0,{&scopes[n].area,1});
            }
            if(n==2 || n==3) {
                const auto vertex=handle<VkBuffer>(629);const VkDeviceSize offset=n*16;
                resources.bind_vertices(root,0,{&vertex,1},{&offset,1});
            }
            if(n<4) {
                resources.shader_command(root,R::ShaderCommand::Draw,true,true,R::RecordedCameraCommand::DrawArguments{n?3u:4u,1});
                resources.end_render_pass(root);
            } else resources.shader_command(root,R::ShaderCommand::Dispatch,true,true,{},std::array{30u,17u,64u});
        }
        resources.end(root,VK_SUCCESS);
    };
    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit_info.commandBufferCount=1;submit_info.pCommandBuffers=&root;
    record(true);
    auto submit=resources.prepare_submission(queue,7,{&submit_info,1},{});
    require(submit && !resources.pending_reflection_primary(*submit,0,0),"reject an unexpected subpass contents declaration");
    resources.complete_submission(submit,VK_SUCCESS);
    record(false);
    submit=resources.prepare_submission(queue,7,{&submit_info,1},{});
    auto permit=resources.pending_reflection_primary(*submit,0,0);
    require(permit && permit->original()==root,"resolve full captured mixed primary from its pending submission");
    if(hybrid) {
        const auto host_read=[](uintptr_t address,void* output,size_t size) noexcept {
            if(size>R::max_scene_color_constants) return false;
            std::memcpy(output,reinterpret_cast<const void*>(address),size);
            return true;
        };
        const auto optics=resources.pending_reflection_optics(*permit,host_read);
        require(optics && optics->slices[1]!=optics->slices[2] &&
            optics->bytes.reflection.front()==std::byte{53} && optics->bytes.sss.front()==std::byte{2} &&
            optics->bytes.fog_common.front()==std::byte{56} && optics->bytes.fog_pass.back()==std::byte{57},
            "read exact dynamic slices, including metadata-only reflection and whole fog block");
        require(!resources.pending_reflection_optics(*permit,nullptr),"reject absent host reader");
        const auto& sss=optics->slices[2];
        auto& host=optics_host_uploads.at(sss.allocation);
        host[sss.memory_offset]=std::byte{9};
        require(!resources.pending_reflection_optics(*permit,host_read),"reject different SSS uploads in the same primary");
        host[sss.memory_offset]=std::byte{2};
    }
    const auto set=resources.pending_reflection_set(*permit,0,0);
    const auto& call=permit->recording().calls.front();
    const auto desc=resources.plain_graphics_pass(scopes.front().render_pass,call.render_scope->render_pass_generation);
    VkBuffer uniform{};const std::array<std::byte,4096> bytes{};
    require(batch.upload_uniform(bytes,uniform)==VK_SUCCESS,"allocate private eye constants");
    const PrivateCameraBufferBinding b53{53,0,uniform,bytes.size(),batch.share(uniform)};
    f.pipeline.renderPass=reflection.handle;
    require(bool(desc),"verified reader pass declaration");
    const auto prepare_hybrid=[&] {
        const auto snapshot=resources.pending_reflection_snapshot(*permit);
        require(!set && snapshot && snapshot->images->size()==133 && snapshot->buffers.size()==5,
            "metadata-only native set cannot be cloned but exposes the exact effective resources");
        std::vector<PackedZone::EyeBuffer> eye_uniforms;
        std::array<float,48> reflection_lens{};
        reflection_lens[0]=.5f;reflection_lens[5]=.25f;reflection_lens[11]=4.f;
        reflection_lens[14]=-1.f;reflection_lens[15]=.4f;
        reflection_lens[32]=.1f;reflection_lens[33]=.25f/10000.f;
        reflection_lens[38]=reflection_lens[39]=1.f;reflection_lens[47]=10000.f;
        for(const auto& access:snapshot->buffers) if(access.binding>=52) {
            const auto upload=access.binding==53 ? std::as_bytes(std::span<const float>(reflection_lens)) :
                std::span<const std::byte>(bytes);
            if(access.binding==53) require(private_reflection_lens(upload).has_value(),"valid reflection test constants");
            VkBuffer prepared{};require(batch.upload_uniform(upload,prepared)==VK_SUCCESS,"allocate alternate-eye test constant");
            const auto shared=batch.share(prepared);
            if(access.binding==53) require(std::ranges::equal(shared.uploaded_bytes(),upload),
                "reflection fixture must retain exact uploaded bytes");
            eye_uniforms.push_back({0,{access.buffer,access.allocation,access.buffer_generation,access.allocation_generation,
                access.offset,access.range,access.allocation_offset},{access.binding,0,prepared,access.range,shared}});
        }
        auto wrong=eye_uniforms;wrong[0].original.offset+=256;
        require(!pair.prepare_pending_reflection(eye,resources,*permit,replacement,wrong),
            "do not static-bind a different dynamic slice");
        require(pair.prepare_pending_reflection(eye,resources,*permit,replacement,eye_uniforms),
            "build and use a separate legal descriptor and pipeline layout");
        require(mixed_buffers[0].offset==256 && mixed_buffers[1].offset==256 &&
            std::ranges::all_of(std::span(mixed_buffers).subspan(2),[](const auto& b){return b.buffer && !b.offset;}) &&
            mixed_buffers[2].range==4096 && mixed_buffers[3].range==192 && mixed_buffers[4].range==4096,
            "native storage operands kept; each replacement UBO is static at offset zero");
    };
    if(!hybrid) require(set && pair.prepare_reflection(eye,call,*set,*desc,f.pipeline,native_fragment,source,replacement,{&b53,1}),
        "prepare the replacement from the exact pending reflection draw");
    if(hybrid) resources.complete_submission(submit,VK_SUCCESS);
    require(pair.record_seed(eye,7,barrier,clear_mask),"clear the private validity image before use");
    private_cb=batch.begin_owned(queue,7);
    for(const auto* scope:{&world,&middle}) {
        VkCommandBufferInheritanceInfo inherit{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        inherit.renderPass=scope->render_pass;inherit.framebuffer=scope->framebuffer;
        const auto child=pair.begin_writer_secondary(eye,*scope,7,inherit);
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.renderPass=scope->render_pass;info.framebuffer=scope->framebuffer;info.renderArea=scope->area;
        require(child && batch.end_owned(child) && pair.record_writer_pass(eye,*scope,private_cb,info,{&child,1},
            {packed_begin_pass,packed_execute,packed_end_pass,packed_barrier}),"stage the two preceding private scopes");
    }
    require(batch.end_owned(private_cb),"earlier writer primary closes before mixed recording");
    if(hybrid) {
        submit=resources.prepare_submission(queue,7,{&submit_info,1},{});
        permit=resources.pending_reflection_primary(*submit,0,0);
        require(bool(permit),"resolve the reflection set only when its later submit is pending");
        prepare_hybrid();
    }
    trace.source=&permit->recording();trace.mask=pair.image().image();trace.original_zone=f.image.image;
    std::vector<PackedZone::EyeBuffer> auxiliary_buffers;
    constexpr std::array lens{0.007799999788f,0.01386666670f,0.f,0.f,5.f,5.f,5.f,5.f,
        1.001358e-5f,0.100001f,10000.f,2.538929939f};
    if(hybrid) for(size_t n=2;n<5;++n) for(const auto& access:permit->recording().calls[n].buffers) {
        if(access.binding!=53 && !(n==4 && access.binding==52)) continue;
        VkBuffer replacement_buffer{};
        const auto upload=n==4 ? std::span<const std::byte>(bytes).first(access.range) : std::as_bytes(std::span(lens)).first(access.range);
        require(batch.upload_uniform(upload,replacement_buffer)==VK_SUCCESS,"private tail UBO");
        auxiliary_buffers.push_back({0,{access.buffer,access.allocation,access.buffer_generation,access.allocation_generation,
            access.offset,access.range,access.allocation_offset},
            {access.binding,0,replacement_buffer,access.range,batch.share(replacement_buffer)}});
        trace.eye_buffers[n][access.binding-52]=replacement_buffer;
    }
    const PackedZone::AuxiliaryUniforms auxiliary{eye,auxiliary_buffers};
    const auto* tail=hybrid ? &auxiliary : nullptr;
    PackedZone::MixedCommands replay{{mixed_pipeline,mixed_set,mixed_draw,mixed_begin,mixed_end,mixed_barrier,{},mixed_vertices},mixed_dispatch,mixed_copy};
    if(hybrid) {replay.raster.viewport=mixed_viewport;replay.raster.scissor=mixed_scissor;}
    auto missing=replay;missing.dispatch=nullptr;
    auto wrong_eye=eye;++wrong_eye.camera.pose;
    const auto before=packed_commands.size();
    require(!pair.record_pending_reflection_primary(eye,resources,*permit,missing,tail) &&
        !pair.record_pending_reflection_primary(wrong_eye,resources,*permit,replay,tail) && packed_commands.size()==before,
        "reject missing tail command or wrong eye before recording");
    if(hybrid) {
        auto no_copy=replay;no_copy.copy=nullptr;
        R::CameraRecording discard;
        require(!pair.record_pending_reflection_primary(eye,resources,*permit,no_copy,tail,&discard) &&
            packed_commands.size()==before,"never forward a captured attachment alias without a copy command");
        auto wrong=auxiliary;wrong.eye=wrong_eye;
        auto partial=auxiliary;partial.buffers=partial.buffers.first(partial.buffers.size()-1);
        require(!pair.record_pending_reflection_primary(eye,resources,*permit,replay) &&
            !pair.record_pending_reflection_primary(eye,resources,*permit,replay,&wrong) &&
            !pair.record_pending_reflection_primary(eye,resources,*permit,replay,&partial) && packed_commands.size()==before,
            "no static reflection replay with missing, incomplete or wrong-eye auxiliary inputs");
    }
    resources.complete_submission(submit,VK_SUCCESS);
    require(!pair.record_pending_reflection_primary(eye,resources,*permit,replay,tail) && packed_commands.size()==before,
        "completed submission cannot authorize the replacement");
    submit=resources.prepare_submission(queue,7,{&submit_info,1},{});
    const auto pending=resources.pending_reflection_primary(*submit,0,0);
    require(bool(pending),"fresh pending instance of the same recording");
    R::CameraRecording effective;
    const auto reproduced=pair.record_pending_reflection_primary(eye,resources,*pending,replay,tail,hybrid ? &effective : nullptr);
    require(reproduced && reproduced==trace.command && reproduced!=root && trace.draws==4 && trace.dispatches==1 &&
        trace.streams==2 && trace.barriers==6 && !trace.inside,"record the entire mixed primary once");
    require(!pair.record_pending_reflection_primary(eye,resources,*pending,replay,tail) && !batch.seal(),
        "no duplicate replacement or unproven real submission");
    if(hybrid) {
        require(effective.generation && effective.calls.size()==5 && effective.barriers.size()==8 &&
            effective.render_passes.size()==8,"capture the effective mixed reflection primary including its final private barrier");
        const auto& composite=effective.calls[3];
        require(composite.sss_camera && composite.sss_camera->focal_y==lens[11] &&
            composite.sss_camera==effective.calls[2].sss_camera,
            "both submitted SSS draws attest their actual private lens upload");
        const auto sss=std::find_if(composite.images->begin(),composite.images->end(),[](const auto& i){return i.binding==5;});
        require(effective.transfers.size()==1 && trace.copies==1 &&
            effective.transfers[0].destination==trace.sss_snapshot && sss!=composite.images->end() &&
            sss->image.image==trace.sss_snapshot && effective.transfers[0].order<composite.order,
            "execution journal names the same snapshot the GPU actually reads");
        const auto& reflected=effective.calls.front();
        const auto mask=std::find_if(reflected.images->begin(),reflected.images->end(),[](const auto& i) {return i.binding==9;});
        require(reflected.reflection_lens && reflected.reflection_lens->far_plane==10000.f,
            "the emitted reflection journal keeps its exact private lens upload");
        require(reflected.packed_replay && reflected.pipeline==packed_reader &&
            reflected.draw_bindings->layout==mixed_private_layout && reflected.draw_bindings->sets[0].set==mixed_private_set &&
            mask!=reflected.images->end() && mask->image.image==trace.mask && mask->image.view==packed_view &&
            mask->image.format==VK_FORMAT_R8G8_UNORM && !mask->update_after_bind,
            "reflection journal resolves the sampled packed mask through the actual shadow layout");
        for(size_t n{};n<effective.calls.size();++n) {
            const auto& call=effective.calls[n];
            require(call.packed_replay && (n==4)==bool(call.dispatch),"retain inline and dispatch phases in original order");
            for(const auto& b:call.buffers) if(b.binding>=52 && b.binding<=54 && (n==0 || (n>=2 &&
                (b.binding==53 || (n==4 && b.binding==52))))) {
                const auto expected=n ? trace.eye_buffers[n][b.binding-52] : mixed_buffers[b.binding-50].buffer;
                require(b.buffer==expected && !b.offset && !b.update_after_bind,"effective input matches the emitted private UBO");
            }
        }
        const VkDescriptorImageInfo native{sampler,f.image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet update{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        update.dstSet=native_set;update.dstBinding=9;update.descriptorCount=1;
        update.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;update.pImageInfo=&native;
        resources.updated({&update,1},{});
        require(!resources.pending_reflection_snapshot(*pending) &&
            image_fake.descriptors.at(mixed_private_set).at({9,0}).imageView==packed_view &&
            image_fake.descriptors.at(native_set).at({9,0}).imageView==f.image.view,
            "native UAB changes expire the receipt without writing either descriptor set");
    }
    resources.complete_submission(submit,VK_SUCCESS);
}
