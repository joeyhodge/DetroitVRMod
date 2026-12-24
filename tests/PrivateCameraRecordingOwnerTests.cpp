#include "FakePrivateCameraImages.hpp"
#include "engine/PrivateCameraRecordingOwner.hpp"
#include "engine/PrivateCameraSubmit.hpp"

#include <functional>
#include <latch>
#include <new>
#include <thread>
#include <utility>

using namespace camera_gpu_test;
namespace {
bool fail_next_allocation{};
}
void* operator new(std::size_t size) {
    if(std::exchange(fail_next_allocation,false)) throw std::bad_alloc{};
    if(auto* memory=std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc{};
}
void operator delete(void* memory) noexcept {std::free(memory);}
void operator delete(void* memory,std::size_t) noexcept {std::free(memory);}

namespace {
bool device_alive{true};
uint32_t image_destroys{},view_destroys{},memory_frees{};
std::function<void()> on_image_destroy;
VKAPI_ATTR void VKAPI_CALL guarded_destroy_image(VkDevice device,VkImage image,const VkAllocationCallbacks* callbacks) {
    require(device_alive,"never destroy history image after device destruction");
    if(auto callback=std::exchange(on_image_destroy,{})) callback();
    ++image_destroys;destroy_image(device,image,callbacks);
}
VKAPI_ATTR void VKAPI_CALL guarded_destroy_view(VkDevice device,VkImageView view,const VkAllocationCallbacks* callbacks) {
    require(device_alive,"never destroy history view after device destruction");
    ++view_destroys;destroy_view(device,view,callbacks);
}
VKAPI_ATTR void VKAPI_CALL guarded_free_memory(VkDevice device,VkDeviceMemory memory,const VkAllocationCallbacks* callbacks) {
    require(device_alive,"never free history memory after device destruction");
    ++memory_frees;free_memory(device,memory,callbacks);
}
PrivateCameraGpuDispatch keeper_api() {
    auto api=image_dispatch();api.destroy_image=guarded_destroy_image;
    api.destroy_image_view=guarded_destroy_view;api.free_memory=guarded_free_memory;return api;
}
void reset_keepers() {
    reset_images();device_alive=true;image_destroys=view_destroys=memory_frees=0;on_image_destroy={};
}
CameraRenderReceipt receipt() {
    CameraRenderReceipt r;
    r.pose.session_epoch = r.pose.space_epoch = r.pose.sequence = 1;
    r.pose.display_time = 1'000'000'000;
    r.pose.flags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
    for (unsigned eye = 0; eye < 2; ++eye) {
        r.pose.views[eye] = XrView{XR_TYPE_VIEW};
        r.pose.views[eye].pose.orientation.w = 1;
        r.pose.views[eye].fov = {-.8f,.8f,.8f,-.8f};
        r.pose.relative_poses[eye].orientation.w = 1;
    }
    r.rendered_fov = r.pose.views[0].fov;
    r.pair = r.engine_frame = r.camera_generation = 1;
    r.camera_owner = 11; r.swapchain = 12; r.swapchain_generation = 2; r.acquire_sequence = 3;
    r.image = 13; r.image_index = 1; r.width = 1920; r.height = 1080; r.format = 44;
    return r;
}
uint64_t adopt(PrivateCameraRecordingOwner& owner) {
    auto batch = std::make_unique<PrivateCameraGpuBatch>(dispatch(true));
    PrivateCameraDescriptor descriptor;
    require(clone(*batch, descriptor) == VK_SUCCESS, "owner private clone setup");
    const std::array<uint32_t, 2> members{28, 53};
    const auto id = owner.adopt(std::move(batch), receipt(), members);
    require(id != 0, "complete plan adopted before first redirect");
    return id;
}
void allocate_begin(PrivateCameraRecordingOwner& owner, VkCommandBuffer cb,
    VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, uintptr_t pool = 90) {
    owner.allocated(handle<VkCommandPool>(pool), level, std::span(&cb, 1));
    owner.began(cb, 0, VK_SUCCESS);
}
auto take(PrivateCameraRecordingOwner& owner, uint64_t tx) {
    return owner.take_receipt(tx, handle<VkQueue>(9), 12, 2, 3, 13, 1);
}
void terminal(PrivateCameraRecordingOwner& owner) {
    signal_all(); owner.finish_device_shutdown(VK_SUCCESS);
    require(fake.buffers.empty() && fake.memories.empty() && fake.fences.empty(), "all device children released by owner");
}
std::map<VkQueue,VkFence> queue_markers;
VKAPI_ATTR VkResult VKAPI_CALL remember_marker(VkQueue queue,uint32_t count,const VkSubmitInfo* info,VkFence fence) {
    require(count==0 && !info && fence,"only a tail marker, never a game re-submit");
    queue_markers[queue]=fence;
    return submit(queue,count,info,fence);
}
void compute_lifetime_tests() {
    using Owner=PrivateCameraRecordingOwner;
    for(const bool wrong_queue:{false,true}) {
        fake={};queue_markers.clear();
        Owner owner;
        const auto graphics=handle<VkQueue>(9),compute=handle<VkQueue>(10),other=handle<VkQueue>(11);
        const auto draw=handle<VkCommandBuffer>(72),dispatch_cmd=handle<VkCommandBuffer>(73);
        const auto batch=[] {
            auto api=dispatch(true);api.queue_submit=remember_marker;
            auto result=std::make_unique<PrivateCameraGpuBatch>(api);VkBuffer buffer{};
            require(result->storage(4,buffer)==VK_SUCCESS,"retained queue allocation");
            return result;
        };
        auto camera=receipt();
        camera.swapchain=camera.swapchain_generation=camera.acquire_sequence=camera.image=0;
        const auto tx=owner.begin_stream(camera);
        require(tx && owner.append(tx,28,Owner::MemberRoute::ViewportProducer,batch()) &&
            owner.append(tx,53,Owner::MemberRoute::DirectPass,batch()) && owner.append_compute(tx,97,compute,batch()),
            "append an independent compute lifetime member");
        allocate_begin(owner,dispatch_cmd);
        require(owner.bound(dispatch_cmd,tx,97) && !owner.referenced(dispatch_cmd,tx,97) &&
            !owner.auxiliary_referenced(dispatch_cmd,tx,97,1,1),"compute lifetime is not draw or AO execution evidence");
        owner.ended(dispatch_cmd,VK_SUCCESS);
        allocate_begin(owner,draw);
        const std::array<uint32_t,2> members{28,53};
        require(owner.referenced(draw,tx,28) && owner.referenced(draw,tx,53) &&
            owner.finish_stream(tx,receipt(),members) && owner.scene_output(draw,tx),"graphics stream only needs its members");
        owner.ended(draw,VK_SUCCESS);
        const auto actual=wrong_queue ? other : compute;
        owner.submitted(actual,{&dispatch_cmd,1},VK_SUCCESS);
        owner.submitted(graphics,{&draw,1},VK_SUCCESS);
        require(queue_markers.size()==2 && queue_markers.at(graphics)!=queue_markers.at(actual),
            "graphics and compute get markers on their actual queues");
        require(bool(take(owner,tx))!=wrong_queue,"compute does not replace the graphics owner; wrong queue rejects output");
        owner.abandon(tx);owner.reset(draw);owner.reset(dispatch_cmd);
        fake.fences.at(queue_markers.at(graphics))=VK_SUCCESS;
        owner.collect();
        require(!fake.buffers.empty() && fake.fences.contains(queue_markers.at(actual)),
            "the graphics fence cannot release compute allocations");
        terminal(owner);
    }
}
void external_keeper_tests() {
    static_assert(noexcept(std::declval<PrivateCameraRecordingOwner&>().register_external_batch(
        std::declval<const std::shared_ptr<PrivateCameraGpuBatch>&>())));
    const auto make_keeper=[] {
        auto batch=std::make_shared<PrivateCameraGpuBatch>(dispatch(true));VkBuffer buffer{};
        require(batch->storage(4,buffer)==VK_SUCCESS,"external keeper registry fixture");return batch;
    };
    {
        reset_keepers();PrivateCameraRecordingOwner owner;
        require(!owner.register_external_batch({}) &&
            !owner.register_external_batch(std::make_shared<PrivateCameraGpuBatch>(dispatch(true))),"reject null/empty keeper");
        auto keeper=make_keeper();
        fail_next_allocation=true;
        require(!owner.register_external_batch(keeper) && !fail_next_allocation && !owner.retained_batches(),
            "registry host allocation failure is noexcept and rejects before GPU recording");
        require(owner.register_external_batch(keeper) && owner.register_external_batch(keeper) && owner.retained_batches()==1,
            "registration retry succeeds and duplicate keeper is counted once");
        const std::weak_ptr<PrivateCameraGpuBatch> weak=keeper;keeper.reset();
        require(!weak.expired() && !fake.buffers.empty(),"registry owns final reference; exported release cannot race device teardown");
        owner.collect();
        require(weak.expired() && !owner.retained_batches() && fake.buffers.empty() && fake.memories.empty(),
            "registry-only unsealed keeper collected under owner lock without a lifetime cycle");
    }
    {
        reset_keepers();PrivateCameraRecordingOwner owner;
        std::vector<std::shared_ptr<PrivateCameraGpuBatch>> keepers;
        for(unsigned i{};i<64;++i) {
            keepers.push_back(make_keeper());require(owner.register_external_batch(keepers.back()),"bounded live keeper registry");
        }
        auto overflow=make_keeper();
        require(!owner.register_external_batch(overflow) && owner.retained_batches()==64,
            "65th exported keeper fails before recording without affecting existing leases");
        const std::weak_ptr<PrivateCameraGpuBatch> old=keepers.front();keepers.front().reset();
        require(owner.register_external_batch(overflow) && old.expired() && owner.retained_batches()==64,
            "safe registry-only collection reclaims capacity before registration");
        owner.finish_device_shutdown(VK_SUCCESS);
        require(!owner.retained_batches() && overflow->empty() && fake.buffers.empty() && fake.memories.empty(),
            "all bounded keepers invalidated even while externally retained");
    }
    for(const auto result:{VK_SUCCESS,VK_ERROR_DEVICE_LOST,VK_TIMEOUT}) for(const bool unknown:{false,true}) {
        reset_keepers();PrivateCameraRecordingOwner owner;const auto api=keeper_api();
        auto source=std::make_unique<PrivateCameraGpuBatch>(api);
        std::array<PrivateCameraSharedImage,3> history;
        const VkFormat formats[]{VK_FORMAT_R32_UINT,VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_UINT};
        for(size_t n{};n<history.size();++n)
            require(source->history_image({32,16},formats[n],n ? formats[n] : VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,history[n])==VK_SUCCESS,
                "real private history allocation for exported keeper");
        auto keeper=std::make_shared<PrivateCameraGpuBatch>(api);
        require(keeper->retain_images(history) && owner.register_external_batch(keeper),"enroll history keeper before GPU recording");
        auto exported=keeper;keeper.reset(); // Only registry + exported lease remain.
        auto camera=receipt();camera.swapchain=camera.swapchain_generation=camera.acquire_sequence=camera.image=0;
        const auto tx=owner.begin_stream(camera);const auto command=handle<VkCommandBuffer>(70);
        require(tx && owner.append(tx,0x80000000u,PrivateCameraRecordingOwner::MemberRoute::LifetimeOnly,std::move(source)),
            "source frame holds independently sealed history owner");
        allocate_begin(owner,command);require(owner.bound(command,tx,0x80000000u),"lifetime bound before simulated private commands");
        owner.ended(command,VK_SUCCESS);
        if(unknown)fake.fail_submit=1;
        owner.submitted(handle<VkQueue>(9),{&command,1},VK_SUCCESS);
        owner.abandon(tx);owner.reset(command);owner.invalidate_image_outputs();
        if(!unknown)signal_all();owner.collect();
        require(owner.retained_batches()==(unknown ? 2u : 1u) && !image_destroys && !view_destroys && !memory_frees,
            "keeper survives stream rejection and recording/frame reset; completed frame is not its teardown owner");
        require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Rejected,
            "external keeper does not create a successful history receipt");
        signal_all();owner.finish_device_shutdown(result);
        require(!owner.retained_batches() && !owner.live_recordings(),"terminal cleanup clears registry and recordings");
        for(const auto& image:history)require(!image.allocation(),"terminal shutdown invalidates exported history allocation proof");
        if(result==VK_TIMEOUT) {
            require(exported->completion_unknown() && image_destroys==0 && view_destroys==0 && memory_frees==0,
                "unknown terminal completion poisons without manufacturing GPU completion or destroying children");
            require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Rejected,
                "unknown terminal wait can never publish a valid receipt");
        } else {
            require(exported->empty() && image_destroys==3 && view_destroys==3 && memory_frees==3 &&
                image_fake.images.empty() && image_fake.views.empty() && fake.memories.empty(),
                "idle/device-loss teardown invalidates each child exactly once before destroying device");
            owner.finish_device_shutdown(result);
            require(image_destroys==3 && view_destroys==3 && memory_frees==3,"terminal shutdown is idempotent");
        }
        device_alive=false;
        exported.reset();history={};owner.collect();
        require(image_destroys==(result==VK_TIMEOUT ? 0u : 3u) && view_destroys==image_destroys && memory_frees==image_destroys,
            "external lease and metadata released AFTER simulated device destruction make no Vulkan calls");
    }
    {
        reset_keepers();PrivateCameraRecordingOwner owner;auto keeper=std::make_shared<PrivateCameraGpuBatch>(keeper_api());
        PrivateCameraSharedImage history;
        require(keeper->history_image({32,16},VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_SFLOAT,history)==VK_SUCCESS &&
            owner.register_external_batch(keeper),"concurrent last-exported-release fixture");
        auto exported=keeper;const std::weak_ptr<PrivateCameraGpuBatch> weak=keeper;keeper.reset();
        std::latch destroying{1},released{1};
        std::thread release([&]{destroying.wait();exported.reset();released.count_down();});
        on_image_destroy=[&]{destroying.count_down();released.wait();require(!weak.expired(),"registry prevents last destructor during child teardown");};
        owner.finish_device_shutdown(VK_SUCCESS);release.join();device_alive=false;
        require(weak.expired() && !history && image_destroys==1 && view_destroys==1 && memory_frees==1,
            "concurrent exported release is safe and no registry cycle survives terminal shutdown");
    }
    reset_keepers();
    std::cout<<"External keeper capacity, allocation failure, concurrent release and terminal device lifetime tests passed\n";
}
void transfer_wait_tests() {
    fake={};PrivateCameraRecordingOwner owner;
    const auto primary=handle<VkCommandBuffer>(70), secondary=handle<VkCommandBuffer>(71), ordinary=handle<VkCommandBuffer>(72);
    const auto semaphore=handle<VkSemaphore>(83);
    std::array<VkPipelineStageFlags,3> masks{VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    std::array<VkSemaphore,3> waits{handle<VkSemaphore>(80),handle<VkSemaphore>(81),handle<VkSemaphore>(82)};
    const auto original_masks=masks;
    VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    const std::array<uint64_t,3> values{1,2,3};timeline.waitSemaphoreValueCount=3;timeline.pWaitSemaphoreValues=values.data();
    const uint64_t signal_value=4;timeline.signalSemaphoreValueCount=1;timeline.pSignalSemaphoreValues=&signal_value;
    std::array<VkSubmitInfo,3> submits{};
    for(auto& s:submits) {
        s={VK_STRUCTURE_TYPE_SUBMIT_INFO};s.pNext=&timeline;s.waitSemaphoreCount=3;s.pWaitSemaphores=waits.data();
        s.pWaitDstStageMask=masks.data();s.commandBufferCount=1;s.pCommandBuffers=&ordinary;
        s.signalSemaphoreCount=1;s.pSignalSemaphores=&semaphore;
    }
    submits[1].pCommandBuffers=&primary;
    allocate_begin(owner,ordinary);owner.ended(ordinary,VK_SUCCESS);
    allocate_begin(owner,primary);allocate_begin(owner,secondary,VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    PrivateCameraSubmit prepared;
    require(prepared.prepare(owner,submits)==VK_SUCCESS && prepared.data(submits.data())==submits.data(),
        "no private GPU transfers keeps original submit pointer and masks");
    require(!owner.require_transfer_wait(ordinary),"ended recording cannot acquire a transfer requirement");
    require(owner.require_transfer_wait(secondary),"mark before recording private transfer");
    owner.ended(secondary,VK_SUCCESS);owner.executed(primary,{&secondary,1});owner.ended(primary,VK_SUCCESS);
    require(owner.submission_wait_stages({&primary,1})==VK_PIPELINE_STAGE_TRANSFER_BIT,
        "exact executed secondary generation carries transfer scope to primary submit");
    require(prepared.prepare(owner,submits)==VK_SUCCESS,"prepare effective submit waits");
    const auto* effective=prepared.data(submits.data());
    require(effective!=submits.data() && masks==original_masks && submits[1].pWaitDstStageMask==masks.data(),
        "application submit headers and wait arrays stay untouched");
    for(size_t n{};n<3;++n) {
        const auto& e=effective[n];const auto& s=submits[n];
        require(e.pNext==s.pNext && e.pCommandBuffers==s.pCommandBuffers && e.pWaitSemaphores==s.pWaitSemaphores &&
            e.pSignalSemaphores==s.pSignalSemaphores && e.waitSemaphoreCount==s.waitSemaphoreCount &&
            e.commandBufferCount==s.commandBufferCount && e.signalSemaphoreCount==s.signalSemaphoreCount,
            "pNext timeline payload, semaphore values, array identity and ordering preserved");
        if(n!=1)require(e.pWaitDstStageMask==masks.data(),"unrelated batches are not widened");
    }
    require(effective[1].pWaitDstStageMask[0]==(masks[0]|VK_PIPELINE_STAGE_TRANSFER_BIT) &&
        effective[1].pWaitDstStageMask[1]==(masks[1]|VK_PIPELINE_STAGE_TRANSFER_BIT) &&
        effective[1].pWaitDstStageMask[2]==masks[2],"compute and all-graphics are not transfer scope; all-commands already covers it");
    owner.invalidate_image_outputs();
    require(owner.submission_wait_stages({&primary,1})==VK_PIPELINE_STAGE_TRANSFER_BIT,"lost image proof cannot undo recorded copy");
    owner.reset(secondary);owner.began(secondary,0,VK_SUCCESS);owner.ended(secondary,VK_SUCCESS);
    require(owner.submission_wait_stages({&primary,1})==VK_PIPELINE_STAGE_TRANSFER_BIT,
        "re-recorded child handle does not erase the old primary generation's requirement");
    owner.reset(primary);owner.began(primary,0,VK_SUCCESS);owner.executed(primary,{&secondary,1});owner.ended(primary,VK_SUCCESS);
    require(!owner.submission_wait_stages({&primary,1}),"clean new primary and secondary have no private copy");
    require(prepared.prepare(owner,submits)==VK_SUCCESS && prepared.data(submits.data())==submits.data(),"helper reuse cannot retain old masks");
    owner.reset(primary);owner.began(primary,0,VK_SUCCESS);
    require(owner.require_transfer_wait(primary),"primary private transfer");owner.ended(primary,VK_SUCCESS);
    for(auto& m:masks)m=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    require(prepared.prepare(owner,submits)==VK_SUCCESS && prepared.data(submits.data())==submits.data(),"already sufficient masks stay allocation-free");
    masks=original_masks;submits[1].waitSemaphoreCount=0;
    require(prepared.prepare(owner,submits)==VK_SUCCESS && prepared.data(submits.data())==submits.data(),"no wait semaphore is invented");
    submits[1].waitSemaphoreCount=3;submits[1].pWaitDstStageMask=nullptr;
    require(prepared.prepare(owner,submits)==VK_ERROR_INITIALIZATION_FAILED && prepared.data(submits.data())==submits.data(),
        "malformed submit cannot partially publish a replacement");
    owner.finish_device_shutdown(VK_SUCCESS);
    require(!owner.submission_wait_stages({&primary,1}),"terminal device cleanup clears conservative transfer latch");
    std::cout<<"Private transfer waits, secondary lifetimes and immutable submit-mask tests passed\n";
}
}

int main() {
    external_keeper_tests();
    transfer_wait_tests();
    compute_lifetime_tests();
    const auto primary = handle<VkCommandBuffer>(70), secondary = handle<VkCommandBuffer>(71);
    {
        fake={};PrivateCameraRecordingOwner owner;
        const auto tx=adopt(owner);allocate_begin(owner,primary);
        require(owner.bound(primary,tx,28) && owner.referenced(primary,tx,28),"recorded use before observation loss");
        owner.ended(primary,VK_SUCCESS);
        owner.invalidate_image_outputs();
        const auto retained=owner.retained_batches();
        owner.submitted(handle<VkQueue>(9),std::span(&primary,1),VK_SUCCESS);
        require(fake.submit_calls==1 && owner.retained_batches()==retained,
            "output rejection before submit still retains storage with the original submission's completion marker");
        require(!take(owner,tx),"observation loss cannot release an image receipt");
        terminal(owner);
    }
    fake={};
    {
        PrivateCameraRecordingOwner owner;
        const auto tx = adopt(owner);
        require(!owner.referenced(primary, tx, 28), "unobserved allocation cannot be guessed from begin");
        owner.began(primary, 0, VK_SUCCESS);
        require(!owner.referenced(primary, tx, 28), "begin alone is insufficient");
        allocate_begin(owner, secondary, VK_COMMAND_BUFFER_LEVEL_SECONDARY, 91);
        require(owner.referenced(secondary, tx, 28), "viewport producer recorded in secondary");
        owner.ended(secondary, VK_SUCCESS);
        allocate_begin(owner, primary);
        owner.executed(primary, std::span(&secondary, 1));
        require(owner.referenced(primary, tx, 53), "direct camera family recorded");
        require(owner.scene_output(primary, tx), "verified final image dependency recorded");
        owner.ended(primary, VK_SUCCESS);
        require(!take(owner, tx), "recording is not a GPU submission");
        require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Rejected,
            "unsubmitted output cannot be history");
        owner.submitted(handle<VkQueue>(9), std::span(&primary, 1), VK_SUCCESS);
        require(fake.submit_calls == 1, "only own empty marker, no second game launch/submission");
        require(!owner.take_receipt(tx, handle<VkQueue>(9), 12, 2, 4, 13, 1), "different acquire cycle rejected");
        const auto rendered = take(owner, tx);
        require(rendered && rendered->recording_transaction == tx && rendered->pose.sequence == 1,
            "exact camera-to-recording-to-submit-to-image receipt");
        require(!take(owner, tx), "receipt consumed once");
        require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Pending,
            "presentation receipt is NOT GPU history completion");
        require(!fake.buffers.empty(),"pending history poll preserves allocations");
        owner.reset(secondary);
        signal_all(); owner.collect();
        const auto complete=owner.completed_frame(tx);
        require(complete.status==PrivateCameraRecordingOwner::CompletionStatus::Complete &&
            complete.receipt.recording_transaction==tx && complete.receipt.image==rendered->image &&
            same_camera_render_pose(complete.receipt.pose,rendered->pose),
            "history completion comes from real signaled markers and the exact rendered frame");
        require(owner.retained_batches() == 1 && !fake.buffers.empty(), "parent retains exact reset secondary generation");
        owner.reset(primary); owner.collect();
        require(owner.retained_batches() == 0 && fake.buffers.empty(), "both recording refs and GPU uses retired");
        require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Rejected,
            "retired transaction cannot resurrect history");
        terminal(owner);
    }
    fake = {};
    {
        PrivateCameraRecordingOwner owner;
        const auto tx = adopt(owner);
        allocate_begin(owner, primary);
        require(owner.bound(primary, tx, 28), "descriptor lifetime registered before Vulkan bind");
        owner.abandon(tx); owner.collect();
        require(owner.retained_batches() == 1 && !fake.buffers.empty(), "bind without draw still retains recorded descriptor");
        owner.ended(primary, VK_SUCCESS);
        owner.submitted(handle<VkQueue>(9), std::span(&primary, 1), VK_SUCCESS);
        require(!take(owner, tx), "bound descriptor is not a consumed camera family");
        owner.reset(primary);
        require(owner.retained_batches() == 1, "bind-only reference also requires GPU retirement");
        signal_all(); owner.collect();
        require(owner.retained_batches() == 0, "bind-only storage released after reset and completion");
        terminal(owner);
    }
    fake = {};
    for (unsigned failure = 0; failure < 6; ++failure) {
        PrivateCameraRecordingOwner owner;
        const auto tx = adopt(owner);
        allocate_begin(owner, primary);
        if (failure == 0) owner.scene_output(primary, tx);
        require(owner.referenced(primary, tx, 28), "failure producer");
        if (failure != 1) require(owner.referenced(primary, tx, 53), "failure direct route");
        if (failure != 0) owner.scene_output(primary, tx);
        owner.ended(primary, failure == 2 ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS);
        if (failure == 3) fake.fail_submit = fake.submit_calls + 1;
        owner.submitted(handle<VkQueue>(9), std::span(&primary, 1), failure == 4 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS);
        if (failure == 5) owner.submitted(handle<VkQueue>(10), std::span(&primary, 1), VK_SUCCESS);
        require(!take(owner, tx), "partial/late/failed/cross-queue transaction never becomes stereo");
        terminal(owner); fake = {};
    }
    {
        PrivateCameraRecordingOwner owner;
        const auto tx = adopt(owner);
        allocate_begin(owner, primary);
        owner.referenced(primary, tx, 28); owner.ended(primary, VK_SUCCESS);
        owner.submitted(handle<VkQueue>(9), std::span(&primary, 1), VK_SUCCESS);
        require(!take(owner, tx), "producer submit alone not final scene");
        const auto final = handle<VkCommandBuffer>(72);
        allocate_begin(owner, final);
        owner.referenced(final, tx, 53); owner.scene_output(final, tx); owner.ended(final, VK_SUCCESS);
        owner.submitted(handle<VkQueue>(9), std::span(&final, 1), VK_SUCCESS);
        require(take(owner, tx).has_value(), "family may span ordered submissions on same queue");
        owner.pool_reset(handle<VkCommandPool>(90), true);
        require(owner.retained_batches() == 1 && !fake.buffers.empty(), "pool destruction does not fabricate fence completion");
        signal_all(); owner.collect();
        require(owner.retained_batches() == 0, "all submitted uses complete before reclamation");
        terminal(owner);
    }
    fake = {};
    {
        PrivateCameraRecordingOwner owner;
        const auto tx = adopt(owner);
        allocate_begin(owner, secondary, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
        owner.referenced(secondary, tx, 28); owner.ended(secondary, VK_SUCCESS);
        allocate_begin(owner, primary);
        owner.executed(primary, std::span(&secondary, 1));
        owner.referenced(primary, tx, 53); owner.scene_output(primary, tx); owner.ended(primary, VK_SUCCESS);
        // Reset/re-record same handle: old primary references invalid old
        // secondary, NOT the fresh generation currently in the handle map.
        owner.began(secondary, 0, VK_SUCCESS); owner.ended(secondary, VK_SUCCESS);
        owner.submitted(handle<VkQueue>(9), std::span(&primary, 1), VK_SUCCESS);
        require(!take(owner, tx), "secondary handle ABA cannot certify wrong generation");
        terminal(owner);
    }
    fake = {};
    {
        PrivateCameraRecordingOwner owner;
        const auto tx = adopt(owner);
        owner.abandon(tx); owner.collect();
        require(owner.retained_batches() == 0 && fake.buffers.empty(), "aborted preflight has no recording/GPU lifetime");
    }
    std::cout << "Private recording ownership, submit ordering and image receipt tests passed\n";
    for (unsigned scenario{}; scenario < 7; ++scenario) {
        fake = {};
        PrivateCameraRecordingOwner owner;
        using Status = PrivateCameraRecordingOwner::PresentStatus;
        require(owner.take_present_frame(handle<VkQueue>(9), 12, 2, 3, 13, 1).status == Status::Unrelated,
            "unrelated mono presentation does not become a private frame");
        const auto tx = adopt(owner);
        allocate_begin(owner, primary);
        owner.referenced(primary, tx, 28);
        if (scenario != 1) owner.referenced(primary, tx, 53);
        if (scenario != 2) owner.scene_output(primary, tx);
        if (scenario == 3) {
            const auto duplicate = adopt(owner);
            owner.referenced(primary, duplicate, 28); owner.referenced(primary, duplicate, 53);
            owner.scene_output(primary, duplicate);
        }
        owner.ended(primary, VK_SUCCESS);
        owner.submitted(handle<VkQueue>(9), std::span(&primary, 1), VK_SUCCESS);
        if (scenario == 4) owner.abandon(tx);
        require(owner.take_present_frame(handle<VkQueue>(9), 12, 2, 4, 13, 1).status == Status::Unrelated,
            "another acquire cannot select a retained old frame");
        require(owner.take_present_frame(handle<VkQueue>(9), 12, 3, 3, 13, 1).status == Status::Unrelated,
            "recycled swapchain handle cannot select an old frame");
        const auto result = owner.take_present_frame(handle<VkQueue>(scenario == 5 ? 10 : 9), 12, 2, scenario == 6 ? 0 : 3, 13, 1);
        require(result.status == (scenario == 0 ? Status::Ready : Status::Rejected),
            "present requires unique complete original-queue camera-to-image receipt");
        if (scenario == 0) {
            require(result.receipt.recording_transaction == tx && result.receipt.image == 13,
                "present preserves exact transaction and render identity");
            require(owner.take_present_frame(handle<VkQueue>(9), 12, 2, 3, 13, 1).status == Status::Rejected,
                "same private receipt is never copied twice");
        }
        terminal(owner);
    }
    std::cout << "Private present join, ambiguity and partial-family rejection tests passed\n";
    for (unsigned scenario{}; scenario < 10; ++scenario) {
        fake = {};
        PrivateCameraRecordingOwner owner;
        auto camera = receipt();
        camera.swapchain = camera.swapchain_generation = camera.acquire_sequence = camera.image = 0;
        const auto tx = owner.begin_stream(camera);
        require(tx != 0, "stream begins with pose and camera, without guessing final image");
        const auto append_member = [&](uint32_t member, PrivateCameraRecordingOwner::MemberRoute route) {
            auto batch = std::make_unique<PrivateCameraGpuBatch>(dispatch(true));
            PrivateCameraDescriptor descriptor;
            require(clone(*batch, descriptor) == VK_SUCCESS, "stream immutable chunk created");
            return owner.append(tx, member, route, std::move(batch));
        };
        using Route = PrivateCameraRecordingOwner::MemberRoute;
        require(append_member(28, Route::ViewportProducer), "viewport admitted before any pass exists");
        require(!append_member(28, Route::DirectPass), "duplicate member cannot substitute camera route");
        allocate_begin(owner, primary);
        require(owner.bound(primary, tx, 28), "viewport retained before original dispatch");
        require(owner.referenced(primary, tx, 28), "original dispatch observed");
        require(!owner.scene_output(primary, tx), "unsealed stream has no scene output");
        owner.ended(primary, VK_SUCCESS);
        owner.submitted(handle<VkQueue>(9), std::span(&primary, 1), VK_SUCCESS);
        const auto viewport_fences = fake.fences.size();
        require(viewport_fences == 1, "only submitted viewport chunk receives marker");
        require(append_member(53, scenario == 2 ? Route::ViewportProducer : Route::DirectPass),
            "late immutable pass admitted AFTER viewport was submitted");
        if (scenario==0) require(append_member(71,Route::LifetimeOnly),"unreferenced retained storage is not GPU work");
        require(fake.fences.size() == viewport_fences, "unsubmitted pass has no spurious marker");
        allocate_begin(owner, secondary);
        require(owner.bound(secondary, tx, 53), "late pass retained");
        if (scenario != 1) require(owner.referenced(secondary, tx, 53), "late original pass observed");
        const std::array<uint32_t, 2> complete{28, 53};
        auto target = receipt();
        if (scenario == 3) ++target.pose.sequence;
        if (scenario == 4) target.acquire_sequence = 0;
        if (scenario == 5) ++target.camera_generation;
        if (scenario == 6) target.eye = 1;
        if (scenario == 7) target.engine_frame++;
        const bool sealed = owner.finish_stream(tx, target,
            scenario == 8 ? std::span(complete).first(1) : std::span(complete));
        require(sealed == (scenario <= 1 || scenario == 9), "complete stream requires BOTH routes and original pose/epoch");
        if (sealed) {
            require(!append_member(70, Route::DirectPass), "no descriptor additions after output seal");
            require(owner.scene_output(secondary, tx), "final image recorded after complete family");
        }
        if (scenario == 9) fake.fail_submit = fake.submit_calls + 1;
        owner.ended(secondary, VK_SUCCESS);
        owner.submitted(handle<VkQueue>(9), std::span(&secondary, 1), VK_SUCCESS);
        const auto presented = owner.take_present_frame(handle<VkQueue>(9), 12, 2, 3, 13, 1);
        require(presented.status == (scenario == 0 ? PrivateCameraRecordingOwner::PresentStatus::Ready :
            PrivateCameraRecordingOwner::PresentStatus::Rejected), "unfinished stream must not escape as mono fallback");
        if (scenario == 0) {
            require(presented.receipt.pose.sequence == camera.pose.sequence,"output carries the original render pose");
            require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Pending,
                "history waits for both original submissions");
            require(fake.fences.size()==2,"unreferenced chunk has no fake completion marker");
            fake.fences.begin()->second=VK_SUCCESS;
            require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Pending,
                "one completed viewport is not a complete eye");
            signal_all();
            require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Complete,
                "all actual chunks completed; unused retained storage does not stall history");
        } else {
            signal_all();
            require(owner.completed_frame(tx).status==PrivateCameraRecordingOwner::CompletionStatus::Rejected,
                "GPU completion cannot repair a rejected camera/image transaction");
        }
        terminal(owner);
    }
    std::cout << "Streaming immutable chunks, late passes and fail-closed output tests passed\n";
}
