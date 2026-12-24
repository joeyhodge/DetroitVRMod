// Included by PrivateCameraResourcesTests.cpp. Requires an archived pinned
// vertex/fragment pair; no game, GPU, or archived assets are part of CTest.
static void scene_zone_submit_test(const char* vertex,const char* fragment) {
    using R=PrivateCameraResources;
    using S=R::Submission::ZoneStatus;
    const auto read_words=[](const char* path) {
        std::ifstream in(path,std::ios::binary|std::ios::ate);
        check(bool(in) && in.tellg()>0 && uint64_t(in.tellg())%4==0,"read pinned shader");
        std::vector<uint32_t> out(size_t(in.tellg())/4);
        in.seekg(0);in.read(reinterpret_cast<char*>(out.data()),out.size()*4);
        check(bool(in),"complete shader");return out;
    };
    const auto vs=read_words(vertex), fs=read_words(fragment);
    const auto shader=reflect_quantic_camera_contract(fs);
    check(reflect_quantic_camera_contract(vs).scene_zone_vertex && shader.scene_zone_writer_slots==16 &&
        shader.scene_zone_object_bytes==320,"audited walking shader pair");
    for(unsigned scenario{};scenario<12;++scenario) {
        R r;r.enable_draw_journal();
        const auto cmd=h<VkCommandBuffer>(1);
        const auto cb=scenario==0 ? h<VkCommandBuffer>(78) : cmd;
        const auto queue=h<VkQueue>(2);
        const auto pool=h<VkDescriptorPool>(3);
        const auto pipeline_layout=h<VkPipelineLayout>(4);
        const auto graphics=h<VkPipeline>(5);
        const auto pass=h<VkRenderPass>(6);
        const auto framebuffer=h<VkFramebuffer>(7);
        const auto image_memory=h<VkDeviceMemory>(8);
        std::array layouts{h<VkDescriptorSetLayout>(10),h<VkDescriptorSetLayout>(11),h<VkDescriptorSetLayout>(80)};
        std::array sets{h<VkDescriptorSet>(12),h<VkDescriptorSet>(13),h<VkDescriptorSet>(81)};
        std::array bindings{VkDescriptorSetLayoutBinding{52,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_FRAGMENT_BIT},
            VkDescriptorSetLayoutBinding{33,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,3,VK_SHADER_STAGE_FRAGMENT_BIT}};
        for(size_t i{};i<layouts.size();++i) {
            VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            const VkDescriptorBindingFlags mutable_slot=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
            VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
            flags.bindingCount=1;flags.pBindingFlags=&mutable_slot;
            if(scenario==11 && i==1) {l.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;l.pNext=&flags;}
            if(i<bindings.size()) {l.bindingCount=1;l.pBindings=&bindings[i];}
            r.layout(layouts[i],l);
        }
        VkPipelineLayoutCreateInfo p{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        p.setLayoutCount=uint32_t(layouts.size());p.pSetLayouts=layouts.data();r.pipeline_layout(pipeline_layout,p);
        VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        if(scenario==11) pool_info.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        r.pool(pool,pool_info);
        VkDescriptorSetAllocateInfo s{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        s.descriptorPool=pool;s.descriptorSetCount=uint32_t(sets.size());s.pSetLayouts=layouts.data();r.allocated(s,sets);
        std::array<std::byte,4096> data{};
        constexpr auto host=VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        VkMemoryAllocateInfo m{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};m.allocationSize=data.size();
        std::array<VkBuffer,4> buffers{};
        std::array<VkDeviceMemory,4> allocations{};
        for(size_t i{};i<buffers.size();++i) {
            buffers[i]=h<VkBuffer>(20+i);allocations[i]=h<VkDeviceMemory>(30+i);
            VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            b.size=i==0 ? 1792 : 512;
            b.usage=i==0 ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT :
                i==3 ? VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            r.buffer(buffers[i],b);r.memory(allocations[i],m,host);r.bind_memory(buffers[i],allocations[i],0);
            if(scenario!=2 || i!=2) r.mapped(allocations[i],0,b.size,reinterpret_cast<uintptr_t>(
                data.data()+(i==0 ? 0 : 1792+(i-1)*512)));
        }
        const auto mesh=h<VkBuffer>(82),index=h<VkBuffer>(83);
        const auto mesh_memory=h<VkDeviceMemory>(84);
        r.memory(mesh_memory,m);
        VkBufferCreateInfo mesh_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        mesh_info.usage=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;mesh_info.size=256;
        r.buffer(mesh,mesh_info);r.bind_memory(mesh,mesh_memory,128);
        auto index_info=mesh_info;index_info.usage=VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        r.buffer(index,index_info);r.bind_memory(index,mesh_memory,512);
        const std::array desc{VkDescriptorBufferInfo{buffers[0],0,1536},VkDescriptorBufferInfo{buffers[1],0,320},
            VkDescriptorBufferInfo{buffers[2],0,scenario==7 ? 276ull : 320ull}};
        std::array<VkWriteDescriptorSet,2> writes{};
        for(size_t i{};i<writes.size();++i) {
            auto& w=writes[i];w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet=sets[i];w.dstBinding=bindings[i].binding;w.descriptorType=bindings[i].descriptorType;
            w.descriptorCount=i==0 ? 1 : 2;w.pBufferInfo=&desc[i];
        }
        r.updated(writes,{});
        std::array<VkPipelineShaderStageCreateInfo,2> stages{};
        for(size_t i{};i<stages.size();++i) {
            const auto& words=i==0 ? vs : fs;
            VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            sm.codeSize=words.size()*4;sm.pCode=words.data();
            stages[i].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[i].stage=i==0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[i].module=h<VkShaderModule>(40+i);stages[i].pName="main";r.shader(stages[i].module,sm);
        }
        r.pipeline(graphics,pipeline_layout,VK_PIPELINE_BIND_POINT_GRAPHICS,stages,true);
        std::array<VkPipelineColorBlendAttachmentState,5> blend{};
        blend[4].colorWriteMask=VK_COLOR_COMPONENT_R_BIT;
        blend[4].blendEnable=scenario==3;
        VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        color.attachmentCount=blend.size();color.pAttachments=blend.data();
        VkGraphicsPipelineCreateInfo graph{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};graph.pColorBlendState=&color;
        const VkVertexInputBindingDescription vb{2,12,VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription va{0,2,VK_FORMAT_R32G32B32_SFLOAT,0};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vi.vertexBindingDescriptionCount=vi.vertexAttributeDescriptionCount=1;
        vi.pVertexBindingDescriptions=&vb;vi.pVertexAttributeDescriptions=&va;graph.pVertexInputState=&vi;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount=vp.scissorCount=1;graph.pViewportState=&vp;
        constexpr std::array dynamic_states{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_DEPTH_BIAS,
            VK_DYNAMIC_STATE_BLEND_CONSTANTS,VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
            VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount=uint32_t(dynamic_states.size());ds.pDynamicStates=dynamic_states.data();graph.pDynamicState=&ds;
        constexpr std::array formats{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_B8G8R8A8_SRGB,
            VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_D32_SFLOAT_S8_UINT};
        std::array<VkAttachmentDescription,6> attachments{};
        std::array<VkAttachmentReference,6> refs{};
        std::array<VkImageView,6> views{};
        m.allocationSize=4096*formats.size();r.memory(image_memory,m);
        for(uint32_t i{};i<formats.size();++i) {
            const bool depth=i==5;
            VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            im.imageType=VK_IMAGE_TYPE_2D;im.format=formats[i];im.extent={16,16,1};
            im.mipLevels=1;im.arrayLayers=1;im.samples=VK_SAMPLE_COUNT_1_BIT;
            im.usage=depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if(i==4) im.usage|=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
            const auto image=h<VkImage>(50+i);r.image(image,im);r.bind_image_memory(image,image_memory,4096*i,4096);
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image=image;view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=im.format;
            view.subresourceRange={depth ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT) :
                VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),0,1,0,1};
            views[i]=h<VkImageView>(60+i);r.image_view(views[i],view);
            refs[i]={i,depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            attachments[i]={0,im.format,im.samples,VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,
                VK_ATTACHMENT_LOAD_OP_LOAD,VK_ATTACHMENT_STORE_OP_STORE,refs[i].layout,refs[i].layout};
        }
        VkSubpassDescription sub{};
        sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=5;sub.pColorAttachments=refs.data();
        sub.pDepthStencilAttachment=&refs.back();
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount=attachments.size();rp.pAttachments=attachments.data();rp.subpassCount=1;rp.pSubpasses=&sub;r.render_pass(pass,rp);
        const auto writer_template=h<VkRenderPass>(70);
        r.render_pass(writer_template,rp);
        graph.renderPass=writer_template;
        r.graphics_raster(graphics,graph);
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass=pass;fb.attachmentCount=views.size();fb.pAttachments=views.data();fb.width=16;fb.height=16;fb.layers=1;
        r.framebuffer(framebuffer,fb);
        r.commands(h<VkCommandPool>(9),VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&cmd,1));r.begin(cmd,VK_SUCCESS);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass=pass;begin.framebuffer=framebuffer;begin.renderArea={{0,0},{16,16}};r.begin_render_pass(cmd,begin);
        if(cb!=cmd) {
            r.commands(h<VkCommandPool>(85),VK_COMMAND_BUFFER_LEVEL_SECONDARY,std::span(&cb,1));
            VkCommandBufferInheritanceInfo inherit{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
            inherit.renderPass=pass;inherit.framebuffer=framebuffer;
            VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            b.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;b.pInheritanceInfo=&inherit;
            r.begin(cb,VK_SUCCESS,&b);
        }
        r.bind_pipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,graphics);
        const auto point=r.command_point(cb,VK_PIPELINE_BIND_POINT_GRAPHICS);
        if(scenario!=3) {
            check(point.has_value(),"recorded writer identity");
            auto exact=r.pipeline_graphics_pass(graphics,point->pipeline_generation);
            check(exact && exact->handle==writer_template && exact->handle!=begin.renderPass &&
                exact->attachments.size()==6 && exact->colors[4].attachment==4 &&
                !r.plain_graphics_pass(writer_template,exact->generation+1),"recover the native template, not the actual framebuffer pass");
        }
        const VkViewport viewport{0,16,16,-16,0,1};
        const VkRect2D scissor{{1,2},{15,14}};
        r.set_viewports(cb,0,std::span(&viewport,1));r.set_scissors(cb,0,std::span(&scissor,1));
        r.set_depth_bias(cb,1.f,2.f,3.f);
        std::array<float,4> constants{0.1f,0.25f,0.5f,1.f};
        r.set_blend_constants(cb,constants.data());constants={};
        for(auto state:{VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,VK_DYNAMIC_STATE_STENCIL_REFERENCE}) {
            r.set_stencil(cb,state,VK_STENCIL_FACE_FRONT_AND_BACK,93);
            r.set_stencil(cb,state,VK_STENCIL_FACE_BACK_BIT,129);
        }
        const VkDeviceSize vertex_offset=12;
        r.bind_vertices(cb,2,std::span(&mesh,1),std::span(&vertex_offset,1));
        r.bind_index(cb,index,32,VK_INDEX_TYPE_UINT16);
        const uint32_t dynamic=256;
        r.bind(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline_layout,0,sets,std::span(&dynamic,1));
        if(scenario==5 || scenario==6) {
            std::array<VkDrawIndexedIndirectCommand,2> args{{{0,1,0,0,0},{8,1,0,0,1}}};
            std::memcpy(data.data()+2816,args.data(),sizeof(args));
            r.shader_command(cb,R::ShaderCommand::DrawIndexedIndirect,true,true,{}, {},nullptr,{},
                R::RecordedCameraCommand::IndirectArguments{buffers[3],0,2,sizeof(args[0])});
        } else r.shader_command(cb,R::ShaderCommand::DrawIndexed,true,true,{}, {},nullptr,
            R::RecordedCameraCommand::IndexedArguments{8,1,0,0,scenario==4 ? 32u : 0u});
        if(cb!=cmd) {r.end(cb,VK_SUCCESS);r.executed(cmd,std::span(&cb,1));}
        if(scenario==8) {
            const VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT,4};
            const VkClearRect rect{{{0,0},{16,16}},0,1};
            r.clear_attachments(cmd,std::span(&attachment,1),std::span(&rect,1));
        }
        r.end_render_pass(cmd);r.end(cmd,VK_SUCCESS);
        // Host writes after recording must be read at submit, not cached at bind.
        const uint32_t selected=scenario==0 || scenario==3 || scenario==4 || scenario==5 || scenario==8 || scenario==9 ? 0u :
            scenario==10 ? 2u : 1u;
        std::memcpy(data.data()+dynamic+((scenario==5 || scenario==6) ? 2*48 : 0),&selected,sizeof(selected));
        const uint32_t one=1, marker=scenario==1 ? 255u : 0x3f7b4bec;
        std::memcpy(data.data()+1792+272,&one,sizeof(one));
        std::memcpy(data.data()+2304+272,&marker,sizeof(marker));
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};info.commandBufferCount=1;info.pCommandBuffers=&cmd;
        auto submission=r.prepare_submission(queue,0,std::span(&info,1),{},
            [](uintptr_t at,void* to,size_t n) noexcept {std::memcpy(to,reinterpret_cast<const void*>(at),n);return true;},true);
        constexpr std::array expected{S::DrawInputsObserved,S::SentinelCollision,S::UnprovenObjectBytes,S::UnknownWriter,
            S::UnprovenArguments,S::DrawInputsObserved,S::SentinelCollision,S::UnprovenObjectDescriptor,S::OtherWrite,
            S::DrawInputsObserved,S::UnprovenObjectDescriptor,S::UnprovenObjectDescriptor};
        if(submission && submission->zone_scopes.size()==1 && submission->zone_scopes[0].status!=expected[scenario])
            std::cerr<<"zone scenario "<<scenario<<" observed status "<<int(submission->zone_scopes[0].status)<<'\n';
        check(submission && submission->recordings_current && submission->zone_scopes.size()==1 &&
            submission->zone_scopes[0].status==expected[scenario],"pre-submit writer classification");
        if(expected[scenario]==S::DrawInputsObserved)
            check(submission->zone_scopes[0].ids.count()==1 && submission->zone_scopes[0].ids.test(1) &&
                submission->zone_scopes[0].rows==1,"inactive bindless element is not consulted");
        if(scenario==0 || scenario==5 || scenario==11) {
            const auto& e=submission->execution_order[1];
            check(e.kind==R::Submission::Execution::Kind::Shader && e.command==cb && e.primary==cmd &&
                e.primary_recording==submission->batches[0].commands[0].recording->generation &&
                bool(e.execute_event)==(cb!=cmd) && bool(e.inherited_scope)==(cb!=cmd),"exact executed draw and primary/secondary identity");
            const auto& draw=e.recording->calls[e.index].draw_bindings;
            check(draw && e.draw_bindings_current && draw->layout==pipeline_layout &&
                draw->index && draw->index->slice.buffer==index && draw->index->slice.offset==32 &&
                draw->index->type==VK_INDEX_TYPE_UINT16 && draw->vertices.size()==1 &&
                draw->vertices[0].binding==2 && draw->vertices[0].slice.buffer==mesh &&
                draw->vertices[0].slice.offset==vertex_offset,"record native indexed input exactly");
            check(draw->raster.viewports.size()==1 && draw->raster.viewports[0].height==-16.f &&
                draw->raster.scissors.size()==1 && draw->raster.scissors[0].offset.x==1 &&
                draw->raster.values.depth_bias==std::array{1.f,2.f,3.f} &&
                draw->raster.values.blend_constants==std::array{0.1f,0.25f,0.5f,1.f} &&
                draw->raster.values.stencil[0][0]==93 && draw->raster.values.stencil[0][1]==129 &&
                draw->raster.values.stencil[1][0]==93 && draw->raster.values.stencil[2][1]==129 &&
                draw->sets[0].offsets==std::vector<uint32_t>{dynamic} && draw->mutable_descriptors==(scenario==11),
                "immutable viewport, blend, bias, separate stencil faces and descriptor offsets");
            if(scenario==0) {
                const auto permit=r.pending_world_secondary(*submission,e.ordinal);
                check(permit && permit->draws().size()==1 && permit->first()==e.ordinal &&
                    permit->inheritance().framebuffer==framebuffer && permit->queue()==queue &&
                    r.pending_world_secondary_current(*permit),"mint only for the pending native secondary occurrence");
                const auto primary=r.pending_world_primary(*submission,0,0);
                check(primary && primary->original==cmd && primary->generation==e.primary_recording &&
                    primary->children.size()==1 && primary->children[0].first()==e.ordinal &&
                    primary->recording->render_passes.size()==2 && !r.pending_world_primary(*submission,0,1),
                    "preserve the whole selected root and the exact owned children");
                const auto set=r.pending_world_set(*permit,0,0);
                check(set && set->set==sets[0] && set->offsets==std::vector<uint32_t>{dynamic},
                    "reconstitute the exact immutable input set at the original submit");
                const R::Submission copy=*submission;
                check(!r.pending_world_secondary(copy,e.ordinal) && !r.pending_world_secondary(*submission,e.ordinal+1),
                    "copied or non-draw inputs cannot issue a pending permit");
                const R::Submission::Acquisition old_target{h<VkSwapchainKHR>(91),3,50,h<VkImage>(92),0};
                auto target=old_target;++target.sequence;
                const auto compute=h<VkQueue>(93);
                const auto signal=h<VkSemaphore>(94);
                const auto fence=h<VkFence>(95);
                const VkPipelineStageFlags wait_stage=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                VkSubmitInfo compute_submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                compute_submit.signalSemaphoreCount=1;compute_submit.pSignalSemaphores=&signal;
                VkSubmitInfo display_submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                display_submit.waitSemaphoreCount=1;display_submit.pWaitSemaphores=&signal;
                display_submit.pWaitDstStageMask=&wait_stage;
                check(!r.finish_draw_window(queue,&old_target).complete,"first Present anchors the journal");
                r.complete_submission(submission,VK_SUCCESS);
                check(!r.pending_world_secondary_current(*permit) && !r.pending_world_set(*permit,0,0),
                    "after the original submit, the permit cannot replay a logged frame");
                auto gap=r.prepare_submission(compute,2,std::span(&compute_submit,1),{});
                r.complete_submission(gap,VK_SUCCESS);
                auto display=r.prepare_submission(queue,0,std::span(&display_submit,1),fence);
                display->acquisitions_complete=true;display->acquisitions={target};
                r.complete_submission(display,VK_SUCCESS);
                const auto window=r.finish_draw_window(queue,&target);
                check(window.complete && window.calls==std::vector<std::shared_ptr<const R::Submission>>{submission,gap,display} &&
                    window.calls[1]->queue==compute && window.calls[1]->family==2 &&
                    window.calls[1]->batches[0].signals==std::vector<VkSemaphore>{signal} &&
                    window.calls[2]->fence==fence && window.calls[2]->batches[0].wait_stages==std::vector<VkPipelineStageFlags>{wait_stage},
                    "preserve every observed submit call, the intervening queue and actual synchronization arguments");
                auto lost=r.prepare_submission(compute,2,std::span(&compute_submit,1),{});
                r.complete_submission(lost,VK_ERROR_DEVICE_LOST);
                check(!r.finish_draw_window(queue,&target).complete,"failed submit prevents a complete window");
                r.destroy_buffer(index);r.buffer(index,index_info);r.bind_memory(index,mesh_memory,512);
                const auto reused=r.prepare_submission(queue,0,std::span(&info,1),{});
                check(reused && reused->recordings_current && !reused->execution_order[1].draw_bindings_current,
                    "do not reuse an old index buffer identity after the handle is recycled");
            }
        }
        if(scenario==9) {
            r.complete_submission(std::move(submission),VK_ERROR_DEVICE_LOST);
            check(r.last_submission() && r.last_submission()->zone_scopes.empty(),"failed submit drops the scope result");
        }
    }
    {
        PrivateCameraRasterState state;
        PrivateCameraRasterState::Pipeline dynamic;dynamic.valid=true;
        dynamic.dynamic[VK_DYNAMIC_STATE_STENCIL_REFERENCE]=true;
        state.stencil(VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_STENCIL_FACE_FRONT_BIT,6);
        check(!state.capture(dynamic),"missing stencil face cannot borrow a value");
        state.stencil(VK_DYNAMIC_STATE_STENCIL_REFERENCE,VK_STENCIL_FACE_BACK_BIT,7);
        state.bound(dynamic);
        check(state.capture(dynamic).has_value(),"dynamic pipeline retains the current two faces");
        auto baked=dynamic;baked.dynamic.reset();
        state.bound(baked);state.bound(dynamic);
        check(!state.capture(dynamic),"static pipeline invalidates old dynamic values");
    }
    std::cout<<"12 pre-submit scene-zone cases passed\n";
}
