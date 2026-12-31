#include "runtime/StockGpuBridge.hpp"
#include "common/MultiviewSupport.hpp"
#include "layer/StockDepthCopy.hpp"
#include "layer/StockGuidePool.hpp"
#include "runtime/StockGpuRegions.hpp"
#include "runtime/StockSceneRect.hpp"
#include "runtime/StockEyeResolve.hpp"
#include <cstdio>
#include <limits>

using namespace detroitvr;

#define CHECK(x) do { if(!(x)) { std::fprintf(stderr,"line %d failed: %s\n",__LINE__,#x); return 1; } } while(false)
#define VK(x) CHECK((x)==VK_SUCCESS)

static bool regions(VkExtent2D size, bool packed,int top=0,int bottom=0,bool veto=false) {
    gpu::Regions plan;
    if(!plan.make(size,packed)) return false;
    const auto w=size.width,h=size.height;
    std::vector<std::byte> full(4*w*h), sparse(full.size(),std::byte{254});
    unsigned dx=w*9>h*16 ? (w-(h*16+4)/9)/2 : 0;
    unsigned dy=w*9<h*16 ? (h-(w*9+8)/16)/2 : 0;
    if(veto) full[0]=std::byte{255};
    for(unsigned y=dy+top;y<h-dy-bottom;++y) for(unsigned x=dx;x<w-dx;++x)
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
    if(packed && dy) {
        // One full grid, five possible cropped rows per sample and both
        // borders. The fixed sample count can exceed half a 405-line image.
        const auto maxRows=6*StockEyeContinuity::side+2*(dy+3);
        if(bytes>4ull*w*maxRows || (h>=1080 && bytes>=full.size()/2)) return false;
    }
    for(unsigned i=0;i<plan.count;++i) for(unsigned j=i+1;j<plan.count;++j) {
        const auto& a=plan.copies[i];const auto& b=plan.copies[j];
        if(a.imageOffset.x+a.imageExtent.width>unsigned(b.imageOffset.x) &&
           b.imageOffset.x+b.imageExtent.width>unsigned(a.imageOffset.x) &&
           a.imageOffset.y+a.imageExtent.height>unsigned(b.imageOffset.y) &&
           b.imageOffset.y+b.imageExtent.height>unsigned(a.imageOffset.y)) return false;
    }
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
    uint32_t timestamp_bits{};
    float timestamp_period{};
    VkCommandPool pool{};
    VkCommandBuffer cb{};
    VkPhysicalDeviceMemoryProperties props{};
    enum class Task { Transfer, Marker, Multiview, Depth };
    int init(Task task=Task::Transfer) {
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
            // Prompt raster tests use one device. They do not need external
            // memory or a headset, so a software ICD can run them as well.
            if(task==Task::Depth) {
                VkImageFormatProperties format{};
                if(vkGetPhysicalDeviceImageFormatProperties(gpu,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_IMAGE_TYPE_2D,
                    VK_IMAGE_TILING_OPTIMAL,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                    0,&format)!=VK_SUCCESS) continue;
                pd=gpu;
                break;
            }
            if(task==Task::Marker) {
                VkPhysicalDeviceProperties p{};
                VkFormatProperties format{};
                vkGetPhysicalDeviceProperties(gpu,&p);
                vkGetPhysicalDeviceFormatProperties(gpu,VK_FORMAT_R32G32_SFLOAT,&format);
                const auto needed=VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
                if(p.apiVersion<app.apiVersion || (format.optimalTilingFeatures&needed)!=needed) continue;
                std::printf("Prompt raster device: %s\n",p.deviceName);
                pd=gpu;
                break;
            }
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
        if(task==Task::Multiview) {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(pd,&properties);
            timestamp_period=properties.limits.timestampPeriod;
            timestamp_bits=queues[family].timestampValidBits;
        }
        float priority=1;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue.queueFamilyIndex=family;queue.queueCount=1;queue.pQueuePriorities=&priority;
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        device.pQueueCreateInfos=&queue;device.queueCreateInfoCount=1;
        if(task==Task::Transfer) {
            device.ppEnabledExtensionNames=gpu::required;device.enabledExtensionCount=2;
        }
        VkPhysicalDeviceMultiviewFeatures features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
        VkPhysicalDeviceFeatures core{};
        const char* extensions[]={VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME,VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME};
        VkPhysicalDeviceConditionalRenderingFeaturesEXT pred{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
        if(task==Task::Multiview) {
            features.pNext=&pred;
            VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&features};
            vkGetPhysicalDeviceFeatures2(pd,&query);
            if(!features.multiview || !query.features.multiViewport || !pred.conditionalRendering ||
               !pred.inheritedConditionalRendering) return 77;
            VK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
            std::vector<VkExtensionProperties> exts(n);
            VK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,exts.data()));
            for(auto extension:extensions)
                if(std::none_of(exts.begin(),exts.end(),[&](auto& e){return !strcmp(e.extensionName,extension);})) return 77;
            mv::Support support;
            CHECK(!mv::probe(i,vkGetInstanceProcAddr,pd,app.apiVersion,support));
            CHECK(support.conditional && support.views>=2 && support.viewports>=2);
            std::printf("Native MV probe: views=%u viewports=%u maxInstance=%u budget=%d\n",
                        support.views,support.viewports,support.maxInstance,int(support.budget));
            features.multiviewGeometryShader=features.multiviewTessellationShader=VK_FALSE;
            core.multiViewport=VK_TRUE;
            device.ppEnabledExtensionNames=extensions;device.enabledExtensionCount=2;
            device.pEnabledFeatures=&core;device.pNext=&features;
        }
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
    auto detail=shape;detail.clarity=1;
    history.begin(stamp,shape);history.delivered(stamp.schedule,stamp.first,true);
    CHECK(!history.begin(next,detail));
    gpu::ResolveBudget adaptive{true};
    gpu::ResolveBudget guided{true};
    for(unsigned n=0;n<8;++n) guided.sample(2.6,900,true);
    CHECK(guided.step==1 && !guided.paused);
    for(unsigned n=0;n<300;++n) guided.sample(1.65,900,true);
    CHECK(guided.step==1 && !guided.paused);
    for(unsigned n=0;n<24;++n) guided.sample(3.3,900,true);
    CHECK(guided.step==2 && !guided.paused);
    auto quarter=gpu::Shape::make({2560,1440},{{},{2560,1440}},true,2472,true);
    quarter.dst_height=2416;
    guided.limit(quarter);
    CHECK(quarter.dst_width==1578 && quarter.dst_height==1684);
    {
        gpu::ResolveBudget budget{true};
        budget.configure(gpu::ResolveBudget::Profile::Auto,false,true,true);
        auto run=[&](unsigned frames,double cost,bool pressure=false) {
            while(frames--) budget.sample(cost,900,true,false,true,pressure);
        };
        auto target=[&] {
            auto s=gpu::Shape::make({2560,1440},{{},{2560,1440}},true,2472,true);
            s.dst_height=2416;
            budget.limit(s);return s;
        };
        run(8,3.49);
        CHECK(target().dst_width==1876 && target().dst_height==1928);
        run(24,2.35);
        CHECK(budget.step==2 && budget.half_row && target().dst_width==1876 && target().dst_height==1440);
        run(720,1.10);
        CHECK(budget.half_row && !budget.paused && budget.step==2);
        run(24,2.5);
        CHECK(!budget.half_row && target().dst_width==1578 && target().dst_height==1440);
        run(430,2.28);
        CHECK(!budget.half_row && budget.step==2);
        auto enhanced=budget;
        for(int n=0;n<24;++n) enhanced.sample(2.6,900,true,false,true,false,true);
        CHECK(enhanced.step==2 && enhanced.defer_detail && !enhanced.paused);
        for(int n=0;n<480;++n) enhanced.sample(1.95,900,true,false,true);
        CHECK(enhanced.step==2 && enhanced.defer_detail && !enhanced.paused);
        auto overloaded=enhanced;
        for(int n=0;n<24;++n) overloaded.sample(2.7,900,true,false,true);
        CHECK(overloaded.step==3);
        for(int n=0;n<360;++n) enhanced.sample(.78,900,true,false,true);
        CHECK(enhanced.step==2 && !enhanced.defer_detail && !enhanced.half_row);
        auto congested=budget;
        for(int i=0;i<24;++i) congested.sample(2.28,900,true,false,true,true);
        CHECK(congested.step==3);
        run(400,.7,true);
        CHECK(!budget.half_row && !budget.light);
        {
            auto recovering=budget;
            auto cost=[&](unsigned frames,double ms,bool hold=false) {
                while(frames--) recovering.sample(ms,900,true,false,true,hold);
            };
            cost(143,.8);
            CHECK(!recovering.half_row && recovering.light==143);
            cost(1,.8,true); // cut or paired delivery pressure
            CHECK(!recovering.light);
            cost(144,1.2);
            CHECK(recovering.half_row && recovering.step==2);
            cost(239,.84);
            cost(1,1.10); // isolated, still well inside the display budget
            CHECK(recovering.light==235 && recovering.step==2);
            cost(5,.84);
            CHECK(recovering.step==1 && !recovering.half_row);
            cost(24,2.6);
            CHECK(recovering.step==2 && recovering.half_row && recovering.rebounds==1);
            cost(719,.8);
            CHECK(recovering.step==2);
            cost(1,.8);
            CHECK(recovering.step==1);
            recovering=budget;
            cost(143,.8);
            cost(1,2.6);
            CHECK(!recovering.light && !recovering.half_row);
            recovering.reference_hz=90;
            cost(359,.7);
            CHECK(!recovering.half_row);
            recovering=budget;
            recovering.profile=gpu::ResolveBudget::Profile::Quality;
            cost(359,.7);
            CHECK(!recovering.half_row);
        }
        run(360,.7);
        CHECK(budget.half_row && target().dst_width==1876);
        run(360,.7);
        CHECK(budget.step==1 && !budget.half_row && target().dst_height==1928);
        budget.configure(gpu::ResolveBudget::Profile::Performance,false,true,true);
        run(24,2.55);
        CHECK(budget.step==2 && !budget.half_row && target().dst_width==1578);
    }
    {
        gpu::ResolveBudget fx{true};
        fx.configure(gpu::ResolveBudget::Profile::Auto,true,true,true);
        for(unsigned i=0;i<56;++i) fx.sample(2.5,900,true);
        CHECK(fx.step==3 && !fx.paused);
        for(unsigned i=0;i<355;++i) fx.sample(.86,900,true);
        fx.sample(0,900,true);
        CHECK(!fx.light);
        for(unsigned i=0;i<500;++i) fx.sample((i%100)==98 ? 2.15 : .86,900,true);
        CHECK(fx.step==2 && !fx.paused);
        auto s=gpu::Shape::make({2688,1512},{{},{2688,1512}},true,2472,true);
        s.dst_height=2416;
        fx.limit(s);
        CHECK(s.dst_width==1626 && s.dst_height==1512);
        auto hudBudget=fx;
        for(unsigned i=0;i<24;++i) hudBudget.sample(2.55,900,true,true);
        CHECK(hudBudget.step==2 && hudBudget.defer_hud && !hudBudget.paused);
        for(unsigned i=0;i<400;++i) hudBudget.sample(1.2,900,true);
        CHECK(hudBudget.step==2 && hudBudget.defer_hud);
        for(unsigned i=0;i<720;++i) hudBudget.sample(.7,900,true);
        CHECK(hudBudget.step==2 && !hudBudget.defer_hud);
        for(unsigned i=0;i<48;++i) hudBudget.sample(2.55,900,true,true);
        CHECK(hudBudget.step==3 && hudBudget.defer_hud);
        hudBudget.configure(gpu::ResolveBudget::Profile::Quality,true,true,true);
        CHECK(!hudBudget.step && !hudBudget.defer_hud);
        for(unsigned i=0;i<56;++i) hudBudget.sample(3.55,900,true,true);
        CHECK(hudBudget.step==3 && !hudBudget.defer_hud);
        for(unsigned i=0;i<24;++i) fx.sample(2.6,900,true);
        CHECK(fx.step==3 && fx.rebounds==1);
        for(unsigned i=0;i<700;++i) fx.sample(.88,900,true);
        CHECK(fx.step==3);
        for(unsigned i=0;i<1000;++i) fx.sample(i%10 ? .86 : 1.5,900,true);
        CHECK(fx.step==3 && !fx.paused);
    }
    {
        gpu::ResolveBudget quality{true},perf{true};
        quality.configure(gpu::ResolveBudget::Profile::Quality,true,true);
        perf.configure(gpu::ResolveBudget::Profile::Performance,true,true);
        for(unsigned i=0;i<25;++i) {quality.sample(2.,900,true);perf.sample(2.,900,true);}
        CHECK(!quality.step && perf.step==2);
        auto wide=gpu::Shape::make({2560,1440},{{},{2560,1440}},true,2472,true);
        wide.dst_height=2416;
        perf.limit(wide);
        CHECK(wide.dst_width>quarter.dst_width && wide.dst_height>=wide.height &&
            wide.dst_width*wide.dst_height<=quarter.dst_width*quarter.dst_height);
        quality.sample(290,900,true);
        for(unsigned i=0;i<12;++i) quality.sample(1.,900,true);
        CHECK(!quality.step && !quality.pressure);
        for(unsigned i=0;i<48;++i) quality.sample(i%3 ? 3.:1.,900,true);
        CHECK(quality.step==1 && !quality.paused);
    }
    for(unsigned n=0;n<24;++n) guided.sample(2.3,900,true);
    CHECK(guided.step==3 && !guided.paused);
    for(unsigned n=0;n<24;++n) guided.sample(2.3,900,true);
    CHECK(guided.step==3 && guided.paused);
    for(unsigned n=0;n<360;++n) guided.sample(.62,900,true);
    CHECK(guided.step==3 && !guided.paused);
    for(unsigned n=0;n<800;++n) guided.sample(.91,900,true);
    CHECK(guided.step==3);
    for(unsigned n=0;n<360;++n) guided.sample(.62,900,true);
    CHECK(guided.step==2 && !guided.paused);
    // Replay the delayed rebound: 2 seconds at the higher setting,
    // then a sustained overload, then tempting low-cost source samples.
    for(unsigned n=0;n<120;++n) guided.sample(1.71,900,true);
    for(unsigned n=0;n<24;++n) guided.sample(2.33,900,true);
    CHECK(guided.step==3 && guided.rebounds==1);
    for(unsigned n=0;n<719;++n) guided.sample(.62,900,true);
    CHECK(guided.step==3);
    guided.sample(.62,900,true);
    CHECK(guided.step==2);
    for(unsigned n=0;n<1440;++n) guided.sample(.62,900,true);
    CHECK(guided.step==0 && !guided.paused);
    for(int i=0;i<8;++i) {adaptive.sample(4,900);adaptive.sample(.4,900);}
    CHECK(!adaptive.paused);
    for(int i=0;i<8;++i) adaptive.sample(2.1,900);
    CHECK(adaptive.paused);
    for(int i=0;i<179;++i) adaptive.sample(.5,900);
    CHECK(adaptive.paused);
    adaptive.sample(.5,900);
    CHECK(!adaptive.paused);
    adaptive.reference_hz=60;
    for(int n=0;n<64;++n) adaptive.sample(2.5,900);
    CHECK(!adaptive.paused);
    for(int n=0;n<32;++n) adaptive.sample(4.0,900);
    auto limited=shape;
    adaptive.limit(limited);
    CHECK(adaptive.step==1 && limited.dst_width==81 && adaptive.paused);
    for(int n=0;n<24;++n) adaptive.sample(4.0,900);
    limited=shape;
    adaptive.limit(limited);
    CHECK(limited.dst_width==limited.width && adaptive.step==2);
    for(int n=0;n<539;++n) adaptive.sample(.5,900);
    CHECK(adaptive.paused && !adaptive.step);
    adaptive.sample(.5,900);
    CHECK(!adaptive.paused);
    for(int n=0;n<8;++n) adaptive.sample(4,900);
    CHECK(adaptive.paused && adaptive.rebounds==1);
    for(int n=0;n<359;++n) adaptive.sample(.1,900);
    CHECK(adaptive.paused);
    adaptive.sample(.1,900);
    CHECK(!adaptive.paused);
    gpu::Resolve resolve;
    CHECK(resolve.warm(xr.d,vkGetDeviceProcAddr));
    const auto pipeline=resolve.pipeline;
    CHECK(resolve.prepare(xr.d,vkGetDeviceProcAddr,xr.props,bytes*2));
    resolve.clarity=true;
    resolve.release_images();
    CHECK(!resolve.bytes && resolve.pipeline==pipeline && !resolve.history.accepted && !resolve.clarity);
    CHECK(resolve.prepare(xr.d,vkGetDeviceProcAddr,xr.props,bytes));
    // Host buffer is also a transfer source for this test only.
    for(unsigned pass=0;pass<6;++pass) {
        std::vector<uint32_t> pattern(w*h,0xff00ff00);
        const uint32_t step=pass==0?0:pass==1?5:pass==2?10:pass==3?90:95;
        for(unsigned y=0;y<h;++y) for(unsigned x=4;x<132;++x)
            pattern[y*w+x]=(x<68?0xff802030:0xff104055)+step;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(xr.cb,&begin));
        vkCmdUpdateBuffer(xr.cb,host,0,bytes,pattern.data());
        VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        bar.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;bar.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&bar,0,nullptr,0,nullptr);
        if(pass==2) ++stamp.cut;
        auto job=shape;
        if(pass==5) job.vignette=3;
        job.reuse=resolve.history.begin(stamp,job);
        CHECK(bool(job.reuse)==(pass==1 || pass==3));
        resolve.record(xr.cb,{host,{}},{},true,job,pass==3 || pass==5);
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
            if(pass==5) {
                CHECK((actual>>24)==255 && actual<=now);
                if(k==0) CHECK(actual<now);
                if(k==shape.dst_width*h/2) CHECK(actual==now);
            } else CHECK(pass==1 ? actual<now && actual>=now-3 : actual==now);
        }
        resolve.history.delivered(stamp.schedule,stamp.first,pass!=3);
        ++stamp.first;++stamp.last;++stamp.schedule;stamp.display+=16'000'000;
    }
    // Soft steps against hostile padding and different alpha/channel values
    // per eye. Compare the actual shader with and without clarity, on both
    // packed reconstruction and separate-eye input.
    for(int layout:{0,1,2}) {
        const bool packed=layout==1,mono=layout==2;
        constexpr uint32_t rows=h-2;
        auto job=gpu::Shape::make({w,h},{{4,1},{128,rows}},packed,128,true);
        const uint32_t count=job.dst_width*rows;
        std::vector<uint32_t> pattern(2*w*h,0xff00ff00u);
        for(unsigned eye=0;eye<2;++eye) {
            auto base=eye ? job.right0 : job.left0;
            for(unsigned y=0;y<rows;++y) for(unsigned x=0;x<job.width;++x) {
                const auto pos=eye ? y : x;
                const uint32_t value=pos<16 ? 80 : pos==16 ? 92 : pos==17 ? 128 : 140;
                pattern[base+y*w+x]=(eye ? 0xc8642400u : 0x57984100u)|value;
            }
        }
        std::vector<uint32_t> reference;
        for(unsigned pass=0;pass<3;++pass) {
            job.clarity=pass!=0;
            job.reuse=pass==2;
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            VK(vkBeginCommandBuffer(xr.cb,&begin));
            vkCmdUpdateBuffer(xr.cb,host,0,2*bytes,pattern.data());
            VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            bar.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;bar.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&bar,0,nullptr,0,nullptr);
            // Mono gets no right buffer. Both direct and staged resolves must
            // operate on the full source while leaving the old right result alone.
            resolve.record(xr.cb,{host,mono ? VK_NULL_HANDLE : host},{0,bytes},packed,job,(mono || packed) && pass==1,mono);
            VkBufferCopy out{0,0,2*bytes};
            vkCmdCopyBuffer(xr.cb,resolve.result,host,1,&out);
            bar.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&bar,0,nullptr,0,nullptr);
            VK(vkEndCommandBuffer(xr.cb));
            VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            s.commandBufferCount=1;s.pCommandBuffers=&xr.cb;
            VK(vkQueueSubmit(xr.q,1,&s,{}));VK(vkQueueWaitIdle(xr.q));
            const auto* pixels=static_cast<const uint32_t*>(ptr);
            if(mono && pass) CHECK(pixels[job.stride]==reference[job.stride]);
            for(unsigned eye=0;eye<(mono ? 1u : 2u);++eye) {
                bool darker=false,lighter=false;
                for(unsigned k=eye*job.stride;k<eye*job.stride+count;++k) {
                    CHECK((pixels[k]&0xffffff00u)==(eye ? 0xc8642400u : 0x57984100u));
                    CHECK((pixels[k]&255)>=80 && (pixels[k]&255)<=140);
                    if(pass==1) {
                        const int delta=int(pixels[k]&255)-int(reference[k]&255);
                        CHECK(std::abs(delta)<=11);
                        darker|=delta<0;lighter|=delta>0;
                    }
                    if(pass==2) CHECK(pixels[k]==reference[k]);
                }
                if(pass==1) CHECK(darker && lighter);
            }
            reference.assign(pixels,pixels+2*w*h);
        }
    }
    // Feed identical A-B-A-B illumination to the previous and current
    // resolve rules. The two eyes move in opposite directions. A nearby
    // contour, a colored shift, alpha changes, text and a cut must survive.
    const auto lighting=[&](bool motion,bool stabilize)->int {
        auto job=gpu::Shape::make({w,h},{{4,0},{128,h}},true,64,false);
        job.native_light=stabilize;
        job.motion=motion;
        const auto norm=[](uint32_t y){return (y*65535u+23)/47;};
        const uint32_t strip=(norm(24)<<16)|norm(13);
        job.subtitles(strip,strip,0);
        CHECK(!job.contrast && job.strip[0] && job.strip[0]==job.strip[1]);
        unsigned low[2]{},high[2]{};
        for(unsigned pass=0;pass<7;++pass) {
            job.reuse=pass && pass!=4;
            std::vector<uint32_t> pattern(w*h,0xff00ff00);
            for(unsigned eye:{0u,1u}) {
                const auto base=eye ? job.right0 : job.left0;
                const unsigned delta=pass==5 ? 72 : pass==6 ? 62 : (pass%2)*16;
                const uint32_t gray=eye ? 165-delta : 64+delta;
                for(unsigned j=0;j<h;++j) for(unsigned i=0;i<64;++i) {
                    uint32_t px=0xbe000000u+0x10101u*gray;
                    if(i==11) px=0xffffffff;
                    if(i>=24 && i<32 && pass%2) px^=0x77000000u;
                    if(i>=40 && i<50) px=0xff924000u+gray;
                    pattern[base+j*w+i]=px;
                }
            }
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            VK(vkBeginCommandBuffer(xr.cb,&begin));
            vkCmdUpdateBuffer(xr.cb,host,0,bytes,pattern.data());
            VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            bar.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;bar.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&bar,0,nullptr,0,nullptr);
            resolve.record(xr.cb,{host,{}},{},true,job,pass%2==1);
            VkBufferCopy out{0,0,2*bytes};
            vkCmdCopyBuffer(xr.cb,resolve.result,host,1,&out);
            bar.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&bar,0,nullptr,0,nullptr);
            VK(vkEndCommandBuffer(xr.cb));
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount=1;submit.pCommandBuffers=&xr.cb;
            VK(vkQueueSubmit(xr.q,1,&submit,{}));VK(vkQueueWaitIdle(xr.q));
            for(unsigned eye:{0u,1u}) {
                const auto* pixels=static_cast<const uint32_t*>(ptr)+eye*job.stride;
                const auto base=eye ? job.right0 : job.left0;
                const auto value=pixels[1];
                CHECK((value>>24)==0xbeu && ((value&255u)*0x10101u)==(value&0xffffffu));
                if(pass==2) low[eye]=value&255u;
                if(pass==3) high[eye]=value&255u;
                if(pass==0 || pass==4 || pass==5) CHECK(value==pattern[base+1]);
                CHECK(pixels[17*64+1]==pattern[base+17*w+1]);
                if(stabilize) {
                    if(pass<6) for(unsigned i:{10u,11u,12u,27u,44u}) CHECK(pixels[i]==pattern[base+i]);
                }
            }
        }
        const auto l=int(high[0])-int(low[0]),r=int(low[1])-int(high[1]);
        std::printf("Illumination swing (motion=%d stabilized=%d): L=%d R=%d / 255\n",motion,stabilize,l,r);
        if(stabilize) CHECK(l>0 && l<=10 && r>0 && r<=10);
        else CHECK(l==16 && r==16);
        return 0;
    };
    CHECK(!lighting(false,false));
    CHECK(!lighting(false,true));
    resolve.release_images();
    CHECK(resolve.prepare(xr.d,vkGetDeviceProcAddr,xr.props,bytes,true));
    CHECK(!lighting(true,false));
    CHECK(!lighting(true,true));
    CHECK(resolve.previous && resolve.previous!=resolve.result);
    auto grade=gpu::Shape::make({w,h},{{4,1},{128,h-2}},true,64,false);
    const auto norm=[](uint32_t y){return (y*65535u+23)/47;};
    const uint32_t strip=(norm(24)<<16)|norm(13);
    grade.subtitles(strip,0,3);
    CHECK(!grade.contrast && !grade.strip[0] && !grade.strip[1]);
    grade.subtitles(strip,0xffff0000u,3);
    CHECK(!grade.contrast);
    grade.subtitles(strip,strip,0);
    CHECK(grade.strip[0] && grade.strip[1] && !grade.contrast);
    grade.subtitles(strip,strip,3);
    CHECK(grade.contrast==3 && grade.strip[0]==((23u<<16)|12u) && grade.strip[0]==grade.strip[1]);
    grade.motion=1;
    grade.weight=3;
    for(unsigned pass=0;pass<4;++pass) {
        std::vector<uint32_t> pattern(w*h,0xff00ff00u);
        for(unsigned eye=0;eye<2;++eye) {
            const auto base=eye ? grade.right0 : grade.left0;
            for(unsigned y=0;y<grade.height;++y) for(unsigned x=0;x<grade.width;++x) {
                const auto v=(eye ? 96 : 48) + (pass==2 && !eye ? 140 : 4*pass);
                pattern[base+y*w+x]=x==32 ? 0xffffffffu :
                    0xaa000000u|(0x010101u*(v-(x==11 || x==13 ? 12 : 0)));
            }
        }
        grade.reuse=(pass==1 || pass==2);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(xr.cb,&begin));
        vkCmdUpdateBuffer(xr.cb,host,0,bytes,pattern.data());
        VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        bar.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;bar.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&bar,0,nullptr,0,nullptr);
        const auto prior=resolve.result;
        resolve.record(xr.cb,{host,{}},{},true,grade,pass%2==1);
        CHECK(resolve.previous==prior && resolve.result!=prior);
        VkBufferCopy out{0,0,2*bytes};
        vkCmdCopyBuffer(xr.cb,resolve.result,host,1,&out);
        bar.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&bar,0,nullptr,0,nullptr);
        VK(vkEndCommandBuffer(xr.cb));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&xr.cb;
        VK(vkQueueSubmit(xr.q,1,&submit,{}));VK(vkQueueWaitIdle(xr.q));
        for(unsigned eye=0;eye<2;++eye) {
            const auto* pixels=static_cast<const uint32_t*>(ptr)+eye*grade.stride;
            const auto now=pattern[eye ? grade.right0 : grade.left0];
            CHECK(pixels[0]==now && pixels[63]==now);
            CHECK(pixels[17*64+32]==0xffffffffu);
            CHECK(pixels[17*64]<now && pixels[17*64]>>24==0xaau);
            const auto mid=pixels[6*64+12];
            if(pass==1) CHECK((mid&255u)<(now&255u) && (mid&255u)+4u>(now&255u));
            if(pass==3 || (pass==2 && !eye)) CHECK(mid==now);
        }
    }
    resolve.release_images();
    // Full packed guide planes, not the sparse head-collision depth samples.
    constexpr uint32_t nx=64,ny=32,count=nx*ny,outPixels=nx*ny*2+count/2;
    auto grid=gpu::Shape::make({nx,ny},{{},{nx,ny}},true,nx,true);
    CHECK(!grid.extend(2*ny,4ull*(outPixels-1),true));
    CHECK(grid.extend(2*ny,4ull*outPixels,true));
    CHECK(grid.dst_width==nx && grid.rows()==2*ny && grid.spacing()==outPixels);
    auto g2=gpu::Shape::make({2560,1440},{{},{2560,1440}},true,2472,true);
    CHECK(g2.extend(2416,4ull*(2472*2416+1280*1440),true));
    CHECK(g2.rows()==2416 && g2.dst_width==2472);
    CHECK(resolve.prepare(xr.d,vkGetDeviceProcAddr,xr.props,count*4,true,outPixels*4,true));
    CHECK(resolve.fidelity && resolve.fidelity_row && resolve.fidelity_row_base && resolve.fx_requested);
    CHECK(resolve.reconstruct && resolve.previous && resolve.write_constants);
    reconstruction::Camera cam;
    cam.y_sign=-1;
    for(int e=0;e<2;e++) for(int k:{0,5,10,15})
        cam.world_to_clip[e][k]=cam.clip_to_world[e][k]=1;
    CHECK(cam.valid());
    reconstruction::Transform tr;
    auto moved=cam;
    moved.world_to_clip[1][13]=.05f;
    CHECK(!tr.make(moved,cam));
    moved.clip_to_world[1][13]=-.05f;
    CHECK(tr.make(moved,cam) && tr.previous[1][13]==.05f && tr.previous[0][13]==0.f);
    CHECK(tr.make(cam,moved) && tr.previous[1][13]==-.05f);
    CHECK(tr.make(moved,cam,true) && tr.sibling[1][13]==.05f && tr.sibling[0][13]==-.05f);
    for(unsigned level=1;level<=5;level++) {
        auto q=grid;q.quality(level);
        CHECK(q.width<=q.dst_width && q.dst_width<=grid.dst_width && q.height<=q.rows() && q.rows()<=grid.rows());
        CHECK(q.spacing()==grid.spacing());
        if(level==5) CHECK(q.dst_width==q.width && q.rows()==q.height);
    }
    moved.jitter={.001f,-.002f};
    CHECK(tr.make(cam,moved) && tr.sample_uv[2]==.0005f && tr.sample_uv[3]==.001f);
    std::array<uint32_t,2*nx> spatial{};
    for(bool horizontal:{false,true})
    for(bool fx:{false,true}) {
    resolve.fx_requested=fx;
    resolve.history={};
    stamp=gpu::Shot{1,1,1,1,1,1,1,1,1,10'000'000};
    for(unsigned pass=0;pass<8;++pass) {
        auto job=grid;
        if(horizontal) job.dst_height=ny;
        job.guidance=pass<6 ? 2u:0u;
        job.native_light=1;
        constexpr auto band=(7u*2048u)|((10u*2048u)<<16);
        job.subtitles(band,band,0);
        CHECK(job.strip[0]==(7u|(10u<<16)) && job.strip[0]==job.strip[1]);
        const bool direct=pass!=7;
        if(pass==4) ++stamp.cut;
        // Use an actual movement that would invalidate unregistered color.
        if(pass==1) stamp.eyes[0].position[0]=.02f;
        if(pass==0) job.hud[0]=stock_regions::bounds(nx/2,ny,3,14,7,18);
        if(pass==1) job.mirror[1]=stock_regions::bounds(nx/2,ny,20,14,25,18);
        gpu::HudPlan hud;
        if(pass==5) {
            job.dst_width=48;job.dst_height=40;
            CHECK(!hud.make(job,48,40) && !hud.make(job,8192,8192));
            stock_regions::Patches clips;
            const auto key=stock_regions::bounds(nx/2,ny,1,1,3,3);
            clips.add({key,key});clips.add({key,key});clips.add({key,0});
            clips.add({key,stock_regions::bounds(nx/2,ny,20,10,22,12)});
            CHECK(hud.make(job,nx,ny*2,clips.read()) && hud.count==2);
        }
        job.reuse=job.guidance && resolve.history.begin(stamp,job,&cam,&job);
        CHECK(bool(job.reuse)==(pass==1 || pass==2 || pass==3));
        std::array<uint32_t,3*count> planes{};
        for(unsigned k=0;k<count;k++) {
            const bool left=k%nx<nx/2;
            planes[k]=(left ? 0xff203010u : 0xff90c060u)+pass*6;
            // Opposite, neutral pulses in the two eyes. Include a protected
            // text stripe, a hard cut in brightness, and changed coverage.
            if(k/nx>=4 && k/nx<=11) planes[k]=!pass ? 0xff606060u : left ? 0xff707070u:0xff505050u;
            if(k/nx>=20 && k/nx<24) planes[k]=pass ? 0xff808080u : 0xff404040u;
            if(k/nx>=24 && k/nx<28) planes[k]=pass ? 0x80707070u : 0xff606060u;
            if(horizontal && pass==1 && k/nx==13) planes[k]&=0x7fffffffu;
            planes[count+k]=pass==2 && left ? 0x3e800000u:0x3f000000u;
            if(pass==3 && !left) planes[2*count+k]=0x3c00u;
            if(!pass && k==(horizontal ? 16:15)*nx+15) planes[count+k]=0x3e800000u;
            if(k/nx==30 && k%4==1) planes[k]+=0x00202020u;
            if(pass==1 && k/nx==30 && k%nx==nx/2+5) planes[2*count+k]=0x7e00u;
        }
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(xr.cb,&begin));
        vkCmdUpdateBuffer(xr.cb,host,0,sizeof(planes),planes.data());
        VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        bar.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;bar.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&bar,0,nullptr,0,nullptr);
        resolve.record(xr.cb,{host,{}},{},true,job,direct,false,hud);
        CHECK(resolve.fx_dispatched==(fx && job.reuse));
        CHECK(resolve.fx_row==(fx && job.reuse && horizontal));
        VkBufferCopy copy{0,0,8*outPixels};
        vkCmdCopyBuffer(xr.cb,resolve.result,host,1,&copy);
        bar.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&bar,0,nullptr,0,nullptr);
        VK(vkEndCommandBuffer(xr.cb));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&xr.cb;
        VK(vkQueueSubmit(xr.q,1,&submit,{}));VK(vkQueueWaitIdle(xr.q));
        for(unsigned eye=0;eye<2;++eye) {
            const auto* samples=static_cast<const uint32_t*>(ptr)+eye*outPixels;
            const auto now=planes[eye*nx/2];
            const auto mid=samples[job.rows()/2*job.dst_width+job.dst_width/2];
            CHECK(samples[job.rows()*job.dst_width-1]==now);
            if(pass==1 && !eye) CHECK(samples[0]<now && samples[0]>=now-3);
            else CHECK(samples[0]==mid);
            if(pass==5) {
                const auto area=hud.patches[0].rects[eye];
                const auto count=area.extent.width*area.extent.height;
                const auto offset=job.rows()*job.dst_width;
                CHECK(count && offset+count<=2*ny*nx);
                CHECK(hud.patches[0].offset==offset && hud.patches[1].offset==offset+count);
                CHECK(samples[hud.patches[1].offset]==now);
                CHECK(samples[offset+count/2]==(eye ? 0xff505050u : 0xff707070u));
            }
            if(pass==1 && !eye) CHECK(mid==now); // one footprint tap across a depth edge
            else if(pass==1 || (pass==2 && eye)) CHECK(mid<now && mid>=now-3);
            else CHECK(mid==now);
            if(pass==1) {
                const auto scale=horizontal ? 1u:2u;
                const auto* detail=samples+30*scale*nx;
                auto* ref=spatial.data()+eye*nx;
                if(!fx) std::copy_n(detail,nx,ref);
                else CHECK(!std::equal(detail,detail+nx,ref));
                const auto pulse=samples[5*scale*nx+nx/2];
                CHECK(samples[16*scale*nx+(eye ? 45:10)]==now); // current mirror or departed UI
                CHECK(eye ? pulse==0xff545454u : pulse==0xff6c6c6cu);
                CHECK(samples[8*scale*nx+nx/2]==(eye ? 0xff505050u:0xff707070u));
                CHECK(samples[21*scale*nx+nx/2]==0xff808080u);
                CHECK(samples[25*scale*nx+nx/2]==0x80707070u);
                if(horizontal) {
                    CHECK(samples[12*nx+nx/2]==now); // opaque side of a translucent edge
                    CHECK(samples[13*nx+nx/2]==(now&0x7fffffffu));
                }
            }
            if(job.guidance) CHECK(samples[2*ny*nx]==planes[count+eye*nx/2]);
        }
        resolve.history.delivered(stamp.schedule,stamp.first,pass!=4);
        ++stamp.first;++stamp.last;++stamp.schedule;stamp.display+=16'000'000;
    }
    }
    // A neutral brightness difference may be reduced, not a disocclusion,
    // transparent edge, mismatched motion field, glyph or subtitle.
    for(unsigned level:{2u,4u,5u}) {
        resolve.history={};
        resolve.fx_requested=level!=2;
        for(int pass=0;pass<2;++pass) {
            auto job=grid;job.quality(level);
            job.native_light=1u|(level<<1)|32u;
            job.guidance=2;
            const uint32_t text=(11u*2048u)|((13u*2048u)<<16);
            job.subtitles(text,text,0);
            job.hud[0]=stock_regions::bounds(nx/2,ny,10,25,20,29);
            job.reuse=resolve.history.begin(stamp,job,&cam,&job);
            CHECK(job.reuse==pass);
            std::array<uint32_t,3*count> planes{};
            for(unsigned i=0;i<count;++i) {
                const bool right=i%nx>=nx/2;
                const auto y=i/nx;
                planes[i]=right ? 0xff767676u : 0xff666666u;
                if(y>=20 && y<23) planes[i]&=0x7fffffffu;
                planes[count+i]=y>=7 && y<10 && right ? 0x3e800000u : 0x3f000000u;
                if(right && y>=15 && y<18) planes[2*count+i]=0x3c00u;
                if(level==5) {
                    const auto x=i%(nx/2);
                    if(x>=3 && x<=5 && y>=2 && y<=4)
                        planes[i]=x==5 ? 0xff949494u : x==4 && y==3 ? 0xff808080u : 0xff606060u;
                }
            }
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            VK(vkBeginCommandBuffer(xr.cb,&begin));
            vkCmdUpdateBuffer(xr.cb,host,0,sizeof(planes),planes.data());
            VkMemoryBarrier fence{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            fence.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            fence.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                0,1,&fence,0,nullptr,0,nullptr);
            resolve.record(xr.cb,{host,{}},{},true,job,true,false,{});
            VkBufferCopy copy{0,0,8*outPixels};
            vkCmdCopyBuffer(xr.cb,resolve.result,host,1,&copy);
            fence.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(xr.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                0,1,&fence,0,nullptr,0,nullptr);
            VK(vkEndCommandBuffer(xr.cb));
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount=1;submit.pCommandBuffers=&xr.cb;
            VK(vkQueueSubmit(xr.q,1,&submit,{}));VK(vkQueueWaitIdle(xr.q));
            for(unsigned e=0;e<2;++e) {
                const auto* samples=static_cast<const uint32_t*>(ptr)+e*outPixels;
                const auto sample=[&](unsigned y){return samples[(y*job.rows()/ny)*job.dst_width+job.dst_width/2];};
                const auto original=e ? 0xff767676u:0xff666666u;
                if(pass) {
                    int delta=int(sample(4)&255u)-int(original&255u);
                    CHECK(e ? delta<0 && delta>=-5 : delta>0 && delta<=5);
                } else CHECK(sample(4)==original);
                CHECK(sample(8)==original && sample(12)==original && sample(16)==original);
                CHECK(sample(21)==(original&0x7fffffffu) && sample(27)==original);
                if(level==5) {
                    const auto pixel=samples[3*job.dst_width+4]&255u;
                    CHECK(pass ? pixel>128 && pixel<=133 : pixel==128);
                }
            }
            resolve.history.delivered(stamp.schedule,stamp.first,true);
            ++stamp.first;++stamp.last;++stamp.schedule;stamp.display+=16'000'000;
        }
    }
    std::puts("Native: matched lighting with depth, motion, text and coverage protection passed");
    resolve.release();
    std::puts("Native FidelityFX: per-eye accumulation, footprint rejection and fallback passed");
    std::puts("Native 2D: independent edges, guide depth, motion mismatch, camera cut and failed delivery passed");
    std::puts("Reproject: ping-pong, independent occlusion rejection, subtitle contrast and cut reset passed");
    std::puts("Mono: full-width direct and staged single-view resolves passed");
    std::puts("Clarity: soft edges, alpha, crop, eye separation and stable history passed");
    std::puts("Native: separated tiles, bounded temporal reuse, camera cut, rejection and failed delivery passed");
    return 0;
}

int check_marker_gpu(VkDevice,VkQueue,VkCommandBuffer,const VkPhysicalDeviceMemoryProperties&,const char*,const char*,const char*);
int check_mv_gpu(VkDevice,VkQueue,VkCommandBuffer,VkCommandPool,const VkPhysicalDeviceMemoryProperties&,
                 const char*,const char*,const char*,uint32_t,float);

// Exercise the production depth transfer, including nonzero offsets and
// re-recording, without a game capture. Each patch has a unique exact float.
static int check_depth(Driver& g,VkFormat format) {
    const auto d=g.d;
    constexpr VkExtent2D eye{256,192}, full{eye.width*2,eye.height};
    const bool guide=format!=VK_FORMAT_D32_SFLOAT_S8_UINT;
    const bool velocity=format==VK_FORMAT_R16G16_SFLOAT;
    constexpr uint32_t prefix=64;
    const uint32_t words=guide ? full.width*full.height : atlas::DepthGuard::count,total=words+prefix*2;
    const VkImageUsageFlags usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|
        (velocity ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    VkImageFormatProperties supported{};
    if(vkGetPhysicalDeviceImageFormatProperties(g.pd,format,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
                                               usage,0,&supported)!=VK_SUCCESS) return 77;
    struct Api {
        PFN_vkCreateBuffer CreateBuffer{vkCreateBuffer};
        PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements{vkGetBufferMemoryRequirements};
        PFN_vkAllocateMemory AllocateMemory{vkAllocateMemory};
        PFN_vkBindBufferMemory BindBufferMemory{vkBindBufferMemory};
        PFN_vkCmdPipelineBarrier CmdPipelineBarrier{vkCmdPipelineBarrier};
        PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer{vkCmdCopyImageToBuffer};
        PFN_vkDestroyBuffer DestroyBuffer{vkDestroyBuffer};
        PFN_vkFreeMemory FreeMemory{vkFreeMemory};
    };
    struct Objects {
        VkDevice d;
        VkImage image{};
        VkImageView view{};
        VkBuffer buffer{};
        VkDeviceMemory depth{},host{};
        VkRenderPass pass{};
        VkFramebuffer fb{};
        VkFence fence{};
        void* data{};
        atlas::GuidePool pool{};
        ~Objects() {
            for(auto& entry:pool.entries) pool.free(Api{},d,entry);
            if(data) vkUnmapMemory(d,host);
            vkDestroyFence(d,fence,nullptr);
            vkDestroyFramebuffer(d,fb,nullptr);
            vkDestroyRenderPass(d,pass,nullptr);
            vkDestroyImageView(d,view,nullptr);
            vkDestroyImage(d,image,nullptr);
            vkDestroyBuffer(d,buffer,nullptr);
            vkFreeMemory(d,depth,nullptr);
            vkFreeMemory(d,host,nullptr);
        }
    } o{d};
    const auto allocate=[&](VkMemoryRequirements r,VkMemoryPropertyFlags bits,VkDeviceMemory& m) -> int {
        for(unsigned i=0;i<g.props.memoryTypeCount;++i) {
            if((r.memoryTypeBits&(1u<<i)) && (g.props.memoryTypes[i].propertyFlags&bits)==bits) {
                VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                a.allocationSize=r.size;a.memoryTypeIndex=i;
                VK(vkAllocateMemory(d,&a,nullptr,&m));
                return 0;
            }
        }
        return 77;
    };
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType=VK_IMAGE_TYPE_2D;image.format=format;
    image.extent={full.width,full.height,1};image.mipLevels=image.arrayLayers=1;
    image.samples=VK_SAMPLE_COUNT_1_BIT;
    image.usage=usage;
    VK(vkCreateImage(d,&image,nullptr,&o.image));
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(d,o.image,&req);
    if(int rc=allocate(req,0,o.depth)) return rc;
    VK(vkBindImageMemory(d,o.image,o.depth,0));
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image=o.image;view.format=format;view.viewType=VK_IMAGE_VIEW_TYPE_2D;
    const VkImageAspectFlags aspect=velocity ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    view.subresourceRange={guide ? aspect : aspect|VK_IMAGE_ASPECT_STENCIL_BIT,0,1,0,1};
    VK(vkCreateImageView(d,&view,nullptr,&o.view));
    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size=total*sizeof(float);
    buffer.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VK(vkCreateBuffer(d,&buffer,nullptr,&o.buffer));
    vkGetBufferMemoryRequirements(d,o.buffer,&req);
    if(int rc=allocate(req,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,o.host)) return rc;
    VK(vkBindBufferMemory(d,o.buffer,o.host,0));
    VK(vkMapMemory(d,o.host,0,buffer.size,0,&o.data));
    VkAttachmentDescription attachment{};
    attachment.format=format;attachment.samples=VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp=attachment.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp=VK_ATTACHMENT_STORE_OP_STORE;attachment.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.finalLayout=guide && !velocity ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    VkAttachmentReference ref{0,velocity ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL :
                                          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    if(velocity) {sub.pColorAttachments=&ref;sub.colorAttachmentCount=1;}
    else sub.pDepthStencilAttachment=&ref;
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.pAttachments=&attachment;pass.attachmentCount=pass.subpassCount=1;pass.pSubpasses=&sub;
    VK(vkCreateRenderPass(d,&pass,nullptr,&o.pass));
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass=o.pass;fb.width=full.width;fb.height=full.height;fb.layers=fb.attachmentCount=1;
    fb.pAttachments=&o.view;
    VK(vkCreateFramebuffer(d,&fb,nullptr,&o.fb));
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK(vkCreateFence(d,&fence,nullptr,&o.fence));
    o.pool.props=g.props;
    VkBuffer first{};
    reconstruction::Pin inFlight;
    for(unsigned frame=0;frame<3;++frame) {
        reconstruction::Pin pin;
        if(guide) {
            pin=o.pool.acquire(Api{},d,words*4ull);
            CHECK(pin && (!first || first==pin->buffer));
            first=pin->buffer;
            if(!inFlight) inFlight=o.pool.acquire(Api{},d,words*4ull);
            CHECK(inFlight && inFlight->buffer!=first);
        }
        auto mapped=static_cast<float*>(o.data);
        std::fill_n(mapped,total,-1.f);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VK(vkBeginCommandBuffer(g.cb,&begin));
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rp.renderPass=o.pass;rp.framebuffer=o.fb;rp.renderArea.extent=full;
        VkClearValue clear{};
        rp.clearValueCount=1;rp.pClearValues=&clear;
        vkCmdBeginRenderPass(g.cb,&rp,VK_SUBPASS_CONTENTS_INLINE);
        const auto value=[&](unsigned patch) {return float(1+patch+atlas::DepthGuard::patches*frame)/128.f;};
        unsigned patch{};
        if(guide) {
            for(int tile=0;tile<2;++tile) {
                VkClearAttachment a{};
                a.aspectMask=aspect;
                const bool bright=(frame+tile)%2;
                if(velocity) {
                    a.clearValue.color.float32[0]=bright ? .5f : .25f;
                    a.clearValue.color.float32[1]=-.5f;
                } else a.clearValue.depthStencil.depth=bright ? .5f : .25f;
                VkClearRect r{{{int(eye.width)*tile,0},eye},0,1};
                vkCmdClearAttachments(g.cb,1,&a,1,&r);
            }
        } else for(auto x0:{0,256}) for(auto y:{48,96,144,24,168}) for(auto x:{64,128,192}) {
            VkClearAttachment a{};
            a.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
            a.clearValue.depthStencil.depth=value(patch++);
            VkClearRect rect{{{x0+x-2,y-2},{4,4}},0,1};
            vkCmdClearAttachments(g.cb,1,&a,1,&rect);
        }
        vkCmdEndRenderPass(g.cb);
        if(guide) {
            atlas::GuidePool::snapshot(Api{},g.cb,o.image,full,pin->buffer,!velocity);
            VkBufferCopy copy{0,prefix*4,pin->bytes};
            vkCmdCopyBuffer(g.cb,pin->buffer,o.buffer,1,&copy);
            VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(g.cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&b,0,nullptr,0,nullptr);
        } else atlas::record_depth_copy(g.cb,o.image,eye,o.buffer,prefix*sizeof(float),vkCmdPipelineBarrier,vkCmdCopyImageToBuffer);
        VK(vkEndCommandBuffer(g.cb));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;submit.pCommandBuffers=&g.cb;
        VK(vkQueueSubmit(g.q,1,&submit,o.fence));
        VK(vkWaitForFences(d,1,&o.fence,VK_TRUE,UINT64_MAX));
        VK(vkResetFences(d,1,&o.fence));
        VK(vkResetCommandBuffer(g.cb,0));
        for(unsigned n=0;n<total;++n) {
            if(n<prefix || n>=prefix+words) CHECK(mapped[n]==-1.f);
            else if(!guide) CHECK(mapped[n]==value((n-prefix)/16));
            else {
                const bool bright=(frame+((n-prefix)%full.width)/eye.width)%2;
                if(velocity) {
                    uint32_t word{};
                    std::memcpy(&word,mapped+n,sizeof(word));
                    CHECK(word==(bright ? 0xb8003800u : 0xb8003400u));
                } else CHECK(mapped[n]==(bright ? .5f : .25f));
            }
        }
    }
    if(guide) std::puts(velocity ? "Both RG16F motion tiles and slot reuse passed" :
                                  "Both D32 depth tiles and slot reuse passed");
    else std::puts("Both depth tiles: all 1440 samples and both slot boundaries matched across three recordings");
    return 0;
}

int main(int argc,char** argv) {
    if(argc==2 && !strcmp(argv[1],"--depth")) {
        Driver gpu;
        if(int ret=gpu.init(Driver::Task::Depth)) return ret;
        for(auto format:{VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_D32_SFLOAT,VK_FORMAT_R16G16_SFLOAT})
            if(auto result=check_depth(gpu,format)) return result;
        return 0;
    }
    if((argc==4 && !strcmp(argv[1],"--multiview")) || (argc==5 && !strcmp(argv[1],"--multiview-quality"))) {
        Driver gpu;
        if(int ret=gpu.init(Driver::Task::Multiview)) return ret;
        return check_mv_gpu(gpu.d,gpu.q,gpu.cb,gpu.pool,gpu.props,argv[2],argv[3],argc==5 ? argv[4] : nullptr,
                            gpu.timestamp_bits,gpu.timestamp_period);
    }
    if(argc==3 || argc==4) {
        Driver gpu;
        if(int ret=gpu.init(Driver::Task::Marker)) return ret;
        return check_marker_gpu(gpu.d,gpu.q,gpu.cb,gpu.props,argv[argc-2],argv[argc-1],argc==4 ? argv[1] : "");
    }
    CHECK(argc==1);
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
    for(int a=-2;a<=2;++a) for(int b=-2;b<=2;++b)
        CHECK(regions({640,405},true,a,b));
    CHECK(regions({1700,1080},true,0,0,true));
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
    const bool storage=game.id.storage && xr.id.storage;
    for(auto& lane:lanes) {
        lane=std::make_shared<gpu::Lane>();
        lane->game={game.d,game.family,vkGetDeviceProcAddr};
        lane->xr={xr.d,xr.family,vkGetDeviceProcAddr};
        CHECK(lane->build(bytes,game.props,xr.props,storage));
    }
    VkBuffer buffer{};
    VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    create.size=bytes*2;create.usage=gpu::usage|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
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
        const bool direct=storage && pass%4==3;
        const auto read=direct ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT;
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
            gpu::Lane::transfer(lane.xr,vkCmdPipelineBarrier,xr.cb,true,read);
        }
        // Alternate the raw transfer and the two independent inputs through
        // the production resolve. Both must retain all four bytes per pixel.
        if(pass%2) {
            auto job=shape;
            job.clarity=pass>=24;
            resolve.record(xr.cb,{lanes[0]->xr.buffer,lanes[1]->xr.buffer},{},false,job,direct);
            VkBufferCopy pair{0,0,2*bytes};
            vkCmdCopyBuffer(xr.cb,resolve.result,buffer,1,&pair);
        } else for(unsigned n=0;n<2;++n) {
            VkBufferCopy region{0,n*bytes,bytes};
            vkCmdCopyBuffer(xr.cb,lanes[n]->xr.buffer,buffer,1,&region);
        }
        for(auto& lane:lanes)
            gpu::Lane::transfer(lane->xr,vkCmdPipelineBarrier,xr.cb,false,read);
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
    std::puts(storage ? "12 direct storage pairs verified" : "Transfer-only driver");
    std::puts("Two Vulkan devices: 24 raw + 24 resolved stereo pairs matched byte-for-byte");
}
