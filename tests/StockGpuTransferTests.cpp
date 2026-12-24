#include "runtime/StockGpuBridge.hpp"
#include "runtime/StockGpuRegions.hpp"
#include "runtime/StockSceneRect.hpp"
#include "runtime/StockEyeResolve.hpp"
#include <cstdio>
#include <limits>

using namespace detroitvr;

#define CHECK(x) do { if(!(x)) { std::fprintf(stderr,"line %d failed: %s\n",__LINE__,#x); return 1; } } while(false)
#define VK(x) CHECK((x)==VK_SUCCESS)

static bool regions(VkExtent2D size, bool packed) {
    gpu::Regions plan;
    if(!plan.make(size,packed)) return !plan.count && packed && size.width*9<size.height*16;
    const auto w=size.width,h=size.height;
    std::vector<std::byte> full(4*w*h), sparse(full.size(),std::byte{254});
    unsigned dx=w*9>h*16 ? (w-(h*16+4)/9)/2 : 0;
    unsigned dy=w*9<h*16 ? (h-(w*9+8)/16)/2 : 0;
    for(unsigned y=dy;y<h-dy;++y) for(unsigned x=dx;x<w-dx;++x)
        full[4*(y*w+x)]=std::byte(8+(x+y)%240);
    uint64_t bytes=0;
    for(unsigned n=0;n<plan.count;++n) {
        auto r=plan.copies[n];
        if(r.bufferRowLength!=w || r.bufferOffset!=4*(r.imageOffset.y*w+r.imageOffset.x) ||
           r.imageOffset.x+r.imageExtent.width>w || r.imageOffset.y+r.imageExtent.height>h) return false;
        for(uint32_t y=0;y<r.imageExtent.height;++y) {
            const auto p=r.bufferOffset+y*4*w;
            const auto width=4*r.imageExtent.width;
            std::memcpy(sparse.data()+p,full.data()+p,width);
            bytes+=width;
        }
    }
    if(bytes!=plan.bytes || bytes>=full.size()) return false;
    auto a=stock_eye_rect(size,full),b=stock_eye_rect(size,sparse);
    if(std::memcmp(&a,&b,sizeof(a))) return false;
    for(int eye=0;eye<(packed?2:1);++eye) {
        StockEyeContinuity::Grid x,y;
        auto width=packed?a.extent.width/2:w;
        auto height=packed?a.extent.height:h;
        unsigned offset=packed?4*(a.offset.y*w+a.offset.x+eye*(a.extent.width-width)):0;
        StockEyeContinuity::sample(x,full.data()+offset,width,height,w);
        StockEyeContinuity::sample(y,sparse.data()+offset,width,height,w);
        if(x!=y) return false;
    }
    return true;
}

struct Driver {
    VkInstance i{};
    VkPhysicalDevice pd{};
    gpu::Access id{};
    VkDevice d{};
    VkQueue q{};
    uint32_t family{};
    VkCommandPool pool{};
    VkCommandBuffer cb{};
    VkPhysicalDeviceMemoryProperties props{};
    int init() {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion=VK_API_VERSION_1_1;
        VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        create.pApplicationInfo=&app;
        if(vkCreateInstance(&create,nullptr,&i)!=VK_SUCCESS) return 77;
        uint32_t n{};
        VK(vkEnumeratePhysicalDevices(i,&n,nullptr));
        std::vector<VkPhysicalDevice> all(n);
        VK(vkEnumeratePhysicalDevices(i,&n,all.data()));
        for(auto gpu:all) {
            id=detroitvr::gpu::probe(i,app.apiVersion,vkGetInstanceProcAddr,gpu);
            if(id.enabled) {pd=gpu;break;}
        }
        if(!pd) return 77;
        vkGetPhysicalDeviceMemoryProperties(pd,&props);
        vkGetPhysicalDeviceQueueFamilyProperties(pd,&n,nullptr);
        std::vector<VkQueueFamilyProperties> queues(n);
        vkGetPhysicalDeviceQueueFamilyProperties(pd,&n,queues.data());
        constexpr auto needed=VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT;
        for(;family<n;++family) if((queues[family].queueFlags&needed)==needed) break;
        if(family==n) return 77;
        float priority=1;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue.queueFamilyIndex=family;queue.queueCount=1;queue.pQueuePriorities=&priority;
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        device.pQueueCreateInfos=&queue;device.queueCreateInfoCount=1;
        device.ppEnabledExtensionNames=gpu::required;device.enabledExtensionCount=2;
        VK(vkCreateDevice(pd,&device,nullptr,&d));
        vkGetDeviceQueue(d,family,0,&q);
        VkCommandPoolCreateInfo po{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        po.queueFamilyIndex=family;po.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        VK(vkCreateCommandPool(d,&po,nullptr,&pool));
        VkCommandBufferAllocateInfo c{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        c.commandPool=pool;c.commandBufferCount=1;
        VK(vkAllocateCommandBuffers(d,&c,&cb));
        return 0;
    }
    ~Driver(){
        if(pool) vkDestroyCommandPool(d,pool,nullptr);
        if(d) vkDestroyDevice(d,nullptr);
        if(i) vkDestroyInstance(i,nullptr);
    }
};

static int check_resolve(Driver& xr,VkBuffer host,const void* ptr) {
    constexpr uint32_t w=136,h=47,bytes=w*h*4;
    const auto shape=gpu::Shape::make({w,h},{{4,0},{128,h}},true,99,true);
    CHECK(shape.left0==4 && shape.right0==68 && shape.width==64 && shape.dst_width==99);
    CHECK(gpu::Shape::make({w,h},{{4,0},{127,h}},true,500,true).right0==68);
    CHECK(gpu::Shape::make({w,h},{{4,0},{128,h}},true,99,false).dst_width==64);
    CHECK(!gpu::Shape::make({w,h},{{9,0},{128,h}},true,99,true).width);
    const auto full=gpu::Shape::make({w,h},{{4,0},{128,h}},false,99,true);
    CHECK(full.dst_width==128 && full.right0==w*h+4);
    gpu::Shot stamp{1,1,1,1,1,1,1,1,1,10'000'000},next=stamp;
    ++next.first;++next.last;++next.schedule;next.display+=16'000'000;
    CHECK(next.follows(stamp));
    for(auto item:{&gpu::Shot::camera,&gpu::Shot::generation,&gpu::Shot::session,&gpu::Shot::space,
                   &gpu::Shot::cut,&gpu::Shot::swapchain,&gpu::Shot::schedule,&gpu::Shot::first}) {
        auto changed=next;
        ++(changed.*item);
        CHECK(!changed.follows(stamp));
    }
    auto changed=next;changed.tuning.forward++;
    CHECK(!changed.follows(stamp));
    changed=next;changed.display+=100'000'000;
    CHECK(!changed.follows(stamp));
    for(unsigned i=0;i<2;++i) {
        changed=next;
        changed.eyes[i].orientation[3]=-1;
        changed.eyes[i].position[0]=0.001f;
        CHECK(changed.follows(stamp));
        changed.eyes[i].position[0]=0.006f;
        CHECK(!changed.follows(stamp));
        changed=next;
        changed.eyes[i].orientation={0,0.008726535f,0,0.999961923f};
        CHECK(!changed.follows(stamp));
        changed.eyes[i].orientation[1]=std::numeric_limits<float>::quiet_NaN();
        CHECK(!changed.follows(stamp));
    }
    gpu::History history;
    CHECK(!history.begin(stamp,shape) && !history.begin(next,shape));
    history.begin(stamp,shape);history.delivered(stamp.schedule,stamp.first,false);
    CHECK(!history.begin(next,shape));
    history.begin(stamp,shape);history.delivered(next.schedule,stamp.first,true);
    CHECK(!history.begin(next,shape));
    history.begin(stamp,shape);history.delivered(stamp.schedule,next.first,true);
    CHECK(!history.begin(next,shape));
    history.begin(stamp,shape);history.delivered(stamp.schedule,stamp.first,true);
    CHECK(!history.begin(next,full));
    gpu::Resolve resolve;
    CHECK(resolve.prepare(xr.d,vkGetDeviceProcAddr,xr.props,bytes));
    // Host buffer is also a transfer source for this test only.
    for(unsigned pass=0;pass<5;++pass) {
        std::vector<uint32_t> pattern(w*h,0xff00ff00);
        const uint32_t step=pass==0?0:pass==1?5:pass==2?10:pass==3?90:95;
        for(unsigned y=0;y<h;++y) for(unsigned x=4;x<132;++x)
            pattern[y*w+x]=(x<68?0xff802030:0xff104055)+step;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(xr.cb,&begin));
        vkCmdUpdateBuffer(xr.cb,host,0,bytes,pattern.data());
        VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        bar.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;bar.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&bar,0,nullptr,0,nullptr);
        if(pass==2) ++stamp.cut;
        auto job=shape;
        job.reuse=resolve.history.begin(stamp,shape);
        CHECK(bool(job.reuse)==(pass==1 || pass==3));
        resolve.record(xr.cb,{host,{}},{},true,job);
        VkBufferCopy out{0,0,2*bytes};
        vkCmdCopyBuffer(xr.cb,resolve.result,host,1,&out);
        bar.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&bar,0,nullptr,0,nullptr);
        VK(vkEndCommandBuffer(xr.cb));
        VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        s.commandBufferCount=1;s.pCommandBuffers=&xr.cb;
        VK(vkQueueSubmit(xr.q,1,&s,{}));VK(vkQueueWaitIdle(xr.q));
        const auto* pixels=static_cast<const uint32_t*>(ptr);
        for(unsigned eye=0;eye<2;++eye) for(unsigned k=0;k<shape.dst_width*h;++k) {
            const auto now=pattern[eye?68:4];
            const auto actual=pixels[eye*w*h+k];
            CHECK(pass==1 ? actual<now && actual>=now-3 : actual==now);
        }
        resolve.history.delivered(stamp.schedule,stamp.first,pass!=3);
        ++stamp.first;++stamp.last;++stamp.schedule;stamp.display+=16'000'000;
    }
    resolve.release();
    std::puts("Native: separated tiles, bounded temporal reuse, camera cut, rejection and failed delivery passed");
    return 0;
}

int main() {
    {
        std::shared_ptr<gpu::Lane> lane=std::make_shared<gpu::Lane>();
        std::array<std::shared_ptr<gpu::Lane>,2> spares;
        auto left=lane;
        CHECK(gpu::reserve(lane,spares) && !lane);
        auto right=lane=std::make_shared<gpu::Lane>();
        CHECK(gpu::reserve(lane,spares) && !lane);
        auto overlap=lane=std::make_shared<gpu::Lane>();
        CHECK(!gpu::reserve(lane,spares) && lane==overlap);
        left->phase=gpu::Lane::Phase::Returned;
        left.reset();
        CHECK(gpu::reserve(lane,spares) && lane && lane->phase==gpu::Lane::Phase::Returned);
        lane->phase=gpu::Lane::Phase::Offered;
        CHECK(gpu::reserve(lane,spares) && !lane);
    }
    for(auto size:{VkExtent2D{1904,1008},VkExtent2D{1904,1041},VkExtent2D{1920,1080},VkExtent2D{1700,1080}})
        for(bool packed:{false,true}) CHECK(regions(size,packed));
    Driver game,xr;
    if(int ret=game.init()) return ret;
    if(int ret=xr.init()) return ret;
    CHECK(game.id.matches(xr.id));
    auto bad=xr.id;
    bad.driver[3]^=1;
    CHECK(!game.id.matches(bad));
    bad=xr.id;bad.device[2]^=1;
    CHECK(!game.id.matches(bad));
    constexpr uint32_t bytes=1024*1024;
    std::array<std::shared_ptr<gpu::Lane>,2> lanes{};
    for(auto& lane:lanes) {
        lane=std::make_shared<gpu::Lane>();
        lane->game={game.d,game.family,vkGetDeviceProcAddr};
        lane->xr={xr.d,xr.family,vkGetDeviceProcAddr};
        CHECK(lane->build(bytes,game.props,xr.props));
    }
    VkBuffer buffer{};
    VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    create.size=bytes*2;create.usage=gpu::usage;
    VK(vkCreateBuffer(xr.d,&create,nullptr,&buffer));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(xr.d,buffer,&req);
    constexpr auto flags=VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    uint32_t type=0;
    for(;type<xr.props.memoryTypeCount;++type)
        if((req.memoryTypeBits&(1u<<type)) && (xr.props.memoryTypes[type].propertyFlags&flags)==flags) break;
    CHECK(type<xr.props.memoryTypeCount);
    VkMemoryAllocateInfo mem{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,req.size,type};
    VkDeviceMemory memory{};
    VK(vkAllocateMemory(xr.d,&mem,nullptr,&memory));
    VK(vkBindBufferMemory(xr.d,buffer,memory,0));
    void* ptr{};
    VK(vkMapMemory(xr.d,memory,0,req.size,0,&ptr));
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence{};
    VK(vkCreateFence(xr.d,&info,nullptr,&fence));
    gpu::Resolve resolve;
    CHECK(resolve.prepare(xr.d,vkGetDeviceProcAddr,xr.props,bytes));
    const VkExtent2D size{512,512};
    const auto shape=gpu::Shape::make(size,{{},size},false,size.width,false);
    CHECK(shape.stride*4==bytes && shape.dst_width==size.width);
    for(unsigned pass=0;pass<48;++pass) {
        gpu::Handoff handoff;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(game.cb,&begin));
        VK(vkBeginCommandBuffer(xr.cb,&begin));
        VkSemaphore waits[2]{},signals[2]{};
        for(unsigned n=0;n<2;++n) {
            auto& lane=*lanes[n];
            CHECK(!handoff.add(lanes[n]));
            if(pass) gpu::Lane::transfer(lane.game,vkCmdPipelineBarrier,game.cb,true,VK_ACCESS_TRANSFER_WRITE_BIT);
            vkCmdFillBuffer(game.cb,lane.game.buffer,0,bytes,0x11442200u+pass*2+n);
            gpu::Lane::transfer(lane.game,vkCmdPipelineBarrier,game.cb,false,VK_ACCESS_TRANSFER_WRITE_BIT);
            waits[n]=lane.game.returned;
            signals[n]=lane.game.ready;
            lane.phase=gpu::Lane::Phase::Offered;
            CHECK(handoff.add(lanes[n]));
            CHECK(!handoff.add(lanes[n]));
            gpu::Lane::transfer(lane.xr,vkCmdPipelineBarrier,xr.cb,true,VK_ACCESS_TRANSFER_READ_BIT);
        }
        // Alternate the raw transfer and the two independent inputs through
        // the production resolve. Both must retain all four bytes per pixel.
        if(pass%2) {
            resolve.record(xr.cb,{lanes[0]->xr.buffer,lanes[1]->xr.buffer},{},false,shape);
            VkBufferCopy pair{0,0,2*bytes};
            vkCmdCopyBuffer(xr.cb,resolve.result,buffer,1,&pair);
        } else for(unsigned n=0;n<2;++n) {
            VkBufferCopy region{0,n*bytes,bytes};
            vkCmdCopyBuffer(xr.cb,lanes[n]->xr.buffer,buffer,1,&region);
        }
        for(auto& lane:lanes)
            gpu::Lane::transfer(lane->xr,vkCmdPipelineBarrier,xr.cb,false,VK_ACCESS_TRANSFER_READ_BIT);
        VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        bar.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;bar.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&bar,0,nullptr,0,nullptr);
        VK(vkEndCommandBuffer(game.cb));VK(vkEndCommandBuffer(xr.cb));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&game.cb;
        submit.waitSemaphoreCount=pass?2:0;submit.pWaitSemaphores=waits;submit.pWaitDstStageMask=handoff.stages.data();
        submit.pSignalSemaphores=signals;submit.signalSemaphoreCount=2;
        VK(vkQueueSubmit(game.q,1,&submit,{}));
        handoff.attach(submit);submit.pCommandBuffers=&xr.cb;
        VK(vkQueueSubmit(xr.q,1,&submit,fence));
        VK(vkWaitForFences(xr.d,1,&fence,VK_TRUE,3000000000ull));
        VK(vkQueueWaitIdle(game.q));
        VK(vkResetFences(xr.d,1,&fence));
        handoff.finish(true);
        auto words=static_cast<const uint32_t*>(ptr);
        for(unsigned k=0;k<bytes/2;++k) CHECK(words[k]==0x11442200u+pass*2+k/(bytes/4));
    }
    resolve.release();
    CHECK(!check_resolve(xr,buffer,ptr));
    vkUnmapMemory(xr.d,memory);
    vkDestroyBuffer(xr.d,buffer,nullptr);
    vkFreeMemory(xr.d,memory,nullptr);
    vkDestroyFence(xr.d,fence,nullptr);
    std::puts("Two Vulkan devices: 24 raw + 24 resolved stereo pairs matched byte-for-byte");
}
