#include "FakePrivateCameraGpu.hpp"
#include "engine/PrivateCameraConsumers.hpp"

#include <algorithm>
#include <fstream>
#include <tuple>

using namespace camera_gpu_test;
namespace {
VkDescriptorSet bound{};
uint32_t bind_calls{};
std::vector<VkBufferMemoryBarrier> private_barriers;
VKAPI_ATTR void VKAPI_CALL record_barrier(VkCommandBuffer, VkPipelineStageFlags source, VkPipelineStageFlags destination,
    VkDependencyFlags flags, uint32_t memory_count, const VkMemoryBarrier*, uint32_t count,
    const VkBufferMemoryBarrier* buffers, uint32_t image_count, const VkImageMemoryBarrier*) {
    require(source==VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && destination==VK_PIPELINE_STAGE_VERTEX_SHADER_BIT &&
        !flags && !memory_count && !image_count && count,"exact original stage scope, no new image or global barrier");
    private_barriers.assign(buffers,buffers+count);
}
VKAPI_ATTR void VKAPI_CALL bind_sets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout,
    uint32_t first, uint32_t count, const VkDescriptorSet* sets, uint32_t, const uint32_t*) {
    require(first==0 && count==1,"one combined set, not successively undoing bindings");bound=*sets;++bind_calls;
}
std::vector<uint32_t> read(const char* path) {
    std::ifstream f(path,std::ios::binary|std::ios::ate);require(bool(f),"compiled fixture exists");
    auto n=static_cast<size_t>(f.tellg());require(n && n%4==0,"SPIR-V extent");
    std::vector<uint32_t> result(n/4);f.seekg(0);require(bool(f.read(reinterpret_cast<char*>(result.data()),n)),"fixture read");return result;
}
CameraRenderReceipt camera() {
    CameraRenderReceipt r;
    r.pose.session_epoch=r.pose.space_epoch=r.pose.sequence=r.pair=r.engine_frame=r.camera_owner=r.camera_generation=1;
    r.pose.display_time=1000000000;
    r.pose.flags=XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT;
    for (auto& v:r.pose.views) {v={XR_TYPE_VIEW};v.pose.orientation.w=1;v.fov={-.8f,.8f,.8f,-.8f};}
    for (auto& v:r.pose.relative_poses) v.orientation.w=1;
    r.rendered_fov=r.pose.views[0].fov;return r;
}
constexpr PrivateCameraImageLineage::EyeState applied_eye{1,1,2,3,4,5};
struct Fixture {
    PrivateCameraResources resources;
    PrivateCameraRecordingOwner owner;
    PrivateCameraConsumers consumers;
    PrivateCameraGpuBatch source{dispatch(true)};
    VkCommandBuffer cmd=handle<VkCommandBuffer>(801);
    VkDescriptorSet set=handle<VkDescriptorSet>(802);
    VkDescriptorSetLayout layout=handle<VkDescriptorSetLayout>(803);
    VkPipelineLayout pl=handle<VkPipelineLayout>(804);
    VkPipeline writer=handle<VkPipeline>(805),reader=handle<VkPipeline>(806);
    VkDescriptorPool pool=handle<VkDescriptorPool>(807);
    VkCommandPool command_pool=handle<VkCommandPool>(808);
    std::array<VkDescriptorSetLayoutBinding,4> bindings{{
        {53,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {28,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {44,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {70,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}}};
    std::array<VkDeviceSize,4> sizes{4096,800,512,128};
    std::array<PrivateCameraSharedBuffer,3> replacements;
    uint64_t transaction{};
    Fixture(const std::vector<uint32_t>& a,const std::vector<uint32_t>& b,bool uab=false,bool applied=false) {
        std::array<VkDescriptorBindingFlags,4> flags{};if (uab) flags[3]=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
        VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        fi.bindingCount=4;fi.pBindingFlags=flags.data();
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount=bindings.size();li.pBindings=bindings.data();if(uab){li.pNext=&fi;li.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;}
        resources.layout(layout,li);
        VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};pi.setLayoutCount=1;pi.pSetLayouts=&layout;
        resources.pipeline_layout(pl,pi);
        VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};if(uab)pci.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        resources.pool(pool,pci);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&layout;
        resources.allocated(ai,std::span(&set,1));
        for (size_t i{};i<sizes.size();++i) {
            auto buffer=handle<VkBuffer>(820+i);auto memory=handle<VkDeviceMemory>(830+i);
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=sizes[i];
            bi.usage=i?VK_BUFFER_USAGE_STORAGE_BUFFER_BIT:VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;resources.buffer(buffer,bi);
            VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};mi.allocationSize=sizes[i];resources.memory(memory,mi);
            resources.bind_memory(buffer,memory,0);
            VkDescriptorBufferInfo info{buffer,0,sizes[i]};fake.descriptors[set][{bindings[i].binding,0}]=info;
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w.dstSet=set;w.dstBinding=bindings[i].binding;
            w.descriptorType=bindings[i].descriptorType;w.descriptorCount=1;w.pBufferInfo=&info;resources.updated(std::span(&w,1),{});
            if (i<2) {
                std::vector<std::byte> bytes(sizes[i]);auto pointer=0x100000+i*0x10000;
                resources.mapped(memory,0,VK_WHOLE_SIZE,pointer);
                require(resources.cpu_upload({50+i,buffer,0,pointer,bytes}),"controlled native-style CPU fixture");
            } else if(i==2) {
                VkBuffer output{};require(source.storage(sizes[i],output)==VK_SUCCESS,"private GPU output");replacements[i]=source.share(output);
            }
        }
        for (size_t i{};i<2;++i) {
            std::vector<std::byte> bytes(sizes[i]);PrivateCameraDescriptor clone;
            std::array<CameraDescriptorElements,4> initialized{{{53,0,1},{28,0,1},{44,0,1},{70,0,1}}};
            require(source.clone(set,layout,bindings,initialized,bindings[i].binding,0,{},bytes,pci.flags,clone)==VK_SUCCESS,"private CPU input");
            replacements[i]=source.share(clone.buffer);
        }
        for (auto [words,pipeline,module] : {std::tuple{&a,writer,handle<VkShaderModule>(850)},std::tuple{&b,reader,handle<VkShaderModule>(851)}}) {
            VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};si.codeSize=words->size()*4;si.pCode=words->data();resources.shader(module,si);
            VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;stage.module=module;stage.pName="main";
            resources.pipeline(pipeline,pl,VK_PIPELINE_BIND_POINT_COMPUTE,std::span(&stage,1),true);
        }
        resources.commands(command_pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&cmd,1));resources.begin(cmd,VK_SUCCESS);
        owner.allocated(command_pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&cmd,1));owner.began(cmd,0,VK_SUCCESS);
        resources.bind(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,std::span(&set,1),{});
        resources.bind_pipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,writer);bound=set;bind_calls=0;private_barriers.clear();
        transaction=owner.begin_stream(camera(),applied ? applied_eye : PrivateCameraImageLineage::EyeState{});
        require(transaction!=0,"unsealed source transaction");
    }
    std::vector<PrivateCameraConsumers::Route> routes(bool mutable_snapshot=false) {
        std::vector<PrivateCameraConsumers::Route> routes;
        const auto buffers=resources.buffer_accesses(cmd,VK_PIPELINE_BIND_POINT_COMPUTE);require(buffers.has_value(),"actual buffer contracts");
        const auto cp=resources.command_point(cmd,VK_PIPELINE_BIND_POINT_COMPUTE);
        for (const auto& b:*buffers) if(b.camera_role) {
            const size_t index=b.binding==53?0:b.binding==28?1:2;
            PrivateCameraConsumers::Route route{{b.buffer,b.allocation,b.buffer_generation,b.allocation_generation,b.offset,b.range,b.allocation_offset},replacements[index],*b.camera_role};
            if(index<2) {
                const auto cpu=resources.resolve(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,b.set,b.binding,b.element,mutable_snapshot);
                if (!cpu) return {};
                route.contents=cpu->generation.contents;route.producer=cpu->producer;
            } else {route.writer=writer;route.writer_generation=cp->pipeline_generation;}
            routes.push_back(std::move(route));
        }
        return routes;
    }
    bool activate() { return consumers.activate(owner,dispatch(true),transaction,routes()); }
    auto before() {return consumers.before(resources,owner,cmd,VK_PIPELINE_BIND_POINT_COMPUTE,bind_sets);}
    void recorded() {resources.shader_command(cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);}
    bool barrier(VkBufferMemoryBarrier buffer) {
        resources.pipeline_barrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,0,{},std::span(&buffer,1),{});
        return consumers.mirror_barriers(resources,owner,cmd,record_barrier);
    }
    ~Fixture() {consumers.reset(owner);signal_all();owner.finish_device_shutdown(VK_SUCCESS);source.finish_device_shutdown(VK_SUCCESS);}
};
}

int main(int argc,char** argv) {
    require(argc==3,"producer and consumer SPIR-V supplied");const auto a=read(argv[1]),b=read(argv[2]);
    {
        fake={};Fixture f(a,b,true);const auto routes=f.routes(true);
        require(f.consumers.activate(f.owner,dispatch(true),f.transaction,routes),"explicit complete fixture enables mutable-set connector");
        auto scope=f.before();require(bool(scope),"UAB producer redirected with a registered lease");const auto producer=bound;
        f.recorded();require(scope->recorded(),"UAB producer recorded");scope.reset();
        const auto update=[&](VkDeviceSize offset) {
            VkDescriptorBufferInfo info{handle<VkBuffer>(823),offset,16};
            fake.descriptors[f.set][{70,0}]=info;
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w.dstSet=f.set;w.dstBinding=70;
            w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w.descriptorCount=1;w.pBufferInfo=&info;
            f.resources.updated(std::span(&w,1),{});
        };
        update(16);scope=f.before();require(bool(scope) && bound==producer,"non-camera UAB change reuses the synchronized clone, not another allocation");
        f.recorded();require(scope->recorded(),"reused producer recorded");scope.reset();
        f.resources.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,f.reader);
        scope=f.before();require(bool(scope),"UAB generated consumer redirected");const auto consumer=bound;
        f.recorded();require(scope->recorded(),"UAB consumer recorded");scope.reset();
        require(f.consumers.finish(f.owner,f.transaction).has_value() && !f.consumers.active(),"finished stream clears only recording cache");
        update(32);
        require(fake.descriptors[producer][{70,0}].offset==32 && fake.descriptors[consumer][{70,0}].offset==32,
            "both private descriptor leases still update after Consumers::finish");
        require(fake.descriptors[producer][{28,0}].buffer==f.replacements[1].buffer() &&
            fake.descriptors[consumer][{44,0}].buffer==f.replacements[2].buffer(),"all private camera-family bindings preserved");
        f.resources.end(f.cmd,VK_SUCCESS);f.owner.ended(f.cmd,VK_SUCCESS);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&f.cmd;
        const auto current=f.resources.prepare_submission(handle<VkQueue>(9),0,std::span(&submit,1),{});
        require(current && current->recordings_current,"finished UAB recordings remain valid after non-camera updates");
        VkDescriptorBufferInfo changed_camera{handle<VkBuffer>(820),16,4080};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet=f.set;write.dstBinding=53;write.descriptorCount=1;
        write.descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;write.pBufferInfo=&changed_camera;
        f.resources.updated(std::span(&write,1),{});
        const auto rejected=f.resources.prepare_submission(handle<VkQueue>(9),0,std::span(&submit,1),{});
        require(rejected && !rejected->recordings_current && rejected->execution_order.empty(),
            "a protected change invalidates even previously cached ended recordings before submission");
    }
    for (unsigned scenario{};scenario<9;++scenario) {
        fake={};Fixture f(a,b);auto routes=f.routes();
        require(routes.size()==3,"three distinct camera routes");
        const auto pass=std::find_if(routes.begin(),routes.end(),[](const auto& r){return r.role==QuanticCameraBufferRole::PassCamera;});
        auto late=*pass;routes.erase(pass);
        require(f.consumers.activate(f.owner,dispatch(true),f.transaction,routes),"viewport/output begin before direct uploads arrive");
        if(scenario==1) {
            require(!f.consumers.extend(f.owner,f.transaction+1,std::span(&late,1)) && f.consumers.active(),"another transaction cannot append to this stream");
        }
        if(scenario==2) {late.original.memory_offset=routes[0].original.memory_offset;late.original.allocation=routes[0].original.allocation;late.original.allocation_generation=routes[0].original.allocation_generation;}
        if(scenario==3) {late.replacement=routes[0].replacement;late.original.size=late.replacement.size();}
        const auto extended=f.consumers.extend(f.owner,f.transaction,std::span(&late,1));
        if(scenario==2 || scenario==3) {require(!extended && !f.consumers.active() && bind_calls==0,"overlap/shared replacement rejects atomically");continue;}
        require(extended,"late immutable pass retained before any bind");
        auto scope=f.before();require(bool(scope),"producer consumes all prepared inputs");const auto old_set=bound;
        f.recorded();require(scope->recorded(),"producer recorded");scope.reset();
        if(scenario==4) {
            require(!f.consumers.finish(f.owner,f.transaction) && !f.consumers.active(),"producer only is not complete consumer coverage");continue;
        }
        auto storage=std::make_unique<PrivateCameraGpuBatch>(dispatch(true));
        std::vector<std::byte> bytes(4096,std::byte{1});PrivateCameraDescriptor replacement;
        std::array<CameraDescriptorElements,4> initialized{{{53,0,1},{28,0,1},{44,0,1},{70,0,1}}};
        require(storage->clone(f.set,f.layout,f.bindings,initialized,53,0,{},bytes,0,replacement)==VK_SUCCESS,"new CPU publication storage");
        require(f.resources.cpu_upload({99,handle<VkBuffer>(820),0,0x100000,bytes}),"later native upload");
        const auto cpu=f.resources.resolve(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,0,53,0);require(bool(cpu),"latest CPU publication resolves");
        const auto previous_contents=late.contents;
        late.replacement=storage->share(replacement.buffer);late.contents=cpu->generation.contents;late.producer=cpu->producer;
        if(scenario==5) late.contents=previous_contents;
        if(scenario==6) --late.original.size;
        if(scenario==7) late.role=QuanticCameraBufferRole::ViewportInput;
        if(scenario==8) {
            auto output=routes.back();output.replacement=late.replacement;output.original.size=4096;
            require(!f.consumers.extend(f.owner,f.transaction,std::span(&output,1)),"generated output cannot be version replaced mid-recording");continue;
        }
        const auto replaced=f.consumers.extend(f.owner,f.transaction,std::span(&late,1));
        if(scenario>=5) {require(!replaced && !f.consumers.active(),"stale/partial/role-changing version rejects");continue;}
        require(replaced,"new exact CPU interval supersedes future binds");
        f.resources.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,f.reader);
        scope=f.before();require(bool(scope),"later direct consumer redirected");const auto new_set=bound;
        require(new_set!=old_set && fake.descriptors[new_set][{53,0}].buffer==late.replacement.buffer() &&
            fake.descriptors[old_set][{53,0}].buffer==f.replacements[0].buffer(),"old recording is unchanged, new clone sees new bytes");
        f.recorded();require(scope->recorded(),"consumer recorded");scope.reset();
        const auto complete=f.consumers.finish(f.owner,f.transaction);
        require(complete && complete->size()==2 && !f.consumers.active() && f.owner.stream_camera(f.transaction),"close consumed members without abandoning pending output proof");
        require(!f.consumers.finish(f.owner,f.transaction),"close is one-shot");
        storage->finish_device_shutdown(VK_SUCCESS);
    }
    for (unsigned scenario{};scenario<8;++scenario) {
        fake={};Fixture f(a,b,scenario==1);
        const bool activated=f.activate();
        if (scenario==1) {
            require(!activated && !f.consumers.active() && bind_calls==0,"mutable source layout cannot supply immutable CPU proof");
            continue;
        }
        require(activated,"explicit fixture route activation");
        if (scenario==2) f.resources.cpu_write_pointer(0x100000,4096);
        if (scenario==3) {f.resources.reset_command(f.cmd);f.owner.reset(f.cmd);}
        if (scenario==4) {f.resources.destroy_buffer(handle<VkBuffer>(822));}
        auto scope=f.before();
        if (scenario>=1 && scenario<=4) {require(!scope && !f.consumers.active() && bind_calls==0,"stale/UAB/ABA rejects before bind");continue;}
        require(bool(scope) && bound!=f.set && bind_calls==1,"producer is actually redirected");
        const auto producer_set=bound;
        require(fake.descriptors[bound][{28,0}].buffer==f.replacements[1].buffer() &&
            fake.descriptors[bound][{44,0}].buffer==f.replacements[2].buffer() &&
            fake.descriptors[bound][{53,0}].buffer==f.replacements[0].buffer(),"all replacements in one clone");
        require(fake.descriptors[bound][{70,0}].buffer==handle<VkBuffer>(823),"non-camera output unchanged");
        f.recorded();if(scenario!=5) require(scope->recorded(),"original producer consumption annotated");scope.reset();
        require(bound==f.set && bind_calls==2,"original bindings restored");
        if(scenario==5) {require(!f.consumers.active(),"unconfirmed original call abandons stream");continue;}
        f.resources.potential_shader_writes(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE);
        VkBufferMemoryBarrier dependency{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        dependency.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;dependency.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        dependency.srcQueueFamilyIndex=dependency.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        dependency.buffer=handle<VkBuffer>(822);dependency.size=VK_WHOLE_SIZE;
        require(f.barrier(dependency) && private_barriers.size()==1 && private_barriers[0].buffer==f.replacements[2].buffer() &&
            private_barriers[0].size==512,"actual private output receives the producer-to-consumer buffer dependency");
        if(scenario==6) { // The same input buffer is overwritten by a different native producer.
            std::vector<std::byte> bytes(4096);require(f.resources.cpu_upload({99,handle<VkBuffer>(820),0,0x100000,bytes}),"new CPU version");
        }
        f.resources.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,f.reader);
        scope=f.before();
        if(scenario==6) {require(!scope && !f.consumers.active(),"no stale CPU source used by later direct consumer");continue;}
        require(bool(scope) && bound!=f.set && bound!=producer_set,"consumer gets its own descriptor, same output allocation");
        require(fake.descriptors[bound][{44,0}].buffer==f.replacements[2].buffer(),"consumer follows private generated output");
        f.recorded();require(scope->recorded(),"original consumer annotated");scope.reset();
        const auto calls=bind_calls;scope=f.before();require(bool(scope),"cached compound clone reused");
        f.recorded();require(scope->recorded(),"repeat original consumer");scope.reset();require(bind_calls==calls+2,"one bind and one restore");
        f.resources.end(f.cmd,VK_SUCCESS);f.owner.ended(f.cmd,VK_SUCCESS);
        const auto captured=f.resources.recorded_camera_commands(f.cmd);
        require(captured && captured->calls.size()==3 && captured->calls[0].redirections.size()==1 &&
            captured->calls[1].redirections[0].replacements.size()==2,"actual consumed private bindings retained in recording");
        f.owner.submitted(handle<VkQueue>(9),std::span(&f.cmd,1),VK_SUCCESS);
        require(fake.submit_calls==1,"single shared tail fence, no repeated game submission");
        require(f.owner.take_present_frame(handle<VkQueue>(9),12,1,1,13,0).status==PrivateCameraRecordingOwner::PresentStatus::Rejected,
            "redirection alone cannot issue a stereo/final-image receipt");
    }
    for (unsigned scenario{};scenario<6;++scenario) {
        fake={};Fixture f(a,b);require(f.activate(),"barrier-only route setup");
        VkBufferMemoryBarrier d{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        d.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;d.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        d.srcQueueFamilyIndex=d.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        d.buffer=handle<VkBuffer>(822);d.offset=64;d.size=128;
        if (scenario==1) d.dstQueueFamilyIndex=1;
        if (scenario==2) f.resources.destroy_buffer(d.buffer);
        if (scenario==3) d.pNext=&d;
        if (scenario==4) {d.buffer=handle<VkBuffer>(823);d.offset=0;d.size=64;} // Not camera data.
        if (scenario==5) {
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=512;bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            d.buffer=handle<VkBuffer>(888);f.resources.buffer(d.buffer,bi);f.resources.bind_memory(d.buffer,handle<VkDeviceMemory>(832),0);
        }
        const auto mirrored=f.barrier(d);
        if (scenario==1 || scenario==2 || scenario==3 || scenario==5) {
            require(!mirrored && private_barriers.empty() && !f.consumers.active(),"unproved ownership/stale resource/extension/alias cannot issue private barrier");
            continue;
        }
        require(mirrored,"eligible barrier handled");
        if (scenario==4) { require(private_barriers.empty(),"unrelated original barrier has no private mutation");continue; }
        require(private_barriers.size()==1 && private_barriers[0].offset==64 && private_barriers[0].size==128 &&
            private_barriers[0].srcAccessMask==d.srcAccessMask && private_barriers[0].dstAccessMask==d.dstAccessMask,
            "partial dependency is rebased exactly, never widened into guessed full visibility");
        const auto metadata=f.resources.last_barrier(f.cmd);
        require(metadata && metadata->private_buffers.size()==1 && metadata->private_buffers[0].original.buffer==d.buffer,
            "actual original/private dependency pair retained for final-image resolver");
        require(!f.owner.referenced(f.cmd,f.transaction,UINT32_MAX),"barrier lifetime retention is NOT a camera draw");
        f.resources.end(f.cmd,VK_SUCCESS);f.owner.ended(f.cmd,VK_SUCCESS);
        f.owner.submitted(handle<VkQueue>(9),std::span(&f.cmd,1),VK_SUCCESS);
        require(fake.submit_calls==1,"barrier-only command retains private allocation with actual completion marker");
        require(f.owner.take_present_frame(handle<VkQueue>(9),12,1,1,13,0).status==PrivateCameraRecordingOwner::PresentStatus::Rejected,
            "barriers alone cannot certify world camera consumption");
    }
    for (unsigned scenario{};scenario<50;++scenario) {
        fake={};Fixture f(a,b,false,scenario!=47);require(f.activate(),"post-submit fixture activated");
        const auto issue=[&](VkPipeline pipeline) {
            f.resources.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
            auto scope=f.before();require(bool(scope),"private call prepared");f.recorded();require(scope->recorded(),"private call recorded");
        };
        issue(f.writer);
        VkCommandBuffer producer{};
        if(scenario==30) {
            producer=f.cmd;f.resources.end(f.cmd,VK_SUCCESS);f.owner.ended(f.cmd,VK_SUCCESS);
            f.cmd=handle<VkCommandBuffer>(860);
            f.resources.commands(f.command_pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&f.cmd,1));
            f.owner.allocated(f.command_pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&f.cmd,1));
            f.resources.begin(f.cmd,VK_SUCCESS);f.owner.began(f.cmd,0,VK_SUCCESS);
            f.resources.bind(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,f.pl,0,std::span(&f.set,1),{});
        }
        issue(f.reader);
        if(scenario==48 || scenario==49) issue(f.reader);
        const auto swapchain=handle<VkSwapchainKHR>(900), source_swapchain=handle<VkSwapchainKHR>(901);
        const auto image=handle<VkImage>(902), input=handle<VkImage>(903);
        VkSwapchainCreateInfoKHR si{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        si.imageExtent={1920,1080};si.imageFormat=VK_FORMAT_B8G8R8A8_UNORM;si.imageArrayLayers=1;
        si.imageUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        f.resources.swapchain(swapchain,si);f.resources.swapchain_images(swapchain,std::span(&image,1),VK_SUCCESS);
        f.resources.swapchain(source_swapchain,si);f.resources.swapchain_images(source_swapchain,std::span(&input,1),VK_SUCCESS);
        VkImageCopy copy{};copy.srcSubresource=copy.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.extent={1920,1080,1};
        f.resources.copy_image(f.cmd,input,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,std::span(&copy,1));
        f.resources.end(f.cmd,VK_SUCCESS);f.owner.ended(f.cmd,VK_SUCCESS);
        require(!f.owner.scene_output(f.cmd,f.transaction),"no output event can be added to ended command buffer");
        const auto slice=f.resources.image_slice(image,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1});require(slice.has_value(),"real WSI inventory");
        std::array<VkSubmitInfo,2> batches{};for(auto& batch:batches) batch.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;
        batches[1].commandBufferCount=1;batches[1].pCommandBuffers=&f.cmd; // Not batch/call/owner counter equality.
        if(producer) {batches[0].commandBufferCount=1;batches[0].pCommandBuffers=&producer;}
        const auto queue=handle<VkQueue>(9);
        auto prepared=f.resources.prepare_submission(queue,0,batches,{});require(bool(prepared),"whole original call frozen");
        // Unit fixture for the pre-submit LayerState acquire snapshot. Its
        // live counterpart comes only from successful actual WSI acquires.
        prepared->acquisitions_complete=scenario!=24;
        if(scenario!=25) prepared->acquisitions.push_back({swapchain,111,222,image,0});
        if(scenario==26) prepared->acquisitions.push_back(prepared->acquisitions.front());
        if(scenario==27) ++prepared->acquisitions.front().sequence;
        if(scenario==28) ++prepared->acquisitions.front().generation;
        if(scenario==29) ++prepared->acquisitions.front().index;
        f.resources.complete_submission(std::move(prepared),scenario==1?VK_ERROR_DEVICE_LOST:VK_SUCCESS);
        if(scenario==2) f.owner.submitted(queue,std::span(&f.cmd,1),VK_SUCCESS); // Unjoined legacy submit is not new evidence.
        else f.owner.submitted_original(queue,batches,scenario==1?VK_ERROR_DEVICE_LOST:VK_SUCCESS,f.resources);
        if(scenario==30) require(fake.submit_calls==1,"all original batches share one retirement marker, not duplicate tail submits");
        const auto submitted=f.resources.last_submission();require(bool(submitted),"actual submission retained");
        const auto later=[&](bool write,VkQueue next_queue,VkResult result=VK_SUCCESS,unsigned mutation=0) {
            const auto command=handle<VkCommandBuffer>(910);
            f.resources.commands(f.command_pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&command,1));
            f.owner.allocated(f.command_pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&command,1));
            f.resources.begin(command,VK_SUCCESS);f.owner.began(command,0,VK_SUCCESS);
            if(write) f.resources.copy_image(command,input,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,std::span(&copy,1));
            if(mutation==1 || mutation==3) {
                const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
                f.resources.clear_image(command,mutation==3?input:image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,{},false,std::span(&range,1));
            } else if(mutation==2) {
                VkBufferImageCopy region{};region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.imageExtent={4,4,1};
                f.resources.buffer_to_image(command,handle<VkBuffer>(820),image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,std::span(&region,1));
            }
            f.resources.end(command,VK_SUCCESS);f.owner.ended(command,VK_SUCCESS);
            VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};info.commandBufferCount=1;info.pCommandBuffers=&command;
            auto snapshot=f.resources.prepare_submission(next_queue,0,std::span(&info,1),{});
            require(bool(snapshot),"subsequent original submit captured");
            snapshot->acquisitions_complete=true;
            snapshot->acquisitions.push_back({swapchain,111,222,image,0});
            f.resources.complete_submission(std::move(snapshot),result);
            f.owner.submitted_original(next_queue,std::span(&info,1),result,f.resources);
        };
        using L=PrivateCameraImageLineage;
        L::Link proof;
        // This fixture supplies a mock dependency resolver result. It tests
        // the receipt join, NOT actual image visibility or native culling.
        proof.camera={f.transaction,1,1,1,0,1,applied_eye};proof.target={900,111,222,902,0,slice->swapchain_generation};
        proof.resource={902,slice->image_generation,0,0,0,0,L::Kind::Image,1920,1080,44,900,slice->swapchain_generation,0};
        proof.version=10;proof.visibility_dependency=20;
        proof.members={{0,L::Route::Generated},{1,L::Route::Direct}};
        const std::array<uint32_t,2> members{0,1};
        for(const auto& e:submitted->execution_order) if(e.kind==PrivateCameraResources::Submission::Execution::Kind::Shader) {
            const auto& call=e.recording->calls[e.index];
            for(const auto& change:call.redirections)
                proof.producers.push_back({proof.members.at(change.member),{9,submitted->sequence,
                    reinterpret_cast<uintptr_t>(e.command),e.recording->generation,e.event,e.ordinal}});
        }
        std::sort(proof.producers.begin(),proof.producers.end());
        if(scenario==0 || scenario==48) {
            const auto exact=f.owner.submitted_eye(f.transaction);
            require(exact && exact->camera==proof.camera && exact->producers==proof.producers &&
                exact->producers.size()==(scenario==48 ? 3u : 2u),"actual submitted uses expose exact per-eye producers, including reused descriptors");
        }
        if(scenario==47) require(!f.owner.submitted_eye(f.transaction),"untyped recording cannot supply production eye evidence");
        if(!submitted->execution_order.empty()) {
            const auto& end=submitted->execution_order.back();
            proof.operation={9,submitted->sequence,static_cast<uint64_t>(reinterpret_cast<uintptr_t>(end.command)),
                end.recording->generation,end.event,end.ordinal};
        }
        if(scenario==3) ++proof.camera.source_generation;
        if(scenario==4) ++proof.camera.pose;
        if(scenario==5) proof.visibility_dependency=0;
        if(scenario==6) --proof.operation.execution;
        if(scenario==7) ++proof.operation.recording;
        if(scenario==8) proof.members.pop_back();
        if(scenario==9) ++proof.resource.swapchain_generation;
        if(scenario==10) {++proof.target.index;++proof.resource.image_index;}
        if(scenario==11) f.resources.destroy_swapchain(swapchain);
        if(scenario==12) {f.resources.reset_command(f.cmd);f.owner.reset(f.cmd);}
        if(scenario==13) f.owner.submitted_original(queue,batches,VK_SUCCESS,f.resources); // Duplicate original notification.
        if(scenario==14) proof.operation.submit=1; // Owner counter is not Resources call identity.
        if(scenario==15) {
            f.resources.destroy_swapchain(swapchain);f.resources.swapchain(swapchain,si);
            f.resources.swapchain_images(swapchain,std::span(&image,1),VK_SUCCESS);
        }
        if(scenario==16 || scenario==17) {
            f.resources.reset_command(f.cmd);f.owner.reset(f.cmd);
            later(false,scenario==16?queue:handle<VkQueue>(10));
        }
        if(scenario==18 || scenario==19 || scenario==22) {
            later(true,scenario==22?handle<VkQueue>(10):queue);
            if(scenario==19) {
                const auto latest=f.resources.last_submission();const auto& end=latest->execution_order.back();
                proof.operation={9,latest->sequence,static_cast<uint64_t>(reinterpret_cast<uintptr_t>(end.command)),
                    end.recording->generation,end.event,end.ordinal};
            }
        }
        if(scenario==21) later(false,queue,VK_ERROR_DEVICE_LOST);
        if(scenario==31) f.resources.unsupported();
        if(scenario==34 || scenario==36) later(false,queue,VK_SUCCESS,scenario==34?1:2);
        if(scenario==39) f.owner.invalidate_image_outputs();
        if(scenario==41) ++proof.camera.eye_state.applied_culling;
        if(scenario==42) ++proof.camera.eye_state.history_epoch;
        if(scenario==43) ++proof.camera.eye_state.cut;
        if(scenario==44) ++proof.producers.front().operation.recording;
        if(scenario==45) ++proof.producers.back().operation.execution;
        if(scenario==46) proof.producers.clear();
        if(scenario==49) proof.producers.pop_back(); // All member IDs remain, but one actual use is missing.
        if(scenario==19 || scenario==40) {
            signal_all(); // Camera consumers are complete before the output fence.
            if(scenario==40) fake.fail_submit=fake.submit_calls+1;
        }
        const bool completed=f.owner.finish_submitted_stream(f.transaction,f.resources,proof,members);
        require(completed==(scenario==0 || scenario==12 || scenario==16 || scenario==17 || scenario==19 || scenario==20 || scenario==23 || scenario==30 || scenario==32 || scenario==33 || scenario==35 || scenario==37 || scenario==38 || scenario==48),
            "only exact submitted generation/family/latest output can complete stream");
        if(completed) {
            require(!f.owner.finish_submitted_stream(f.transaction,f.resources,proof,members),"one immutable output per transaction");
            if(scenario==19) {
                using Status=PrivateCameraRecordingOwner::CompletionStatus;
                require(f.owner.completed_frame(f.transaction).status==Status::Pending,
                    "completed camera submissions do not certify the later WSI write");
                signal_all();
                require(f.owner.completed_frame(f.transaction).status==Status::Complete,
                    "history can observe completion only after the final output marker signals");
            }
            if(scenario==33 || scenario==35 || scenario==37 || scenario==38) {
                const auto retained=f.owner.retained_batches();
                if(scenario==38) f.owner.invalidate_image_outputs();
                else later(false,queue,VK_SUCCESS,scenario==33?1:scenario==35?2:3);
                require(f.owner.retained_batches()==retained,"output invalidation does not free recorded or in-flight private storage");
                require(f.owner.take_present_frame(queue,900,111,222,902,0).status==(scenario==37 ?
                    PrivateCameraRecordingOwner::PresentStatus::Ready : PrivateCameraRecordingOwner::PresentStatus::Rejected),
                    "post-seal clear/upload or lost observation rejects receipt; unrelated texture clear does not");
                continue;
            }
            if(scenario==32) {
                f.resources.unsupported();
                require(f.owner.take_present_frame(queue,900,111,222,902,0).status==PrivateCameraRecordingOwner::PresentStatus::Rejected,
                    "observation loss after output sealing invalidates the retained descriptor receipt before Present");
                continue;
            }
            if(scenario==20 || scenario==23) {
                later(scenario==20,queue,scenario==23?VK_ERROR_DEVICE_LOST:VK_SUCCESS);
                require(f.owner.take_present_frame(queue,900,111,222,902,0).status==PrivateCameraRecordingOwner::PresentStatus::Rejected,
                    "later WSI writes and submission failure invalidate even a sealed output receipt");
                continue;
            }
            const auto result=f.owner.take_present_frame(queue,900,111,222,902,0);
            require(result.status==PrivateCameraRecordingOwner::PresentStatus::Ready && result.receipt.submit_sequence==proof.operation.submit &&
                result.receipt.pose.sequence==1,"actual call identity and original pose reach present");
        }
        if(scenario==40) {
            require(f.owner.completed_frame(f.transaction).status==PrivateCameraRecordingOwner::CompletionStatus::Rejected,
                "failed final marker cannot certify completion");
            require(f.owner.take_present_frame(queue,900,111,222,902,0).status!=PrivateCameraRecordingOwner::PresentStatus::Ready,
                "failed final marker cannot issue an eye receipt");
        }
    }
    std::cout<<"Private consumer, WSI output join, post-submit reset and wrong-generation rejection tests passed\n";
}
