#include "FakePrivateCameraImages.hpp"

using namespace camera_gpu_test;
namespace {
constexpr std::array<VkDescriptorSetLayoutBinding,5> taa_layout{{
    {0,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
    {1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
    {2,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
    {7,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
    {52,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
}};
constexpr std::array<CameraDescriptorElements,5> taa_elements{{{0,0,1},{1,0,1},{2,0,1},{7,0,1},{52,0,1}}};
const auto source=handle<VkDescriptorSet>(30);
const auto taa_set_layout=handle<VkDescriptorSetLayout>(40);
const auto queue=handle<VkQueue>(5);
VkResult taa_clone(PrivateCameraGpuBatch& batch, PrivateCameraDescriptor& descriptor) {
    const std::array<std::byte,496> constants{};
    return batch.clone(source,taa_set_layout,taa_layout,taa_elements,52,0,{},constants,0,descriptor);
}
PrivateCameraSharedImage make_image(PrivateCameraGpuBatch& batch, VkFormat storage=VK_FORMAT_R16_SFLOAT,
    VkFormat sampled=VK_FORMAT_R16_SFLOAT) {
    PrivateCameraSharedImage image;
    require(batch.history_image({32,16},storage,sampled,image)==VK_SUCCESS,"private history image allocated");
    require(image.extent().width==32 && image.extent().height==16 && image.view(),"image identity");return image;
}
void finish(PrivateCameraGpuBatch& batch) {
    signal_all();batch.retire_recordings();require(batch.collect()==VK_SUCCESS,"batch completed");
}
void allocation_and_limits() {
    reset_images();const auto api=image_dispatch();PrivateCameraGpuBatch batch(api);
    auto color=make_image(batch,VK_FORMAT_R32_UINT,VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
    require(color.storage_format()==VK_FORMAT_R32_UINT &&
        color.sampled_format()==VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,"packed history format kept distinct");
    require(image_fake.images.at(color.image()).flags==VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,"mutable compatible view");
    auto other=make_image(batch);
    require(other.image()!=color.image(),"eye allocations do not alias");
    auto unchanged=color;
    require(batch.history_image({0,1},VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_SFLOAT,unchanged)!=VK_SUCCESS &&
        unchanged.image()==color.image(),"zero extent rejected transactionally");
    require(batch.history_image({8192,1},VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_SFLOAT,unchanged)!=VK_SUCCESS,"device extent enforced");
    require(batch.history_image({1,1},VK_FORMAT_R16_SFLOAT,VK_FORMAT_R32_UINT,unchanged)!=VK_SUCCESS,"reinterpretation rejected");
    image_fake.allocation_size=513ULL*1024*1024;
    require(batch.history_image({1,1},VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_SFLOAT,unchanged)==VK_ERROR_OUT_OF_DEVICE_MEMORY,
        "budget before allocation");image_fake.allocation_size=4096;
    for(int i=2;i<16;++i) make_image(batch);
    require(batch.history_image({1,1},VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_SFLOAT,unchanged)!=VK_SUCCESS,"image count bound");
    finish(batch);require(!color && !other && fake.memories.empty() && image_fake.views.empty(),"unretained handles invalidated");
    require(image_fake.allocations==image_fake.frees,"all images freed once");
}
void failures() {
    for(int stage=0;stage<4;++stage) {
        reset_images();auto api=image_dispatch();
        if(stage==0) image_fake.format_result=VK_ERROR_FORMAT_NOT_SUPPORTED;
        if(stage==1) image_fake.create_result=VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if(stage==2) image_fake.bind_result=VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if(stage==3) image_fake.view_result=VK_ERROR_OUT_OF_DEVICE_MEMORY;
        PrivateCameraGpuBatch batch(api);PrivateCameraSharedImage output;
        require(batch.history_image({32,16},VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_SFLOAT,output)!=VK_SUCCESS && !output,"allocation failed closed");
        require(image_fake.images.empty() && image_fake.views.empty() && fake.memories.empty(),"failed allocation cleaned");
    }
    reset_images();auto api=image_dispatch();api.memory_properties.memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    PrivateCameraGpuBatch batch(api);PrivateCameraSharedImage output;
    require(batch.history_image({32,16},VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_SFLOAT,output)==VK_ERROR_FEATURE_NOT_PRESENT,"requires local memory");
}
std::array<VkImageMemoryBarrier,4> zone_barriers{};
std::array<VkPipelineStageFlags,4> zone_stages{};
VkImageCopy zone_region{};
std::vector<int> zone_commands;
VkImage zone_src{},zone_dst{};
VKAPI_ATTR void VKAPI_CALL inspect_zone_barrier(VkCommandBuffer,VkPipelineStageFlags src,VkPipelineStageFlags dst,
    VkDependencyFlags flags,uint32_t mem_count,const VkMemoryBarrier*,uint32_t buf_count,const VkBufferMemoryBarrier*,
    uint32_t count,const VkImageMemoryBarrier* images) {
    require(!flags && !mem_count && !buf_count && count==2 && (zone_commands.empty() || zone_commands.size()==2),
        "exact pre/post seed barriers");
    const size_t start=zone_commands.size();
    std::copy_n(images,2,zone_barriers.begin()+start);
    zone_stages[start]=src;zone_stages[start+1]=dst;
    zone_commands.push_back(1);
}
VKAPI_ATTR void VKAPI_CALL inspect_zone_copy(VkCommandBuffer,VkImage src,VkImageLayout src_layout,
    VkImage dst,VkImageLayout dst_layout,uint32_t count,const VkImageCopy* region) {
    require(zone_commands==std::vector{1} && count==1 && src_layout==VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
        dst_layout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,"one exact copy between transitions");
    zone_region=*region;zone_src=src;zone_dst=dst;zone_commands.push_back(2);
}
void copy_scene_zone_seed() {
    reset_images();zone_commands.clear();
    const auto api=image_dispatch();
    PrivateCameraGpuBatch producer(api), consumer(api), foreign(api);
    PrivateCameraSharedImage previous,next,unowned,wrong_size;
    require(producer.scene_zone_image({32,16},previous)==VK_SUCCESS &&
        consumer.scene_zone_image({32,16},next)==VK_SUCCESS &&
        consumer.scene_zone_image({16,32},wrong_size)==VK_SUCCESS &&
        foreign.scene_zone_image({32,16},unowned)==VK_SUCCESS,"dedicated zone allocation");
    require(image_fake.images.at(next.image()).usage==PrivateCameraGpuBatch::scene_zone_usage &&
        next.allocation()->usage==PrivateCameraGpuBatch::scene_zone_usage &&
        image_fake.views.at(next.view()).format==VK_FORMAT_R8_UNORM &&
        consumer.history_image({32,16},VK_FORMAT_R8_UNORM,VK_FORMAT_R8_UNORM,unowned)==VK_ERROR_FORMAT_NOT_SUPPORTED,
        "typed R8 usage without broadening temporal history");
    const auto command=handle<VkCommandBuffer>(80);
    const auto record=[&](VkQueue q,const PrivateCameraSharedImage& output) {
        return consumer.copy_scene_zone_history(command,q,producer,previous,output,inspect_zone_barrier,inspect_zone_copy);
    };
    require(!record(queue,next) && producer.seal() && producer.poll_submitted()==VK_NOT_READY,
        "allocation and sealing alone are not a completed source");
    require(producer.submit(queue,0,nullptr,{})==VK_SUCCESS && !record(queue,next) && zone_commands.empty(),
        "do not block on or record past pending GPU work");
    signal_all();
    require(!record(handle<VkQueue>(6),next) && !record(queue,previous) && !record(queue,unowned) &&
        !record(queue,wrong_size) && zone_commands.empty(),"reject wrong queue/alias/owner/extent");
    require(record(queue,next) && !record(queue,next),"fresh destination seeded once");
    require(zone_commands==std::vector{1,2,1} && zone_src==previous.image() && zone_dst==next.image() &&
        zone_region.extent.width==32 && zone_region.extent.height==16 && zone_region.extent.depth==1 &&
        zone_region.srcSubresource.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT && zone_region.dstSubresource.layerCount==1 &&
        !zone_region.srcOffset.x && !zone_region.dstOffset.x,
        "copy only the full private mip/layer");
    require(zone_barriers[0].oldLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
        zone_barriers[1].oldLayout==VK_IMAGE_LAYOUT_UNDEFINED &&
        zone_barriers[2].newLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
        zone_barriers[3].newLayout==VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
        (zone_barriers[3].dstAccessMask&VK_ACCESS_COLOR_ATTACHMENT_READ_BIT) &&
        zone_stages[0]==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT &&
        zone_stages[1]==VK_PIPELINE_STAGE_TRANSFER_BIT && zone_stages[3]==VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        "restore source and make copy visible to the next color LOAD");
    finish(producer);require(bool(previous),"recording keeps the previous image alive");
    require(consumer.seal() && consumer.submit(queue,0,nullptr,{})==VK_SUCCESS,"only the exact queue submits");
    consumer.retire_recordings();require(consumer.collect()==VK_NOT_READY && previous && next,"copy fence keeps both images alive");
    finish(consumer);require(!previous && !next,"seed images released after command retirement and fence");
    finish(foreign);
}
void clone_history_and_lifetime() {
    reset_images();const auto api=image_dispatch();PrivateCameraGpuBatch producer(api), consumer(api), keeper(api);
    auto depth=make_image(producer), color=make_image(producer,VK_FORMAT_R32_UINT,VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
    auto speed=make_image(producer,VK_FORMAT_R16_UINT,VK_FORMAT_R16_UINT);
    std::array<PrivateCameraSharedImage,3> images{depth,color,speed};
    require(keeper.retain_images(images),"history keeper retains before producer retirement");
    for(auto binding:{0U,1U,2U,7U}) image_fake.descriptors[source][{binding,0}]={handle<VkSampler>(90),handle<VkImageView>(80+binding),VK_IMAGE_LAYOUT_GENERAL};
    fake.descriptors[source][{52,0}]={handle<VkBuffer>(50),256,496};
    PrivateCameraDescriptor descriptor;require(taa_clone(consumer,descriptor)==VK_SUCCESS,"TAA constants clone");
    std::array<PrivateCameraImageBinding,3> replacements{{{0,0,depth},{2,0,color},{7,0,speed}}};
    require(consumer.redirect_history_images(descriptor,replacements),"images and constants in same clone");
    require(image_fake.descriptors[descriptor.set][{2,0}].imageView==color.view() &&
        fake.descriptors[descriptor.set][{52,0}].buffer==descriptor.buffer,"both overrides preserved");
    require(image_fake.descriptors[source][{2,0}].imageView==handle<VkImageView>(82) &&
        fake.descriptors[source][{52,0}].buffer==handle<VkBuffer>(50),"game set untouched");
    require(image_fake.descriptors[descriptor.set][{1,0}].imageView==handle<VkImageView>(81),"current scene not redirected");
    const std::array<CameraDescriptorElements,1> overwrite{{{2,0,1}}}, current{{{1,0,1}}};
    require(!descriptor.updates.copy_from(source,overwrite),"late game history update blocked");
    require(descriptor.updates.copy_from(source,current),"unprotected current input may be mirrored");
    const std::array<PrivateCameraBufferBinding,1> buffers{{{52,0,descriptor.buffer,496,{}}}};
    require(!descriptor.updates.matches(source,taa_set_layout,buffers),"buffer-only cache cannot reuse image-specific clone");
    require(!consumer.redirect_history_images(descriptor,replacements),"immutable image replacement");
    require(producer.seal() && consumer.seal() && keeper.seal(),"batches sealed");
    require(producer.submit(queue,0,nullptr,{})==VK_SUCCESS && consumer.submit(queue,0,nullptr,{})==VK_SUCCESS,"fenced work");
    producer.retire_recordings();consumer.retire_recordings();
    require(producer.collect()==VK_NOT_READY && consumer.collect()==VK_NOT_READY && depth,"pending fence holds resources");
    finish(producer);finish(consumer);
    require(depth && color && speed && image_fake.images.size()==3,"history keeper survives all recordings");
    PrivateCameraGpuBatch next(api);require(next.retain_images(images),"next same-eye recording pins history");
    finish(keeper);require(bool(depth),"next recording keeps history alive");
    finish(next);require(!depth && !color && !speed,"last owner releases history storage");
}
void reject_stale_and_cross_queue() {
    reset_images();const auto api=image_dispatch();PrivateCameraGpuBatch producer(api), other(api);
    auto image=make_image(producer);const std::array<PrivateCameraSharedImage,1> images{image};
    require(other.retain_images(images),"shared image pinned");
    require(producer.seal() && other.seal(),"seal shared batches");
    require(producer.submit(queue,0,nullptr,{})==VK_SUCCESS,"claim exclusive queue");
    require(other.submit(handle<VkQueue>(6),0,nullptr,{})!=VK_SUCCESS,"no inferred cross-queue ownership");
    finish(producer);finish(other);PrivateCameraGpuBatch stale(api);
    require(!stale.retain_images(images),"retired external handle cannot resurrect");
    PrivateCameraGpuBatch live(api);auto fresh=make_image(live);PrivateCameraDescriptor descriptor;
    require(taa_clone(stale,descriptor)==VK_SUCCESS,"test descriptor");
    const std::array<PrivateCameraImageBinding,1> missing_sampler{{{1,0,fresh}}}, invalid_element{{{2,1,fresh}}};
    require(!stale.redirect_history_images(descriptor,missing_sampler),"combined sampler required");
    require(!stale.redirect_history_images(descriptor,invalid_element),"initialized element required");
    auto foreign_api=api;foreign_api.device=handle<VkDevice>(99);PrivateCameraGpuBatch foreign(foreign_api);
    const std::array<PrivateCameraSharedImage,1> fresh_images{fresh};
    require(!foreign.retain_images(fresh_images),"same VkDevice required");
    finish(live);finish(stale);
}
void lost_completion() {
    reset_images();const auto api=image_dispatch();PrivateCameraGpuBatch producer(api), consumer(api);
    auto image=make_image(producer);const std::array<PrivateCameraSharedImage,1> images{image};
    require(consumer.retain_images(images) && producer.seal() && consumer.seal(),"failure case prepared");
    fake.fail_submit=1;require(producer.submit(queue,0,nullptr,{})==VK_ERROR_DEVICE_LOST,"lost submission");
    require(!consumer.descriptors_current(),"lost shared contents cannot be reused");
    producer.retire_recordings();consumer.retire_recordings();
    require(producer.collect()==VK_ERROR_DEVICE_LOST,"unknown completion not freed");
    require(consumer.collect()==VK_SUCCESS && image,"last safe borrower cannot free lost producer image");
    signal_all();require(producer.finish_device_shutdown(VK_ERROR_DEVICE_LOST)==VK_SUCCESS,"terminal shutdown allowed");
    require(!image && image_fake.images.empty() && image_fake.allocations==image_fake.frees,"terminal cleanup once");
}
void shared_ubo_and_terminal_shutdown() {
    reset_images();const auto api=image_dispatch();PrivateCameraGpuBatch producer(api), consumer(api);
    auto color=make_image(producer,VK_FORMAT_R32_UINT,VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
    PrivateCameraDescriptor first,second;require(taa_clone(producer,first)==VK_SUCCESS,"shared constants producer");
    const auto shared=producer.share(first.buffer);
    const std::array<PrivateCameraBufferBinding,1> replacements{{{52,0,first.buffer,496,shared}}};
    require(consumer.clone_buffers(source,taa_set_layout,taa_layout,taa_elements,{},replacements,0,second)==VK_SUCCESS,
        "shared UBO clone");
    const std::array<PrivateCameraImageBinding,1> images{{{2,0,color}}};
    require(consumer.redirect_history_images(second,images),"image override also supported on multi-buffer clone");
    require(!second.updates.matches(source,taa_set_layout,replacements),"shared UBO cache rejects history-specific clone");
    require(producer.seal() && consumer.seal(),"sealed shared terminal case");
    require(producer.finish_device_shutdown(VK_SUCCESS)==VK_SUCCESS,"terminal device idle destroys externally referenced images");
    require(!color && !consumer.descriptors_current(),"remaining descriptor detects invalidated history view");
    require(consumer.finish_device_shutdown(VK_SUCCESS)==VK_SUCCESS,"borrower terminal cleanup idempotent");
    require(image_fake.allocations==image_fake.frees && fake.memories.empty(),"terminal resources destroyed once");
}
}
int main() {
    allocation_and_limits();failures();copy_scene_zone_seed();clone_history_and_lifetime();reject_stale_and_cross_queue();lost_completion();
    shared_ubo_and_terminal_shutdown();
    std::cout << "Private history GPU allocation, descriptor and lifetime tests passed\n";
}
