#include "FakePrivateCameraGpu.hpp"
#include "engine/PrivateCameraResources.hpp"

#include <chrono>
#include <fstream>
#include <future>

using namespace camera_gpu_test;
namespace {
std::vector<CameraDescriptorElements> copied_ranges;
std::promise<void>* copy_entered{};
std::shared_future<void> copy_continue;
VKAPI_ATTR void VKAPI_CALL tracked_update(VkDevice device,uint32_t wc,const VkWriteDescriptorSet* w,
    uint32_t cc,const VkCopyDescriptorSet* c) {
    if (copy_entered && cc) {copy_entered->set_value();copy_continue.wait();}
    update_sets(device,wc,w,cc,c);
    for (uint32_t i{};i<cc;++i) {
        copied_ranges.push_back({c[i].srcBinding,c[i].srcArrayElement,c[i].descriptorCount});
        for (uint32_t n{};n<c[i].descriptorCount;++n) {
            // Vulkan copies undefined descriptors too. The older common fake
            // deliberately models only initialized camera inputs.
            if (!fake.descriptors[c[i].srcSet].contains({c[i].srcBinding,c[i].srcArrayElement+n}))
                fake.descriptors[c[i].dstSet].erase({c[i].dstBinding,c[i].dstArrayElement+n});
        }
    }
}
PrivateCameraGpuDispatch api() {auto d=dispatch(true);d.update_sets=tracked_update;return d;}
std::vector<uint32_t> read(const char* name) {
    std::ifstream file(name,std::ios::binary|std::ios::ate);require(bool(file),"SPIR-V fixture exists");
    const auto bytes=static_cast<size_t>(file.tellg());require(bytes>=20 && bytes%4==0,"SPIR-V size");
    std::vector<uint32_t> words(bytes/4);file.seekg(0);
    require(bool(file.read(reinterpret_cast<char*>(words.data()),bytes)),"SPIR-V read");return words;
}
struct Fixture {
    PrivateCameraResources resources;
    PrivateCameraGpuBatch storage{api()}, batch{api()};
    VkDescriptorSetLayout layout=handle<VkDescriptorSetLayout>(501);
    VkDescriptorPool pool=handle<VkDescriptorPool>(502);
    VkDescriptorSet source=handle<VkDescriptorSet>(503);
    VkPipelineLayout pl=handle<VkPipelineLayout>(504);
    VkCommandBuffer command=handle<VkCommandBuffer>(505);
    VkBuffer input=handle<VkBuffer>(506),other=handle<VkBuffer>(507);
    PrivateCameraDescriptor clone;
    PrivateCameraSharedBuffer replacement;
    std::array<VkDescriptorSetLayoutBinding,3> bindings{{
        {53,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {70,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {71,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}}};
    Fixture(const std::vector<uint32_t>& code,bool mutable_other=true) {
        std::array<VkDescriptorBindingFlags,3> flags{VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
            mutable_other ? VkDescriptorBindingFlags{VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT} : 0U,VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT};
        VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        fi.bindingCount=3;fi.pBindingFlags=flags.data();
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;li.pNext=&fi;
        li.bindingCount=3;li.pBindings=bindings.data();resources.layout(layout,li);
        VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount=1;pi.pSetLayouts=&layout;resources.pipeline_layout(pl,pi);
        VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool_info.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;resources.pool(pool,pool_info);allocate_source();
        for (auto buffer:{input,other}) {
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=4096;
            bi.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;resources.buffer(buffer,bi);
            const auto memory=handle<VkDeviceMemory>(buffer==input?508:509);
            VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};mi.allocationSize=4096;
            resources.memory(memory,mi);resources.bind_memory(buffer,memory,0);
        }
        write(53,0,{{input,0,4096}});write(70,0,std::vector<VkDescriptorBufferInfo>(4,{other,0,64}));
        write(71,0,std::vector<VkDescriptorBufferInfo>(4,{other,64,64}));
        const auto module=handle<VkShaderModule>(510);const auto pipeline=handle<VkPipeline>(511);
        VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};si.codeSize=code.size()*4;si.pCode=code.data();resources.shader(module,si);
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;stage.module=module;stage.pName="main";
        resources.pipeline(pipeline,pl,VK_PIPELINE_BIND_POINT_COMPUTE,std::span(&stage,1),true);
        resources.commands(handle<VkCommandPool>(512),VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&command,1));
        resources.begin(command,VK_SUCCESS);resources.bind_pipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);bind();
        std::vector<std::byte> bytes(4096);PrivateCameraDescriptor input_clone;
        const std::array<CameraDescriptorElements,3> initialized{{{53,0,1},{70,0,4},{71,0,4}}};
        require(storage.clone(source,layout,bindings,initialized,53,0,{},bytes,VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,input_clone)==VK_SUCCESS,"private input allocation");
        replacement=storage.share(input_clone.buffer);
        const auto original=snapshot();const auto r=route();
        require(batch.clone_buffers(source,layout,bindings,initialized,{},std::span(&r,1),
            VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,clone)==VK_SUCCESS,"private combined clone");
        require(resources.register_descriptor_updates(original,clone,std::span(&r,1)),"explicit update registration");
        require(batch.seal(),"sealed batch keeps update lease");copied_ranges.clear();
    }
    ~Fixture() {batch.finish_device_shutdown(VK_SUCCESS);storage.finish_device_shutdown(VK_SUCCESS);}
    void allocate_source() {
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        a.descriptorPool=pool;a.descriptorSetCount=1;a.pSetLayouts=&layout;resources.allocated(a,std::span(&source,1));
    }
    void bind() {resources.bind(command,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,std::span(&source,1),{});}
    auto route() {return PrivateCameraBufferBinding{53,0,replacement.buffer(),4096,replacement};}
    auto snapshot() {
        const auto s=resources.bound_set(command,VK_PIPELINE_BIND_POINT_COMPUTE,0,true);
        require(s.has_value(),"current UAB snapshot, no implicit clone admission");return *s;
    }
    static std::vector<std::pair<uint32_t,uint32_t>> keys(uint32_t binding,uint32_t element,uint32_t count) {
        std::vector<std::pair<uint32_t,uint32_t>> result;
        for (uint32_t i{};i<count;++i) {
            result.emplace_back(binding,element++);if (binding!=53 && element==4) {++binding;element=0;}
        }
        return result;
    }
    void apply(std::span<const VkWriteDescriptorSet> writes,std::span<const VkCopyDescriptorSet> copies) {
        const auto guard=resources.lock();
        // Simulate the ONE original driver update first, including ordered
        // same-call copy dependencies, then invoke the production observer.
        for (const auto& w:writes) {
            const auto dst=keys(w.dstBinding,w.dstArrayElement,w.descriptorCount);
            for (size_t i{};i<dst.size();++i) fake.descriptors[w.dstSet][dst[i]]=w.pBufferInfo[i];
        }
        for (const auto& c:copies) {
            const auto sk=keys(c.srcBinding,c.srcArrayElement,c.descriptorCount),dk=keys(c.dstBinding,c.dstArrayElement,c.descriptorCount);
            const auto saved=fake.descriptors[c.srcSet];
            for (size_t i{};i<sk.size();++i) {
                if (saved.contains(sk[i])) fake.descriptors[c.dstSet][dk[i]]=saved.at(sk[i]);
                else fake.descriptors[c.dstSet].erase(dk[i]);
            }
        }
        resources.updated(writes,copies);
    }
    void write(uint32_t binding,uint32_t element,const std::vector<VkDescriptorBufferInfo>& infos) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w.dstSet=source;w.dstBinding=binding;w.dstArrayElement=element;
        w.descriptorCount=static_cast<uint32_t>(infos.size());w.descriptorType=binding==53?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo=infos.data();apply(std::span(&w,1),{});
    }
};
bool layout_snapshot(const std::vector<uint32_t>& code,VkDescriptorType dynamic_type,bool uab) {
    PrivateCameraResources resources;
    const auto layout=handle<VkDescriptorSetLayout>(801);
    const auto pool=handle<VkDescriptorPool>(802);
    const auto set=handle<VkDescriptorSet>(803);
    const auto pl=handle<VkPipelineLayout>(804);
    const auto command=handle<VkCommandBuffer>(805);
    const auto module=handle<VkShaderModule>(806);
    const auto pipeline=handle<VkPipeline>(807);
    std::array<VkDescriptorSetLayoutBinding,2> bindings{{
        {53,dynamic_type,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
        {70,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}}};
    std::array<VkDescriptorBindingFlags,2> flags{0,uab ? VkDescriptorBindingFlags{VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT} : 0U};
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    fi.bindingCount=2;fi.pBindingFlags=flags.data();
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    li.pNext=&fi;li.bindingCount=2;li.pBindings=bindings.data();resources.layout(layout,li);
    VkDescriptorPoolCreateInfo po{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    po.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;resources.pool(pool,po);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&layout;resources.allocated(ai,std::span(&set,1));
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount=1;pi.pSetLayouts=&layout;resources.pipeline_layout(pl,pi);
    VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    si.codeSize=code.size()*4;si.pCode=code.data();resources.shader(module,si);
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;stage.module=module;stage.pName="main";
    resources.pipeline(pipeline,pl,VK_PIPELINE_BIND_POINT_COMPUTE,std::span(&stage,1),true);
    resources.commands(handle<VkCommandPool>(808),VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&command,1));
    resources.begin(command,VK_SUCCESS);resources.bind_pipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    const uint32_t offset{};resources.bind(command,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,std::span(&set,1),std::span(&offset,1));
    // No draw/dispatch admission is attempted; this isolates layout validation.
    return resources.bound_set(command,VK_PIPELINE_BIND_POINT_COMPUTE,0,true).has_value();
}
}
int main(int argc,char** argv) {
    require(argc==2,"shader fixture argument");const auto words=read(argv[1]);
    for (const auto type:{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC}) {
        require(layout_snapshot(words,type,false),"ordinary dynamic descriptor remains supported in an UAB-capable pool");
        require(!layout_snapshot(words,type,true),"UAB anywhere in the layout excludes all dynamic buffer bindings");
    }
    {
        fake={};Fixture f(words);PrivateCameraGpuBatch extra{api()};PrivateCameraDescriptor clone;
        const auto source=f.snapshot();const auto route=f.route();
        require(extra.clone_buffers(f.source,f.layout,f.bindings,source.initialized,{},std::span(&route,1),
            VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,clone)==VK_SUCCESS,"independent exact-registration fixture");
        auto changed=route;changed.range/=2;
        require(!f.resources.register_descriptor_updates(source,clone,std::span(&changed,1)),"registration cannot narrow the real private range");
        changed=route;changed.binding=70;changed.range=64;
        require(!f.resources.register_descriptor_updates(source,clone,std::span(&changed,1)),"registration cannot protect a different element from the real clone");
        const std::array<PrivateCameraBufferBinding,2> extra_route{route,changed};
        require(!f.resources.register_descriptor_updates(source,clone,extra_route),"registration cannot invent another replacement");
        require(f.resources.register_descriptor_updates(source,clone,std::span(&route,1)),"actual clone registration still succeeds");
        for (const auto invalid:{CameraDescriptorElements{70,3,2},CameraDescriptorElements{71,UINT32_MAX,2},CameraDescriptorElements{90,0,1}})
            require(!clone.updates.copy_from(f.source,std::span(&invalid,1)),"lease rejects rollover, overflow and unknown bindings");
        extra.finish_device_shutdown(VK_SUCCESS);
    }
    {
        fake={};Fixture f(words);const auto before=f.snapshot();
        require(!f.resources.bound_set(f.command,VK_PIPELINE_BIND_POINT_COMPUTE,0),"default caller cannot clone mutable sets");
        f.write(70,1,{{f.other,128,64}});const auto after=f.snapshot();
        require(before.allocation_generation==after.allocation_generation && before.generation!=after.generation &&
            before.binding_generation==after.binding_generation,"UAB content change is not free/reallocate or a disturbed binding");
        require(!f.resources.descriptor_current(before,true) && f.resources.descriptor_updates_current(f.clone.updates,after),"old snapshot stale, live mirror current");
        require(copied_ranges.size()==1 && copied_ranges[0].binding==70 && copied_ranges[0].first_element==1 && copied_ranges[0].count==1,"only changed non-camera element copied");
        require(fake.descriptors[f.clone.set][{70,1}].offset==128 && fake.descriptors[f.clone.set][{53,0}].buffer==f.replacement.buffer(),"new original element, unchanged private camera");
        f.write(53,0,{{f.input,0,4096}});
        require(f.clone.updates.current() && copied_ranges.size()==1,"identical protected UAB update never overwrites private camera");
        const CameraDescriptorElements forbidden{53,0,1};require(!f.clone.updates.copy_from(f.source,std::span(&forbidden,1)),"lease itself forbids a protected copy");
        f.write(53,0,{{f.other,0,4096}});
        require(!f.clone.updates.current() && !f.batch.descriptors_current(),"changed camera identity rejects existing stereo receipt");
        f.write(70,0,{{f.other,192,64}});
        require(fake.descriptors[f.clone.set][{70,0}].offset==192,"rejected receipt does not freeze other bound descriptors");
    }
    {
        fake={};Fixture f(words);
        std::array<VkDescriptorBufferInfo,2> info{{{f.other,128,64},{f.other,256,64}}};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w.dstSet=f.source;w.dstBinding=70;
        w.descriptorCount=2;w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w.pBufferInfo=info.data();
        std::array<VkCopyDescriptorSet,2> copies{};
        for (auto& c:copies) {c={VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};c.srcSet=c.dstSet=f.source;c.descriptorCount=2;}
        copies[0].srcBinding=70;copies[0].dstBinding=71;
        copies[1].srcBinding=71;copies[1].dstBinding=70;copies[1].dstArrayElement=2;
        f.apply(std::span(&w,1),copies);
        require(fake.descriptors[f.clone.set][{70,2}].offset==128 && fake.descriptors[f.clone.set][{70,3}].offset==256 &&
            fake.descriptors[f.clone.set][{71,1}].offset==256,"whole original write/copy chain completes before any forwarding");
        f.write(70,2,std::vector<VkDescriptorBufferInfo>(5,{f.other,512,64}));
        require(fake.descriptors[f.clone.set][{71,2}].offset==512,"consecutive compatible binding rollover observed");
        VkDescriptorSet empty=handle<VkDescriptorSet>(520);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=f.pool;ai.descriptorSetCount=1;ai.pSetLayouts=&f.layout;
        f.resources.allocated(ai,std::span(&empty,1));
        VkCopyDescriptorSet c{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};c.srcSet=empty;c.dstSet=f.source;c.srcBinding=c.dstBinding=70;
        c.dstArrayElement=1;c.descriptorCount=1;f.apply({},std::span(&c,1));
        require(!fake.descriptors[f.clone.set].contains({70,1}) && f.clone.updates.current(),"undefined source must not leave stale initialized private data");
    }
    for (unsigned scenario{};scenario<8;++scenario) {
        fake={};Fixture f(words,scenario!=5);const auto before=f.snapshot();
        if (scenario==0) f.resources.freed(std::span(&f.source,1));
        if (scenario==1) f.resources.reset_pool(f.pool,false);
        if (scenario==2) f.resources.destroy_layout(f.layout);
        if (scenario==3) f.resources.reset();
        if (scenario==4) f.resources.unsupported();
        if (scenario==5) f.write(70,0,{{f.other,64,64}});
        if (scenario==6) f.resources.buffer({},VkBufferCreateInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO});
        if (scenario==7) f.resources.commands({},VK_COMMAND_BUFFER_LEVEL_PRIMARY,{});
        require(!f.clone.updates.current(),"reset/free/unsupported/ordinary bound update invalidates private receipt");
        if (scenario<=1) {
            f.allocate_source();f.write(53,0,{{f.input,0,4096}});f.write(70,0,{{f.other,64,64}});f.bind();
            require(f.snapshot().allocation_generation!=before.allocation_generation && copied_ranges.empty(),"same handle in new allocation cannot update retired-generation clones");
        }
    }
    {
        fake={};Fixture f(words);require(f.batch.track_submitted(handle<VkQueue>(600))==VK_SUCCESS,"owned GPU completion marker");
        f.batch.retire_recordings();require(f.batch.collect()==VK_NOT_READY,"pending submission retains descriptor pool");
        f.write(70,1,{{f.other,192,64}});require(f.clone.updates.current(),"registry survives end of recording while GPU pending");
        signal_all();require(f.batch.collect()==VK_SUCCESS,"completed retired pool collected");
        require(!f.clone.updates.set(),"collection closes update lease, even if CPU metadata retains it");
        const auto count=copied_ranges.size();f.write(70,0,{{f.other,256,64}});
        require(copied_ranges.size()==count,"no update sent to freed private pool");
    }
    {
        fake={};Fixture f(words);f.batch.retire_recordings();
        std::promise<void> entered,proceed;copy_entered=&entered;copy_continue=proceed.get_future().share();
        auto update=std::async(std::launch::async,[&]{f.write(70,0,{{f.other,512,64}});});
        entered.get_future().wait();
        auto retire=std::async(std::launch::async,[&]{return f.batch.collect();});
        require(retire.wait_for(std::chrono::milliseconds(30))==std::future_status::timeout,"private pool cannot retire during a descriptor copy");
        proceed.set_value();update.get();require(retire.get()==VK_SUCCESS,"retirement continues after copy returns");
        copy_entered=nullptr;copy_continue={};require(!f.clone.updates.set(),"concurrent retirement closes lease");
    }
    std::cout<<"Descriptor allocation/content, ordered forwarding, protected camera, ABA and concurrent retirement tests passed\n";
}
