#include "engine/PrivateCameraResources.hpp"
#include "engine/PrivateNativeCameraObserver.hpp"
#include "engine/PrivateSkinningReach.hpp"
#include "runtime/StockDisplayMode.hpp"
#include "runtime/StockDisplayLaunch.hpp"

#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <iostream>
#include <string_view>
#include <thread>

using namespace detroitvr;
namespace {
template<class T> T h(uintptr_t x) { return reinterpret_cast<T>(x); }
void check(bool x, const char* why) { if (!x) { std::cerr << why << '\n'; std::exit(1); } }

void stock_native_target_tests() {
    using Route=StockDisplayLaunch;
    constexpr auto simulator=L"C:\\test\\openxr_simulator.json";
    static_assert(display_launch(L"locked",L"",L"1",simulator,L"1")==Route::Targets);
    static_assert(display_launch(L"locked",L"",L"geometry",simulator,L"1")==Route::Geometry);
    static_assert(display_launch(L"locked",L"1",L"geometry",simulator,L"1")==Route::Invalid);
    static_assert(!display_runtime(Route::Geometry,true,false,"Windows Mixed Reality Runtime"));
    static_assert(!display_runtime(Route::Geometry,false,false,"OpenXR Simulator Runtime"));
    static_assert(display_runtime(Route::Geometry,true,false,"OpenXR Simulator Runtime"));
    static_assert(display_launch(L"locked",L"",L"",simulator,L"1")==Route::Simulator);
    static_assert(display_launch(L"locked",L"",L"1",simulator,L"")==Route::Invalid);
    static_assert(display_launch(L"",L"1",L"",L"",L"")==Route::Headset);
    static_assert(display_launch(L"",L"1",L"1",L"",L"")==Route::Invalid);
    static_assert(display_launch(L"locked",L"1",L"",simulator,L"1")==Route::Invalid);
    static_assert(display_launch(L"",L"1",L"",simulator,L"")==Route::Invalid);
    constexpr auto wmr="Windows Mixed Reality Runtime";
    static_assert(display_launch(L"locked",L"",L"atlas",simulator,L"1")==Route::Atlas);
    static_assert(display_launch(L"single",L"",L"atlas",simulator,L"1")==Route::NativeFrame);
    static_assert(display_launch(L"single",L"1",L"atlas",simulator,L"1")==Route::Invalid);
    static_assert(display_launch(L"single",L"",L"atlas",L"",L"1")==Route::Invalid);
    static_assert(display_launch(L"single",L"",L"",simulator,L"1")==Route::Invalid);
    static_assert(!display_runtime(Route::NativeFrame,false,false,wmr));
    static_assert(!display_runtime(Route::NativeFrame,true,true,wmr));
    static_assert(!display_runtime(Route::NativeFrame,true,false,"OpenXR Simulator Runtime"));
    static_assert(display_runtime(Route::NativeFrame,false,false,"OpenXR Simulator Runtime"));
    static_assert(display_launch(L"",L"",L"",L"",L"",L"1")==Route::NativeHeadset);
    static_assert(display_launch(L"",L"1",L"",L"",L"",L"1")==Route::Invalid);
    static_assert(display_launch(L"",L"",L"",L"",L"",L"0")==Route::Invalid);
    static_assert(display_launch(L"single",L"",L"atlas",simulator,L"1",L"1")==Route::Invalid);
    static_assert(display_launch(L"",L"",L"",simulator,L"",L"1")==Route::Invalid);
    static_assert(display_runtime(Route::NativeHeadset,false,false,wmr,true));
    static_assert(!display_runtime(Route::NativeHeadset,false,false,wmr));
    static_assert(!display_runtime(Route::NativeHeadset,false,true,wmr,true));
    static_assert(!display_runtime(Route::NativeHeadset,true,false,wmr,true));
    static_assert(!display_runtime(Route::NativeHeadset,false,false,"OpenXR Simulator Runtime",true));
    static_assert(!display_runtime(Route::Off,false,false,wmr,true));
    static_assert(!display_runtime(Route::Headset,true,true,wmr,true));
    static_assert(display_runtime(Route::Off,false,false,wmr));
    static_assert(display_runtime(Route::Headset,true,true,wmr));
    static_assert(!display_runtime(Route::Headset,true,true,"OpenXR Simulator Runtime"));
    static_assert(!display_runtime(Route::Targets,true,false,wmr));
    static_assert(!display_runtime(Route::Off,false,true,wmr));
    static_assert(!display_runtime(Route::Headset,false,true,wmr));
    using Bank=StockNativeTargets;
    struct Pool {
        uint64_t address=123;
        uint32_t width=1920,height=1080,format=97;
        Bank::Slots slots{};
        unsigned created{},failure{},released{};
        std::array<uint64_t,12> order{};
        bool conflict{},overlap{},padded{};
        bool matches(Bank::Slots want) const {return slots==want;}
        bool replace(Bank::Slots want,Bank::Slots next) {
            if(conflict || !matches(want)) return false;
            slots=next;
            return true;
        }
        bool allocate(uint64_t& texture,uint64_t& target,Bank::Binding& binding) {
            check(matches({}),"no partially installed targets during allocation");
            const uint64_t n=++created;
            texture=10+n;
            if(failure==n) return false;
            target=20+n;
            binding={30+n,40+n,padded ? n : 50,overlap ? 0 : 100*n,
                padded ? Bank::storage_budget/Bank::count+1 : 100,60+n,70+n,80};
            return true;
        }
        bool remove(bool wrapper,uint64_t& value) {
            check(released<order.size() && matches({}) && (value>20)==wrapper,"withdraw bank before releasing owned objects");
            order[released++]=std::exchange(value,0);
            return true;
        }
    };
    Bank bank;
    check(!Bank::supported(3840,2160) && !Bank::supported(UINT32_MAX,1),"oversize eye bank rejected");
    for(unsigned i=1;i<=Bank::count;++i) {
        Pool p;
        p.failure=i;
        check(!bank.build(p) && !bank.pool && p.released==i*2-1,"rollback includes partial texture");
    }
    Pool aliased;
    aliased.overlap=true;
    check(!bank.build(aliased) && aliased.released==4,"two images cannot alias a suballocation");
    Pool padded;
    padded.padded=true;
    check(!bank.build(padded) && padded.released==12,"driver padding included in storage budget");
    Pool busy;
    busy.slots.textures[3]=42;
    check(!bank.build(busy) && !busy.created,"never replace a non-empty bank");
    busy.slots={};busy.slots.targets[5]=42;
    check(!bank.build(busy) && !busy.created,"never overwrite the UI target");
    Pool p;
    p.conflict=true;
    check(!bank.build(p) && p.released==12,"failed publication unwinds registration");
    p={};
    for(int i=0;i<2;++i) {
        p={};
        check(bank.build(p) && !bank.build(p) && p.created==6 && p.slots==bank.slots,"one complete publication per lifetime");
        check(p.slots.packed()==Bank::Raw{21,22,23,24,11,12,13,14,25,26,15,16},"world and UI slot layout");
        ++p.slots.targets[1];
        check(!bank.retire(p) && !p.released,"mismatched bank left alone");
        --p.slots.targets[1];
        check(bank.retire(p) && !bank.retire(p) && !bank.pool && p.matches({}) &&
            p.order==std::array<uint64_t,12>{26,25,24,23,22,21,16,15,14,13,12,11},"resize retires once, views before backing");
    }

    PrivateCameraResources r;
    const auto memory=h<VkDeviceMemory>(1);
    const auto image=h<VkImage>(2);
    const auto view=h<VkImageView>(3);
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};a.allocationSize=8192;
    r.memory(memory,a);
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ii.imageType=VK_IMAGE_TYPE_2D;
    ii.extent={16,16,1};ii.format=VK_FORMAT_R16G16B16A16_SFLOAT;ii.mipLevels=ii.arrayLayers=1;
    ii.samples=VK_SAMPLE_COUNT_1_BIT;ii.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    r.image(image,ii);r.bind_image_memory(image,memory,4096,4096);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image=image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=ii.format;
    vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    r.image_view(view,vi);
    Bank::Binding b{2,3};
    const auto verify=[&] {return r.native_eye_storage(b,16,16,ii.format);};
    check(!verify() && b.valid() && b.offset==4096 && b.size==4096,"ledger-backed RGBA16F target");
    bank.storage[0]=b;
    r.survey_native_targets(bank);
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.attachmentCount=1;fi.pAttachments=&view;
    r.framebuffer(h<VkFramebuffer>(4),fi);
    check(r.native_target_framebuffers()==std::pair<uint64_t,uint32_t>{1,1},"detect bank framebuffer attachment");
    const auto other=h<VkImage>(5);
    r.image(other,ii);r.bind_image_memory(other,memory,0,4096);
    check(!verify(),"nonoverlapping suballocations permitted");
    const auto buffer=h<VkBuffer>(6);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=4096;bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    r.buffer(buffer,bi);r.bind_memory(buffer,memory,4096);
    check(verify()!=nullptr,"overlapping buffer rejected");
    r.destroy_buffer(buffer);
    r.destroy_image_view(view);r.image_view(view,vi);
    check(verify()!=nullptr,"stale view generation rejected");
}

void stock_depth_sample_tests() {
    using R=PrivateCameraResources;
    using C=R::RecordedCameraCommand;
    R::StockDepthSamples samples{};
    C draw{};
    draw.potential_work=draw.attachment_writes_only=draw.buffer_bindings_complete=true;
    draw.indexed=C::IndexedArguments{3,1,0,0,31};
    draw.buffers.resize(2);
    auto& rows=draw.buffers[0];
    auto& matrices=draw.buffers[1];
    rows.binding_generation=matrices.binding_generation=1;
    rows.read_only=matrices.read_only=true;
    rows.stages=matrices.stages=VK_SHADER_STAGE_VERTEX_BIT;
    rows.binding=52;rows.range=32*48;rows.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    matrices.set=1;matrices.binding=24;matrices.range=8*256;
    matrices.camera_role=QuanticCameraBufferRole::GeneratedMatrices;
    matrices.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    samples.observe(draw);
    draw.original_matrix_reader=true;
    draw.attachment_writes_only=false;
    samples.observe(draw);
    check(!samples.attempts,"non-reader and storage writer must not consume depth samples");
    draw.attachment_writes_only=true;
    matrices.binding_generation=0;
    samples.observe(draw);
    matrices.binding_generation=1;
    rows.update_after_bind=true;
    samples.observe(draw);
    rows.update_after_bind=false;
    draw.indexed=C::IndexedArguments{3,2,0,0,31};
    samples.observe(draw);
    check(!samples.full() && !samples.coverage,"unresolved bindings and overflowing rows are not coverage");
    draw.indexed.reset();
    samples.observe(draw);
    check(samples.full() && !samples.coverage,"unresolved sampling remains bounded");
    samples={};
    draw.indexed=C::IndexedArguments{3,1,0,0,31};
    samples.observe(draw);
    check(samples.full() && samples.attempts==1,"last valid row is sufficient for a direct sample");
    samples={};
    matrices.update_after_bind=true;
    samples.observe(draw);
    check(!samples.full() && samples.coverage==1,"an update-after-bind matrix buffer still needs a backup");
    matrices.update_after_bind=false;
    samples={};
    draw.buffer_bindings_complete=false;
    draw.position_table.emplace();
    samples.observe(draw);
    check(!samples.full() && samples.coverage==1,"keep a backup for deferred geometry");
    samples.observe(draw);
    check(samples.full(),"two deferred geometry candidates");
    samples={};
    draw.position_table.reset();
    draw.buffer_bindings_complete=true;
    draw.indexed=C::IndexedIndirectSource{};
    samples.observe(draw);
    check(!samples.full() && samples.coverage==1,"keep a backup for indirect arguments");
    samples.observe(draw);
    check(samples.full(),"two indirect candidates");
}

void flat_diagnostic_tests() {
    using namespace PrivateSkinningReach;
    std::array<Group,4> groups{{{1u<<20,0,0,96},{1u<<20,0,0,96},{1u<<20,0,0,96},{(2u<<20)|3u,0,0,1}}};
    std::array<Row,3> rows{};
    rows[1][0]=10;rows[1][3]=25;rows[1][7]=27;rows[1][10]=2;
    rows[2][0]=44;rows[2][3]=99999; // unused with no active blendshapes
    const auto run=[&](uint32_t count) {
        return inspect(count,
            [&](uint32_t i,Group& g){if(i>=groups.size()) return false;g=groups[i];return true;},
            [&](uint32_t i,Row& r){if(i>=rows.size()) return false;r=rows[i];return true;});
    };
    const auto value=run(4);
    check(value && value->active_groups==3 && value->rows==2 &&
        value->required_b25.count()==2 && value->required_b25.test(10) && value->required_b25.test(44) &&
        value->possible_b25.count()==4 && value->possible_b25.test(25) && value->possible_b25.test(27) &&
        !value->possible_b25.test(48),"B25 inspection follows active groups and includes optional blendshape references");
    check(!run(5) && !run(max_dispatch_groups+1),"short dispatch data and out-of-budget dispatches give no B25 audit");
    SetFilter filter;
    constexpr uint64_t first=0x10000200,second=0x20000300;
    check(!filter.could_contain(first),"a fresh skinning filter starts empty");
    filter.add(first);filter.add(second);filter.add(first);
    check(filter.could_contain(first) && filter.could_contain(second),"each published set stays visible through other descriptor allocations");
    filter.reset();
    check(!filter.could_contain(first) && !filter.could_contain(second),"device reset clears diagnostic membership");
    rows[1][7]=1000;check(!run(4),"out-of-range possible B25 slot gives no partial audit");
    using namespace flat_recorder;
    {Scope scope(Phase::ShaderRecord);}
    check(take()[size_t(Phase::ShaderRecord)].calls==0,"timing is off by default");
    enabled.store(true);
    {Scope scope(Phase::ShaderRecord);Scope nested(Phase::ShaderBuffers);}
    enabled.store(false);
    const auto stats=take();
    check(stats[size_t(Phase::ShaderRecord)].calls==1 && stats[size_t(Phase::ShaderBuffers)].calls==1 &&
        take()[size_t(Phase::ShaderRecord)].calls==0,"timing reports nested scopes separately and drains completed counts");
}

void descriptor_page_tests() {
    using Pages=PrivateDescriptorPages<uint32_t>;
    Pages batch;
    const auto value=[](uint32_t i){return 100+i;};
    Pages scalar;
    check(scalar.put({52,0},4,true)==Pages::Put::NewPage,"scalar page");
    const auto* first=scalar.find({52,0});
    check(first && scalar.put_range(52,2,30,0,value) && scalar.find({52,0})==first && *first==4 &&
        !scalar.find({52,1}) && *scalar.find({52,31})==129 && scalar.size()==31 && scalar.page_count()==1,
        "growing scalar binding preserves its first element, holes and page budget");
    check(batch.put_range(34,31,34,3,value) && batch.page_count()==3 && batch.size()==34 &&
        !batch.find({34,30}) && !batch.find({34,65}) && *batch.find({34,64})==133,
        "bulk write covers partial pages and exactly one full page without filling holes");
    check(batch.put_range(34,62,3,0,value) && batch.size()==34 && *batch.find({34,63})==101 &&
        *batch.find({34,64})==102 && !batch.put_range(33,62,3,0,value) && !batch.find({33,62}),
        "bulk rewrite of existing pages consumes no additional budget");
    check(!batch.put_range(34,UINT32_MAX,2,1,value) && !batch.find({34,0}) && batch.size()==34,
        "overflow never aliases a low descriptor slot");
    Pages table;
    check(table.put({1,31},11,true)==Pages::Put::NewPage &&
        table.put({1,32},12,false)==Pages::Put::Full &&
        table.put({1,31},21,false)==Pages::Put::Updated &&
        table.put({1,32},22,true)==Pages::Put::NewPage &&
        table.put({2,31},31,true)==Pages::Put::NewPage,
        "writes across page and binding boundaries respect the allocation budget");
    check(!table.find({1,30}) && !table.find({2,32}) && *table.find({1,31})==21 && *table.find({1,32})==22 &&
        table.size()==3 && table.page_count()==3,"unwritten slots stay absent and overwrites do not consume capacity");
    std::vector<std::pair<uint32_t,uint32_t>> keys;
    table.visit([&](auto key,uint32_t) {keys.push_back(key);return true;});
    check(keys==std::vector<std::pair<uint32_t,uint32_t>>{{1,31},{1,32},{2,31}},
        "descriptor iteration retains ascending binding and element order");
    unsigned visits{};
    table.visit_binding(2,[&](auto,uint32_t) {++visits;return true;});
    check(visits==1,"binding-scoped iteration never visits another binding");
    visits=0;
    const auto consume=[&](uint32_t slot,uint32_t value) {++visits;return value==slot;};
    uint32_t missing=UINT32_MAX;
    check(!table.visit_dense_prefix(1,33,consume,&missing) && !visits && missing==0,
        "identify first missing slot before resource resolution");
    for(uint32_t slot{};slot<33;++slot) table.put({1,slot},slot,true);
    check(table.visit_dense_prefix(1,33,consume) && visits==33,"visit the exact dense prefix across the page boundary");
    check(!table.visit_dense_prefix(1,34,consume,&missing) && visits==33 && missing==33,
        "report missing tail on the second page without resolving the prefix again");
    visits=0;missing=UINT32_MAX;
    const auto stop_early=[&](uint32_t slot,uint32_t) {++visits;return slot!=17;};
    check(!table.visit_required_prefix(1,34,stop_early,missing) && visits==18 && missing==UINT32_MAX,
        "an invalid required resource precedes a later unwritten slot");
    visits=0;
    check(!table.visit_required_prefix(1,34,consume,missing) && visits==33 && missing==33,
        "required prefix walks each populated slot once across pages and reports the first hole");

    PrivateCameraResources r;
    r.enable_draw_journal();
    const auto buffer=h<VkBuffer>(401);
    const auto layout=h<VkDescriptorSetLayout>(402);
    const auto pool=h<VkDescriptorPool>(403);
    constexpr uint32_t count=32768;
    VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};b.size=4096;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    r.buffer(buffer,b);
    const VkDescriptorSetLayoutBinding binding{24,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,count,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};l.bindingCount=1;l.pBindings=&binding;
    r.layout(layout,l);
    VkDescriptorPoolCreateInfo p{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};r.pool(pool,p);
    const std::vector<VkDescriptorBufferInfo> descriptors(count,{buffer,0,4096});
    // The retail hallway reached 32,768 pages and then permanently disabled
    // the recorder. Exercise a live inventory larger than that, not just startup.
    constexpr uint32_t sets=36;
    for(uint32_t n{};n<sets;++n) {
        const auto set=h<VkDescriptorSet>(410+n);
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        a.descriptorPool=pool;a.descriptorSetCount=1;a.pSetLayouts=&layout;
        r.allocated(a,{&set,1});
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=set;w.dstBinding=24;w.descriptorType=binding.descriptorType;w.descriptorCount=count;w.pBufferInfo=descriptors.data();
        r.updated({&w,1},{});
    }
    const auto full=r.finish_draw_window({},nullptr);
    check(r.recording_available() && !full.observer_failed && full.descriptor_elements==sets*count && full.descriptor_pages==sets*count/32 &&
        full.descriptor_peak_pages==full.descriptor_pages,
        "detroit-sized descriptor inventory stays live beyond the old cap, with bounded page accounting");
    r.reset_pool(pool,false);
    const auto reset=r.finish_draw_window({},nullptr);
    check(!reset.observer_failed && !reset.descriptor_elements && !reset.descriptor_pages &&
        reset.descriptor_peak_pages==full.descriptor_peak_pages,
        "pool reset releases all owned descriptor pages without erasing the high-water mark");
    // Stormy Night exhausted the shared 65,536-page limit. Keep compact
    // and sparse tables alive together, including an actual copy override.
    r.enable_stock_sample_filter(2);
    constexpr uint32_t live_sets=160;
    for(uint32_t n{};n<live_sets;++n) {
        const auto set=h<VkDescriptorSet>(610+n);
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        a.descriptorPool=pool;a.descriptorSetCount=1;a.pSetLayouts=&layout;
        r.allocated(a,{&set,1});
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=set;w.dstBinding=24;w.descriptorType=binding.descriptorType;
        w.descriptorCount=count;w.pBufferInfo=descriptors.data();
        r.updated({&w,1},{});
        r.updated({&w,1},{});
    }
    VkCopyDescriptorSet copy{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
    copy.srcSet=h<VkDescriptorSet>(610);copy.dstSet=h<VkDescriptorSet>(611);
    copy.srcBinding=copy.dstBinding=24;copy.srcArrayElement=count-1;copy.descriptorCount=1;
    r.updated({},{&copy,1});
    const auto large=r.finish_draw_window({},nullptr);
    check(r.recording_available() && !large.observer_failed && large.descriptor_elements==live_sets*count &&
        large.descriptor_pages==live_sets*count/32 && large.descriptor_sparse_pages==count/32 &&
        large.descriptor_table_pages==(live_sets-1)*count/32,
        "stock inventory exceeds 65,536 pages; a copy charges only its destination as sparse");
    r.freed({&copy.srcSet,1});
    r.freed({&copy.dstSet,1});
    const auto released=r.finish_draw_window({},nullptr);
    check(!released.descriptor_sparse_pages && released.descriptor_table_pages==(live_sets-2)*count/32,
        "free returns compact and materialized storage to their respective budgets");
    r.reset_pool(pool,false);
    const auto cleared=r.finish_draw_window({},nullptr);
    check(!cleared.descriptor_pages && !cleared.descriptor_sparse_pages && !cleared.descriptor_table_pages &&
        !cleared.descriptor_elements && cleared.descriptor_peak_pages==large.descriptor_pages,
        "transition restores both descriptor budgets");
    r.unsupported();
    check(!r.recording_available(),"forwarding can bypass a stopped descriptor ledger");
    r.reset();
    check(r.recording_available(),"device reset rearms descriptor recording");
}

void stock_buffer_inventory_tests() {
    PrivateCameraResources r;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size=256;
    info.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const auto buffer=[](uint32_t i){return h<VkBuffer>(uintptr_t(i)+1);};
    for(const bool stock:{false,true}) {
        r.reset();
        const auto empty=r.finish_draw_window({},nullptr);
        check(!empty.live_buffers && !empty.peak_buffers,"device reset clears the previous buffer peak");
        if(stock) r.enable_stock_sample_filter(2);
        const uint32_t cap=stock ? 65536 : 16384;
        for(uint32_t i=0;i<cap;++i) r.buffer(buffer(i),info);
        check(r.stock_binary_sync_active(),"stock buffer burst must not stop the recorder above 16,384 handles");
        const auto memory=h<VkDeviceMemory>(53);
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize=info.size;
        r.memory(memory,alloc);
        const auto last=buffer(cap-1);
        r.bind_memory(last,memory,0);
        const auto before=r.current_buffer_slice(last,0,info.size);
        check(before.has_value(),"the last admitted buffer still resolves to the bound allocation");
        r.destroy_buffer(last);
        check(!r.current_buffer_slice(last,0,info.size),"destroy retires a high-index buffer");
        const auto released=r.finish_draw_window({},nullptr);
        check(released.live_buffers==cap-1 && released.peak_buffers==cap,"destroy returns capacity without losing the peak");
        r.buffer(last,info);
        r.bind_memory(last,memory,0);
        const auto after=r.current_buffer_slice(last,0,info.size);
        check(after && after->buffer_generation!=before->buffer_generation &&
            after->allocation_generation==before->allocation_generation,"handle reuse has a fresh generation at capacity");
        r.buffer(buffer(cap),info);
        check(!r.stock_binary_sync_active() && !r.recording_available(),"distinct handle above budget still stops recording");
    }
    r.reset();
    r.enable_stock_sample_filter(2);
    r.buffer(VK_NULL_HANDLE,info);
    check(!r.stock_binary_sync_active(),"stock buffer headroom must not admit null handles");
}

void density_allocation_diagnostic_tests() {
    PrivateCameraResources r;
    r.enable_draw_journal();
    const auto layout=h<VkDescriptorSetLayout>(501),unseen=h<VkDescriptorSetLayout>(502);
    const auto pool=h<VkDescriptorPool>(503);
    const auto set=h<VkDescriptorSet>(504);
    constexpr auto stage=VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding bindings[]{
        {5,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,stage,nullptr},
        {16,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,stage,nullptr},
        {17,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,stage,nullptr},
        {24,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,1,stage,nullptr},
        {52,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,stage,nullptr},
        {53,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,stage,nullptr},
        {54,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,stage,nullptr}};
    const VkDescriptorBindingFlags flags[]{VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,0,0,0,0,0,0};
    VkDescriptorSetLayoutBindingFlagsCreateInfo f{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    f.bindingCount=std::size(flags);f.pBindingFlags=flags;
    VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    l.pNext=&f;l.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    l.bindingCount=std::size(bindings);l.pBindings=bindings;
    r.layout(layout,l);
    VkDescriptorPoolCreateInfo p{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    p.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;r.pool(pool,p);
    VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    a.descriptorPool=pool;a.descriptorSetCount=1;a.pSetLayouts=&layout;
    r.allocated(a,{&set,1});
    const auto has=[](std::string_view text,std::string_view word) {return text.find(word)!=std::string_view::npos;};
    const auto diagnostic=r.descriptor_rejection_inventory(set,layout);
    check(has(diagnostic,"rejected_allocation=layout-unsupported") && has(diagnostic,"pool_valid=1") &&
        has(diagnostic,"expected_layout_valid=0"),"rejected density layout explains an observed but untracked allocation");
    check(has(r.descriptor_rejection_inventory(set,unseen),"actual_layout_valid=0"),
        "diagnostic retains the actual declaration when the pipeline expects a different layout");
    r.freed({&set,1});
    check(has(r.descriptor_rejection_inventory(set,layout),"rejected_allocation=not-in-journal"),
        "free clears the rejected allocation identity");
    r.allocated(a,{&set,1});r.reset_pool(pool,false);
    check(has(r.descriptor_rejection_inventory(set,layout),"rejected_allocation=not-in-journal"),
        "pool reset clears expired rejected allocations");
}

void compact_world_allocation_tests() {
    constexpr uint32_t slots[]{12,13,14,17,18,19,24,25,26,33,34,35,54,58,59,60,61};
    constexpr uint32_t counts[]{8000,200,128,64,2,32,1,500,300,3000,5000,4000,1,1,1,1,1};
    for(unsigned variant{};variant<4;++variant) {
        PrivateCameraResources r;
        const bool stock=variant==3;
        if(stock) r.enable_stock_sample_filter(2);
        r.enable_draw_journal();
        const auto layout=h<VkDescriptorSetLayout>(510);
        const auto pool=h<VkDescriptorPool>(511);
        const auto set=h<VkDescriptorSet>(512);
        const auto buffer=h<VkBuffer>(513);
        const auto memory=h<VkDeviceMemory>(514);
        VkDescriptorSetLayoutBinding bindings[std::size(slots)]{};
        VkDescriptorBindingFlags flags[std::size(slots)]{};
        for(size_t n{};n<std::size(slots);++n) {
            bindings[n]={slots[n],n<6 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
                n<12 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                counts[n],VK_SHADER_STAGE_ALL,nullptr};
            flags[n]=n<12 ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0;
        }
        if(variant==1) ++bindings[7].descriptorCount;
        if(variant==2) flags[7]=VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
        VkDescriptorSetLayoutBindingFlagsCreateInfo f{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        f.bindingCount=std::size(flags);f.pBindingFlags=flags;
        VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        l.pNext=&f;l.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        l.bindingCount=std::size(bindings);l.pBindings=bindings;
        r.layout(layout,l);
        VkDescriptorPoolCreateInfo p{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        p.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;r.pool(pool,p);
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        a.descriptorPool=pool;a.descriptorSetCount=1;a.pSetLayouts=&layout;
        r.allocated(a,{&set,1});
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};b.size=4096;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        r.buffer(buffer,b);
        VkMemoryAllocateInfo m{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};m.allocationSize=4096;r.memory(memory,m);
        r.bind_memory(buffer,memory,0);
        const VkDescriptorBufferInfo slice{buffer,0,4096};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=set;w.dstBinding=25;w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w.descriptorCount=1;w.pBufferInfo=&slice;
        r.updated({&w,1},{});
        auto guard=r.lock();
        if(stock) {
            check(r.redundant_descriptor_write(guard,w,true) && r.memoized_descriptor_noop(w),"stock table starts memoized");
            std::array<VkDescriptorBufferInfo,65> table;
            table.fill(slice);table.front().range=128;table.back().offset=256;table.back().range=64;
            auto bulk=w;bulk.descriptorCount=static_cast<uint32_t>(table.size());bulk.pBufferInfo=table.data();
            r.updated({&bulk,1},{});
            check(!r.memoized_descriptor_noop(w) && !r.redundant_descriptor_write(guard,w,true),
                "bulk table write revokes a previously memoized slice");
            w.pBufferInfo=&table.front();
            check(r.redundant_descriptor_write(guard,w,true),"stock first slot keeps new range");
            w.dstArrayElement=64;w.pBufferInfo=&table.back();
            check(r.redundant_descriptor_write(guard,w,true),"stock cross-page slot keeps offset and range");
            r.updated({&bulk,1},{});
            check(r.redundant_descriptor_write(guard,w,true),"repeated contiguous write retains the last range");
            auto single=w;single.pBufferInfo=&slice;
            r.updated({&single,1},{});
            check(!r.redundant_descriptor_write(guard,w,true),"scalar overrides cached table");
            r.updated({&bulk,1},{});
            check(r.redundant_descriptor_write(guard,w,true),"scalar invalidates the accelerated table");
            VkCopyDescriptorSet copy{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
            copy.srcSet=copy.dstSet=set;copy.srcBinding=copy.dstBinding=25;copy.dstArrayElement=64;copy.descriptorCount=1;
            r.updated({},{&copy,1});
            check(!r.redundant_descriptor_write(guard,w,true),"copy overrides cached table");
            r.updated({&bulk,1},{});
            check(r.redundant_descriptor_write(guard,w,true),"copy invalidates the accelerated table");
            r.destroy_buffer(buffer);r.buffer(buffer,b);r.bind_memory(buffer,memory,0);
            check(!r.redundant_descriptor_write(guard,w,true),"handle reuse does not inherit a cached binding");
            r.updated({&bulk,1},{});
            check(r.redundant_descriptor_write(guard,w,true),"identical bytes must resolve a new allocation");
            auto batch=bulk;
            batch.dstBinding=26;batch.dstArrayElement=17;
            auto lookup=w;
            lookup.dstBinding=26;lookup.dstArrayElement=81;
            const auto last=table.back();
            lookup.pBufferInfo=&last;
            r.updated({&batch,1},{});
            table.back()=slice;
            check(r.redundant_descriptor_write(guard,lookup,true),"deferred binding owns its nonzero-based input");
            lookup.dstArrayElement=16;
            check(!r.redundant_descriptor_write(guard,lookup,true),"deferred binding preserves holes");
            lookup.dstArrayElement=81;
            r.updated({&batch,1},{});
            check(!r.redundant_descriptor_write(guard,lookup,true),"bulk overwrite retires resolved slots");
            table.back()=last;
            r.updated({&batch,1},{});
            copy.srcBinding=copy.dstBinding=26;copy.srcArrayElement=81;copy.dstArrayElement=18;
            r.updated({},{&copy,1});
            lookup.dstArrayElement=18;
            check(r.redundant_descriptor_write(guard,lookup,true),"copy across deferred pages preserves source");
            batch.dstBinding=33;
            r.updated({&batch,1},{});
            auto part=batch;part.dstArrayElement=20;part.descriptorCount=18;
            r.updated({&part,1},{});
            lookup.dstBinding=33;lookup.dstArrayElement=81;
            check(r.redundant_descriptor_write(guard,lookup,true),"partial merge retains the prior tail");
            lookup.dstArrayElement=20;lookup.pBufferInfo=&table.front();
            check(r.redundant_descriptor_write(guard,lookup,true),"partial merge replaces touched slots");
            batch.dstBinding=35;
            r.updated({&batch,1},{});
            r.destroy_buffer(buffer);r.buffer(buffer,b);r.bind_memory(buffer,memory,0);
            lookup.dstBinding=35;
            lookup.dstArrayElement=17;
            check(!r.redundant_descriptor_write(guard,lookup,true),"handle reused before first lookup is not the written buffer");
            part.dstBinding=35;
            r.updated({&part,1},{});
            lookup.dstArrayElement=20;
            check(r.redundant_descriptor_write(guard,lookup,true),"overlapping update owns a live subrange");
            lookup.dstArrayElement=81;lookup.pBufferInfo=&last;
            check(!r.redundant_descriptor_write(guard,lookup,true),"partial refresh cannot revive the old tail");
            table.front().range=256;
            r.updated({&part,1},{});
            check(!r.redundant_descriptor_write(guard,lookup,true),"repeated partial span still cannot revive the old tail");
            lookup.dstArrayElement=20;lookup.pBufferInfo=&table.front();
            check(r.redundant_descriptor_write(guard,lookup,true),"repeated partial span owns changed bytes");
            lookup.dstArrayElement=17;lookup.pBufferInfo=&table.front();
            r.updated({&batch,1},{});
            check(r.redundant_descriptor_write(guard,lookup,true),"new update can use the replacement buffer");
            r.destroy_buffer(buffer);r.buffer(buffer,b);r.bind_memory(buffer,memory,0);
            check(!r.redundant_descriptor_write(guard,lookup,true),"previous generation expired at the first lane");
            r.updated({&batch,1},{});
            check(r.redundant_descriptor_write(guard,lookup,true),"nonaligned republish refreshes even byte-identical slots");
            lookup.dstArrayElement=81;lookup.pBufferInfo=&last;
            check(r.redundant_descriptor_write(guard,lookup,true),"nonaligned republish refreshes the final live lane");
            lookup.dstArrayElement=82;
            check(!r.redundant_descriptor_write(guard,lookup,true),"republish does not populate padding");
            r.reset_pool(pool,false);
            check(!r.redundant_descriptor_write(guard,lookup,true) && !r.memoized_descriptor_noop(lookup) &&
                r.healthy(),"deferred ranges do not survive pool reset");
            continue;
        }
        check(r.redundant_descriptor_write(guard,w,true)==(variant==0),
            "exact compact world allocation retains B25 observation; changed count or flags do not");
        const auto journal=r.descriptor_rejection_inventory(set,layout);
        check((journal.find("rejected_allocation=layout-unsupported")!=std::string::npos)==(variant!=0),
            "the rejected compact world layout preserves the allocation reason");
        check(r.memoized_descriptor_noop(w)==(variant==0),"only the exact observation-only UAB buffer slot is memoized");
        if(variant) continue;
        auto other_buffer_write=w;other_buffer_write.dstArrayElement=1;
        auto different_slice=slice;different_slice.offset=16;different_slice.range=16;
        other_buffer_write.pBufferInfo=&different_slice;
        r.updated({&other_buffer_write,1},{});
        check(r.memoized_descriptor_noop(w),"a disjoint slot cannot invalidate the verified buffer descriptor");
        other_buffer_write.dstArrayElement=0;
        check(!r.memoized_descriptor_noop(other_buffer_write),"different bound byte range is not a no-op");
        r.updated({&other_buffer_write,1},{});
        check(!r.memoized_descriptor_noop(w),"a write to the same buffer slot invalidates the memo");
        r.updated({&w,1},{});
        check(r.redundant_descriptor_write(guard,w,true) && r.memoized_descriptor_noop(w),"the exact buffer slot can be reverified");
        r.free_memory(memory);
        check(!r.memoized_descriptor_noop(w),"invalid backing allocation must revoke the buffer slot memo");
        r.destroy_buffer(buffer);r.buffer(buffer,b);r.memory(memory,m);r.bind_memory(buffer,memory,0);
        check(!r.redundant_descriptor_write(guard,w,true),"reused buffer handle must not inherit prior descriptor identity");
        r.updated({&w,1},{});
        check(r.redundant_descriptor_write(guard,w,true) && r.memoized_descriptor_noop(w),"memo uses the replacement buffer generation");
        const auto image=h<VkImage>(515);const auto view=h<VkImageView>(516);const auto sampler=h<VkSampler>(517);
        const auto pixels=h<VkDeviceMemory>(518);
        r.memory(pixels,m);
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ii.imageType=VK_IMAGE_TYPE_2D;
        ii.format=VK_FORMAT_R8G8B8A8_UNORM;ii.extent={8,8,1};ii.mipLevels=ii.arrayLayers=1;
        ii.samples=VK_SAMPLE_COUNT_1_BIT;ii.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
        r.image(image,ii);r.bind_image_memory(image,pixels,0,4096);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};vi.image=image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;
        vi.format=ii.format;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};r.image_view(view,vi);
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};r.sampler(sampler,si);
        VkDescriptorImageInfo data{sampler,view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        auto u=w;u.dstBinding=12;u.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;u.pImageInfo=&data;
        r.updated({&u,1},{});
        check(r.redundant_descriptor_write(guard,u,true) && r.memoized_descriptor_noop(u),"memo only after locked verification");
        auto other=u;other.dstArrayElement=1;
        r.updated({&other,1},{});check(r.memoized_descriptor_noop(u),"unrelated slot does not revoke an exact memo");
        auto changed=data;changed.imageLayout=VK_IMAGE_LAYOUT_GENERAL;other=u;other.pImageInfo=&changed;
        r.updated({&other,1},{});check(!r.memoized_descriptor_noop(u),"changed slot revokes the memo");
        r.updated({&u,1},{});check(r.redundant_descriptor_write(guard,u,true),"refresh slot memo");
        r.sampler(sampler,si);
        check(r.memoized_descriptor_noop(u) && r.redundant_descriptor_write(guard,u,true),
              "identical live sampler handle preserves the descriptor generation");
        r.destroy_sampler(sampler);
        check(r.memoized_descriptor_noop(u) && r.redundant_descriptor_write(guard,u,true),
              "one shared sampler still owns the descriptor after the first destroy");
        r.destroy_sampler(sampler);check(!r.memoized_descriptor_noop(u),"sampler lifetime revokes the memo");
        r.sampler(sampler,si);r.updated({&u,1},{});
        check(r.redundant_descriptor_write(guard,u,true) && r.memoized_descriptor_noop(u),"renewed sampler verified");
        r.reset_pool(pool,false);check(!r.memoized_descriptor_noop(u),"pool reuse revokes slot memo");
    }
}
struct Fixture {
    PrivateCameraResources r;
    VkDescriptorSetLayout layout = h<VkDescriptorSetLayout>(1);
    VkPipelineLayout pipeline = h<VkPipelineLayout>(2);
    VkDescriptorPool pool = h<VkDescriptorPool>(3);
    VkDescriptorSet set = h<VkDescriptorSet>(4);
    VkBuffer buffer = h<VkBuffer>(5);
    VkDeviceMemory memory = h<VkDeviceMemory>(6);
    VkCommandBuffer cmd = h<VkCommandBuffer>(7);
    std::array<VkDescriptorSetLayoutBinding, 2> bindings{{
        {53, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}}};
    std::array<uint32_t, 3> offsets{128, 64, 256};
    std::array<std::byte, 4096> bytes{};
    explicit Fixture(bool stock=false) {
        if(stock) r.enable_stock_sample_filter();
        VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        l.bindingCount = bindings.size(); l.pBindings = bindings.data(); r.layout(layout, l);
        VkPipelineLayoutCreateInfo p{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        p.setLayoutCount = 1; p.pSetLayouts = &layout; r.pipeline_layout(pipeline, p);
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; r.pool(pool, pi);
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        a.descriptorPool = pool; a.descriptorSetCount = 1; a.pSetLayouts = &layout; r.allocated(a, std::span(&set, 1));
        create_buffer();
        VkMemoryAllocateInfo m{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; m.allocationSize = 65536;
        r.memory(memory,m,stock ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : 0);
        r.bind_memory(buffer, memory, 4096); r.mapped(memory, 0, VK_WHOLE_SIZE, 0x100000);
        write();
        r.commands(h<VkCommandPool>(8), VK_COMMAND_BUFFER_LEVEL_PRIMARY, std::span(&cmd, 1));
        r.begin(cmd, VK_SUCCESS); bind();
    }
    void create_buffer() {
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; b.size = 16384;
        b.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT; r.buffer(buffer, b);
    }
    void write(VkDeviceSize range = 4096) {
        VkDescriptorBufferInfo infos[2]{{buffer, 256, 64}, {buffer, 512, range}};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set; w.dstBinding = 53; w.descriptorCount = 2;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w.pBufferInfo = infos;
        r.updated(std::span(&w, 1), {});
    }
    void bind() { r.bind(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline, 0, std::span(&set, 1), offsets); }
    bool upload(VkDeviceSize offset = 768, uint64_t source = 42) {
        return r.cpu_upload({source, buffer, offset, 0x100000 + 4096 + offset, bytes});
    }
    auto resolve() { return r.resolve(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 53, 1); }
};

// Driver-free fixture: real compiled SPIR-V, simulated handle lifetimes. It
// tests binding provenance only, never supplies live camera admission proof.
struct PipelineFixture {
    PrivateCameraResources r;
    VkDescriptorSetLayout layout=h<VkDescriptorSetLayout>(101);
    VkPipelineLayout pipeline_layout=h<VkPipelineLayout>(102);
    VkDescriptorPool pool=h<VkDescriptorPool>(103);
    VkDescriptorSet set=h<VkDescriptorSet>(104);
    VkShaderModule shader=h<VkShaderModule>(105);
    VkPipeline pipeline=h<VkPipeline>(106);
    VkCommandBuffer cmd=h<VkCommandBuffer>(107);
    std::array<VkBuffer,3> buffers{h<VkBuffer>(110),h<VkBuffer>(111),h<VkBuffer>(112)};
    std::array<VkDeviceMemory,3> memories{h<VkDeviceMemory>(120),h<VkDeviceMemory>(121),h<VkDeviceMemory>(122)};
    std::array<uint32_t,3> bindings{53,28,44};
    std::array<VkDeviceSize,3> sizes{4096,800,512};
    std::vector<uint32_t> words;
    PipelineFixture(const std::vector<uint32_t>& code,bool runtime=false,VkDescriptorBindingFlags array_flags=0,
        uint32_t sampler_count=0,bool journal=false,bool stock=false):words(code) {
        if(stock) r.enable_stock_sample_filter();
        if(journal || stock) r.enable_draw_journal(!stock);
        std::vector<VkDescriptorSetLayoutBinding> b(3);
        for(size_t i=0;i<3;++i) b[i]={bindings[i],i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        if(runtime) b.push_back({39,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
        if(sampler_count) b.push_back({12,VK_DESCRIPTOR_TYPE_SAMPLER,sampler_count,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
        std::array<VkDescriptorBindingFlags,4> binding_flags{0,0,0,array_flags};
        VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        flags.bindingCount=4;flags.pBindingFlags=binding_flags.data();
        VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        if(runtime) {l.pNext=&flags;l.flags=array_flags ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0;}
        l.bindingCount=b.size();l.pBindings=b.data();r.layout(layout,l);
        VkPipelineLayoutCreateInfo p{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        p.setLayoutCount=1;p.pSetLayouts=&layout;r.pipeline_layout(pipeline_layout,p);
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        if(array_flags) pi.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        r.pool(pool,pi);
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        a.descriptorPool=pool;a.descriptorSetCount=1;a.pSetLayouts=&layout;r.allocated(a,std::span(&set,1));
        if (sampler_count) {
            std::vector<VkDescriptorImageInfo> table(sampler_count);
            for (auto& element : table) element.sampler = h<VkSampler>(237);
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet=set;w.dstBinding=12;w.descriptorCount=sampler_count;
            w.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLER;w.pImageInfo=table.data();
            r.updated({&w,1},{});
        }
        for(size_t i=0;i<3;++i) {
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=8192;
            bi.usage=i ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            r.buffer(buffers[i],bi);
            VkMemoryAllocateInfo m{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};m.allocationSize=8192;r.memory(memories[i],m);
            r.bind_memory(buffers[i],memories[i],0);r.mapped(memories[i],0,VK_WHOLE_SIZE,pointer(i));
            VkDescriptorBufferInfo info{buffers[i],0,sizes[i]};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w.dstSet=set;w.dstBinding=bindings[i];
            w.descriptorCount=1;w.descriptorType=b[i].descriptorType;w.pBufferInfo=&info;r.updated(std::span(&w,1),{});
            upload(i);
        }
        if(runtime) {
            std::array<VkDescriptorBufferInfo,2> infos{{{buffers[1],0,64},{buffers[1],64,64}}};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w.dstSet=set;w.dstBinding=39;
            w.descriptorCount=2;w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w.pBufferInfo=infos.data();
            r.updated(std::span(&w,1),{});
        }
        module();make_pipeline();
        r.commands(h<VkCommandPool>(130),VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&cmd,1));
        r.begin(cmd,VK_SUCCESS);bind();
    }
    uintptr_t pointer(size_t i) const { return 0x300000+i*0x10000; }
    void upload(size_t i,bool owned=false) {
        std::vector<std::byte> bytes(sizes[i],std::byte{0x6a});
        check(r.cpu_upload({100+i,buffers[i],0,pointer(i),bytes,
            owned && i==0 ? std::make_shared<NativeCameraPass>() : nullptr,
            owned && i==1 ? std::make_shared<NativeCameraViewport>() : nullptr}),"pipeline source upload");
    }
    void module() {
        VkShaderModuleCreateInfo s{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};s.codeSize=words.size()*4;s.pCode=words.data();
        r.shader(shader,s);
    }
    void make_pipeline(bool supported=true,const char* entry="main",VkShaderStageFlagBits stage=VK_SHADER_STAGE_COMPUTE_BIT) {
        VkPipelineShaderStageCreateInfo s{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        s.module=shader;s.stage=stage;s.pName=entry;r.pipeline(pipeline,pipeline_layout,VK_PIPELINE_BIND_POINT_COMPUTE,std::span(&s,1),supported);
    }
    void bind() {
        r.bind(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline_layout,0,std::span(&set,1),{});
        r.bind_pipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    }
    auto resolve(size_t i) { return r.resolve(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,0,bindings[i],0); }
};

std::vector<uint32_t> shader_words(const char* path) {
    std::ifstream file(path,std::ios::binary|std::ios::ate);const auto size=file.tellg();
    check(size>=20 && size<65536 && size%4==0,"shader fixture size");
    std::vector<uint32_t> words(static_cast<size_t>(size/4));file.seekg(0);
    check(bool(file.read(reinterpret_cast<char*>(words.data()),size)),"shader fixture read");
    return words;
}

void position_table_submit_test(const char* path,const char* fragment_path=nullptr,
    QuanticDepthAlphaSelector fixture={}) {
    auto words=shader_words(path);
    const auto fragment=fragment_path ? shader_words(fragment_path) : std::vector<uint32_t>{};
    const auto contract=reflect_quantic_camera_contract(words);
    check(contract.indexed_position_table,"archived vertex B39 policy exactly pinned");
    if(fragment_path) {
        const auto actual=reflect_quantic_camera_contract(fragment).depth_alpha_fragment;
        check(contract.depth_alpha_vertex && actual.record_bytes==fixture.record_bytes &&
            actual.texture_offsets==fixture.texture_offsets,"archived shader pins match audited material fields");
    }
    const auto fields=static_cast<size_t>(std::ranges::count_if(fixture.texture_offsets,[](uint8_t offset){return offset!=0;}));
    constexpr std::array<uint32_t,4> first_textures{255,422,437,499};
    constexpr std::array<uint32_t,4> next_textures{301,654,768,885};
    for(unsigned scenario=fragment_path ? 16u : 0u;scenario<(fragment_path ? 37u : 20u);++scenario) {
        if(scenario==26 && fields<2) continue;
        const bool alpha=fragment_path!=nullptr;
        if(scenario==7 && !contract.indexed_tangent_table) continue;
        PrivateCameraResources r;
        const bool track_upload=scenario>=28;
        if(track_upload) r.enable_material_uploads();
        const auto pool=h<VkDescriptorPool>(701);
        const auto shader=h<VkShaderModule>(702);
        const auto pipeline=h<VkPipeline>(703);
        const auto layout=h<VkPipelineLayout>(704);
        const auto cb=h<VkCommandBuffer>(705);
        const VkDescriptorSetLayout layouts[]{h<VkDescriptorSetLayout>(706),h<VkDescriptorSetLayout>(707),
            h<VkDescriptorSetLayout>(708)};
        const VkDescriptorSet sets[]{h<VkDescriptorSet>(709),h<VkDescriptorSet>(710),h<VkDescriptorSet>(711)};
        constexpr auto graphics=VK_PIPELINE_BIND_POINT_GRAPHICS;
        constexpr auto storage=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr auto uniform=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        const VkDescriptorSetLayoutBinding b52{52,uniform,1,VK_SHADER_STAGE_ALL,nullptr};
        const VkDescriptorSetLayoutBinding b53{53,uniform,1,VK_SHADER_STAGE_ALL,nullptr};
        r.layout(layouts[0],{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,1,&b52});
        r.layout(layouts[2],{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,1,&b53});
        constexpr uint32_t slots[]{12,13,14,17,18,19,24,25,26,33,34,35,39,40,54,58,59,60,61};
        constexpr uint32_t counts[]{8000,200,128,64,2,32,1,500,300,3000,5000,4000,2000,1500,1,1,1,1,1};
        std::array<VkDescriptorSetLayoutBinding,std::size(slots)> world{};
        std::array<VkDescriptorBindingFlags,std::size(slots)> flags{};
        for(size_t i=0;i<world.size();++i) {
            world[i]={slots[i],i<6 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i<14 ? storage : uniform,
                counts[i],VK_SHADER_STAGE_ALL,nullptr};
            flags[i]=i<14 ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0;
        }
        if(scenario==6) --world[12].descriptorCount;
        auto binding_count=uint32_t(world.size());
        if(scenario>=13) {
            binding_count=0;
            for(size_t i{};i<world.size();++i) if(slots[i]==12 || slots[i]==24 || slots[i]==34 ||
                slots[i]==39 || slots[i]==40 || (scenario==15 && slots[i]==17) || (!alpha && scenario>=16 && slots[i]==14)) {
                world[binding_count]=world[i];flags[binding_count]=flags[i];
                if(scenario==14 && slots[i]==39) --world[binding_count].descriptorCount;
                if(!alpha && scenario==17 && slots[i]==39) flags[binding_count]=0;
                ++binding_count;
            }
        }
        const VkDescriptorSetLayoutBindingFlagsCreateInfo flag_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
            nullptr,binding_count,flags.data()};
        r.layout(layouts[1],{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,&flag_info,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,binding_count,world.data()});
        r.pipeline_layout(layout,{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,3,layouts});
        r.pool(pool,{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT});
        r.allocated({VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,3,layouts},sets);

        const auto buffer=h<VkBuffer>(714), positions=h<VkBuffer>(715), arguments=h<VkBuffer>(720);
        const auto memory=h<VkDeviceMemory>(716), positions_memory=h<VkDeviceMemory>(717);
        const auto material=h<VkBuffer>(721);
        const auto material_memory=h<VkDeviceMemory>(722), pixel_memory=h<VkDeviceMemory>(723);
        const auto image=h<VkImage>(724);
        const auto view=h<VkImageView>(725);
        const auto sampler=h<VkSampler>(726);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; info.size=4096;
        info.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        r.buffer(buffer,info);r.buffer(positions,info);
        info.size=256;info.usage=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;r.buffer(arguments,info);
        const VkMemoryAllocateInfo mem{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,nullptr,4096,0};
        r.memory(memory,mem,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|(scenario==3 ? 0 : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
        r.memory(positions_memory,mem);r.bind_memory(buffer,memory,0);r.bind_memory(positions,positions_memory,0);
        r.bind_memory(arguments,memory,3072);
        std::array<std::byte,4096> bytes{};
        std::array<std::byte,4096> material_bytes{};
        r.mapped(memory,0,VK_WHOLE_SIZE,reinterpret_cast<uintptr_t>(bytes.data()));
        const auto write=[&](uint32_t set,uint32_t binding,uint32_t element,VkDescriptorType type,
                VkBuffer raw,VkDeviceSize offset,VkDeviceSize range) {
            const VkDescriptorBufferInfo b{raw,offset,range};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet=sets[set];w.dstBinding=binding;w.dstArrayElement=element;w.descriptorType=type;
            w.descriptorCount=1;w.pBufferInfo=&b;r.updated({&w,1},{});
        };
        VkImageViewCreateInfo alpha_view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        const auto write_texture=[&](uint32_t element,VkImageLayout texture_layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            const VkDescriptorImageInfo info{sampler,view,texture_layout};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet=sets[1];w.dstBinding=12;w.dstArrayElement=element;
            w.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;w.descriptorCount=1;w.pImageInfo=&info;
            r.updated({&w,1},{});
        };
        if(alpha) {
            info.size=material_bytes.size();info.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            if(track_upload) {info.size=4*fixture.record_bytes;info.usage|=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;}
            r.buffer(material,info);r.memory(material_memory,mem,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            r.bind_memory(material,material_memory,track_upload ? 512 : 0);
            r.mapped(material_memory,0,VK_WHOLE_SIZE,reinterpret_cast<uintptr_t>(material_bytes.data()));
            r.memory(pixel_memory,mem);
            VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ii.imageType=VK_IMAGE_TYPE_2D;ii.format=VK_FORMAT_R8G8B8A8_UNORM;ii.extent={8,8,1};
            ii.mipLevels=ii.arrayLayers=1;ii.samples=VK_SAMPLE_COUNT_1_BIT;ii.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
            r.image(image,ii);r.bind_image_memory(image,pixel_memory,0,4096);
            alpha_view.image=image;alpha_view.viewType=VK_IMAGE_VIEW_TYPE_2D;alpha_view.format=ii.format;
            alpha_view.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};r.image_view(view,alpha_view);
            r.sampler(sampler,VkSamplerCreateInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO});
        }
        write(0,52,0,uniform,buffer,0,1536);
        write(1,24,0,storage,positions,0,256);
        write(2,53,0,uniform,buffer,2048,1728);
        write(1,39,7,storage,positions,0,256);
        VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        module.pCode=words.data();module.codeSize=words.size()*4;r.shader(shader,module);
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.module=shader;stage.stage=VK_SHADER_STAGE_VERTEX_BIT;stage.pName="main";
        VkSpecializationInfo specialize{};
        if(scenario==5) stage.pSpecializationInfo=&specialize;
        auto fragment_stage=stage;
        if(alpha) {
            const auto fs=h<VkShaderModule>(727);
            module.pCode=fragment.data();module.codeSize=fragment.size()*sizeof(uint32_t);r.shader(fs,module);
            fragment_stage.module=fs;fragment_stage.stage=VK_SHADER_STAGE_FRAGMENT_BIT;
            if(scenario==24) fragment_stage.pSpecializationInfo=&specialize;
        }
        const VkPipelineShaderStageCreateInfo stages[]{stage,fragment_stage};
        r.pipeline(pipeline,layout,graphics,std::span(stages,alpha ? 2u : 1u),true);
        r.commands(h<VkCommandPool>(718),VK_COMMAND_BUFFER_LEVEL_PRIMARY,{&cb,1});
        r.begin(cb,VK_SUCCESS);
        const uint32_t offsets[]{256,0,0,0,0,0,0};
        r.bind(cb,graphics,layout,0,sets,std::span(offsets,scenario>=13 ? 2u : 7u));r.bind_pipeline(cb,graphics,pipeline);
        using C=PrivateCameraResources::RecordedCameraCommand;
        using S=PrivateCameraResources::ShaderCommand;
        const bool indirect=(scenario>=9 && scenario<=12) || scenario==15 || (alpha && scenario==17);
        if(scenario==23) {
            r.gpu_write(material,fixture.texture_offsets[0],sizeof(uint32_t),cb);
            r.buffer_write(cb,material,fixture.texture_offsets[0],sizeof(uint32_t));
        }
        if(indirect) {
            const std::array<VkDrawIndexedIndirectCommand,3> commands{{
                {540,1,958140,57219,2}, {0,1,0,0,31}, {12,1,0,0,scenario==10 ? 30u : 3u}
            }};
            std::memcpy(bytes.data()+3072,commands.data(),sizeof(commands));
            r.shader_command(cb,S::DrawIndexedIndirect,true,true,{}, {},nullptr,std::nullopt,
                C::IndirectArguments{arguments,0,uint32_t(commands.size()),sizeof(commands[0])});
        } else {
            r.shader_command(cb,S::DrawIndexed,true,true,{}, {},nullptr,
                C::IndexedArguments{540,scenario==4 || scenario==8 ? 2u : 1u,958140,57219,2});
        }
        r.end(cb,VK_SUCCESS);
        const auto recorded=r.recorded_camera_commands(cb);
        check(recorded && recorded->calls.size()==1 && !recorded->calls[0].buffer_bindings_complete,
            "ordinary recording never certifies a deferred position table or a missing table");
        if(alpha) check(bool(recorded->calls[0].depth_alpha)==(scenario!=24) &&
            !recorded->calls[0].image_bindings_complete,"only the exact unmodified stages defer the alpha chain");
        if(scenario==0 || scenario==5)
            check(recorded->calls[0].attachment_writes_only==(scenario==0),
                "pinned vertex stage is attachment-only with an unresolved table; specialization stays unproven");

        // Both the row and the selected UAB descriptor can change after recording.
        const uint32_t slot=scenario==1 ? 2000 : 137;
        std::memcpy(bytes.data()+256+2*48+20,&slot,sizeof(slot));
        if(scenario!=2) write(1,39,137,storage,positions,512,256);
        if(contract.indexed_tangent_table) {
            const uint32_t tangent=128;
            std::memcpy(bytes.data()+256+2*48+28,&tangent,sizeof(tangent));
            if(scenario!=7) write(1,40,tangent,storage,positions,1024,256);
        }
        if(scenario>=8) {
            constexpr uint32_t position=138,tangent=129;
            const auto row=indirect ? 5u : 3u;
            std::memcpy(bytes.data()+256+row*48+20,&position,sizeof(position));
            std::memcpy(bytes.data()+256+row*48+28,&tangent,sizeof(tangent));
            if(scenario!=12) write(1,39,position,storage,positions,768,256);
            if(contract.indexed_tangent_table) write(1,40,tangent,storage,positions,1280,256);
        }
        const auto no_indirect_read=[](uintptr_t address,void* out,size_t size) noexcept {
            if(size!=sizeof(uint32_t)) return false;
            std::memcpy(out,reinterpret_cast<const void*>(address),size);return true;
        };
        constexpr uintptr_t caller=0x123456;
        if(alpha) {
            constexpr uint32_t material0=784, material1=785;
            std::memcpy(bytes.data()+256+2*48+4,&material0,sizeof(material0));
            std::memcpy(bytes.data()+256+5*48+4,&material1,sizeof(material1));
            const auto start=track_upload ? 512u : 0u;
            auto* const payload=material_bytes.data()+start;
            for(size_t n{};n<fields;++n) {
                const uint32_t index=!n && scenario==20 ? 8000u : first_textures[n];
                std::memcpy(payload+fixture.texture_offsets[n],&index,sizeof(index));
                std::memcpy(payload+fixture.record_bytes+fixture.texture_offsets[n],&next_textures[n],sizeof(uint32_t));
                if(n!=0 && !(scenario==26 && n+1==fields)) write_texture(first_textures[n]);
                if(n!=0 && scenario==17) write_texture(next_textures[n]);
            }
            if(track_upload) {
                const auto pointer=reinterpret_cast<uintptr_t>(payload);
                const auto field=fixture.texture_offsets[0];
                if(scenario==30 || scenario==31 || scenario==36) {
                    check(!r.begin_material_upload(material,0,fixture.record_bytes,pointer+4,caller),
                        "native map pointer must name that exact rotating record");
                    const auto ticket=r.begin_material_upload(material,0,fixture.record_bytes,pointer,caller);
                    check(ticket.has_value(),"native ring slot matches exact Vulkan allocation range");
                    const auto snapshot=r.sample_material_upload(*ticket,+no_indirect_read);
                    check(snapshot.has_value(),"the native upload only reads four bytes per field");
                    if(scenario==31) r.cpu_write_pointer(pointer+field,1,0);
                    r.unmapped(material_memory);
                    r.complete_material_upload(*ticket,*snapshot);
                    if(scenario==36) r.gpu_write(material,field,4);
                } else {
                    r.before_unmap(material_memory,nullptr,+no_indirect_read);
                    r.unmapped(material_memory);
                    if(scenario==29 || scenario==32 || scenario==35) {
                        const auto at=scenario==29 ? start+field+2 : 2048u;
                        r.mapped(material_memory,at,4,reinterpret_cast<uintptr_t>(material_bytes.data()+at));
                        if(scenario!=35) r.unmapped(material_memory);
                    }
                    if(scenario==34) {
                        r.destroy_buffer(material);r.free_memory(material_memory);
                        r.buffer(material,info);
                        r.memory(material_memory,mem,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                        r.bind_memory(material,material_memory,start);
                    }
                }
            }
            if(scenario!=18) write(1,34,material0,storage,material,0,fixture.record_bytes-(scenario==27 ? 4 : 0));
            if(scenario==17) write(1,34,material1,storage,material,fixture.record_bytes,fixture.record_bytes);
            if(scenario!=19) write_texture(255);
            if(scenario==17) write_texture(301);
            if(scenario==21) r.unmapped(material_memory);
            if(scenario==22) {r.destroy_image_view(view);r.image_view(view,alpha_view);}
        }
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&cb;
        const auto read=[](uintptr_t address,void* out,size_t size) noexcept {
            if(size!=sizeof(uint32_t) && size!=3*sizeof(VkDrawIndexedIndirectCommand)) return false;
            std::memcpy(out,reinterpret_cast<const void*>(address),size);return true;
        };
        const auto receipt=r.prepare_submission(h<VkQueue>(719),0,{&submit,1},{},scenario==11 ? +no_indirect_read : +read);
        if(alpha) {
            const bool resolved=scenario==16 || scenario==17 || scenario==25 || scenario==28 || scenario==30 ||
                scenario==32 || scenario==33 || scenario==35;
            const auto ordinal=scenario==23 ? 2u : 1u;
            if(receipt && receipt->submitted_depth_alpha.size()!=unsigned(resolved)) {
                std::cerr<<"alpha case "<<scenario<<": positions="<<receipt->submitted_position_reads.size();
                if(receipt->depth_alpha_miss) std::cerr<<" miss="<<receipt->depth_alpha_miss->cause
                    <<" material="<<receipt->depth_alpha_miss->material<<" texture="<<receipt->depth_alpha_miss->texture;
                std::cerr<<'\n';
            }
            check(receipt && receipt->submitted_depth_alpha.size()==unsigned(resolved),
                "depth requires every selected descriptor and readable, current material bytes");
            if(!resolved && scenario!=24)
                check(receipt->depth_alpha_miss && receipt->depth_alpha_miss->execution==ordinal,
                "rejection is attributed to the specific flattened draw");
            if(resolved) {
                const auto& inputs=receipt->submitted_depth_alpha.at(ordinal);
                check(inputs.materials.size()==(scenario==17 ? 2u : 1u) &&
                    inputs.textures.size()==inputs.materials.size()*fields && inputs.textures[0].element==255 &&
                    inputs.textures[0].image.view==view && inputs.textures[0].update_after_bind,
                    "the exact current B34 records select their current B12 images, not the dense array");
                for(size_t n{};n<fields;++n) {
                    check(inputs.textures[n].element==first_textures[n],"every material sample must be tracked");
                    if(scenario==17) check(inputs.textures[fields+n].element==next_textures[n],
                        "multi-draw ignores zero-count entries and certifies both live rows");
                }
                check(inputs.uploads.size()==(track_upload ? fields : 0u),
                    "one four-byte receipt per shader-selected word only for observed upload");
                for(size_t n{};n<inputs.uploads.size();++n) {
                    const auto& upload=inputs.uploads[n];
                    check(upload.publication && upload.slice.buffer==material && upload.slice.allocation==material_memory &&
                        upload.slice.size==4 && upload.slice.memory_offset==512u+fixture.texture_offsets[n] &&
                        upload.native==(scenario==30) && upload.caller_rva==(scenario==30 ? caller : 0),
                        "receipt identifies the original upload and exact word, not the page or entire record");
                }
                if(scenario==25) write_texture(255,VK_IMAGE_LAYOUT_GENERAL);
                if(scenario==33) {
                    const auto at=512u+fixture.texture_offsets[0];
                    r.mapped(material_memory,at,4,reinterpret_cast<uintptr_t>(material_bytes.data()+at));
                }
                r.complete_submission(receipt,scenario==16 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS);
                check(receipt->submitted_depth_alpha.size()==
                    unsigned(scenario==17 || (track_upload && scenario!=33)),
                    "failed submits and updates racing the observed submit retain no alpha receipt");
            }
            continue;
        }
        const bool expect=scenario==0 || scenario==8 || scenario==9 || scenario==13 || scenario==15 ||
            scenario==16 || scenario==18 || scenario==19;
        check(receipt && receipt->submitted_position_reads.size()==unsigned(expect),
            "every reachable row must be valid; no receipt for unreadable or out-of-bounds indirect arguments");
        if(expect) {
            const auto& table=receipt->submitted_position_reads.at(1);
            const bool single=scenario==0 || scenario==13 || scenario>=16;
            check(table.size()==(single ? 1u : 2u)*(contract.indexed_tangent_table ? 2u : 1u),
                "the submit receipt contains only the exact slots reachable by the draw");
            const auto& access=table.front();
            check(access.element==137 && access.buffer==positions && access.offset==512 && access.range==256 &&
                access.read_only && access.update_after_bind,"the sparse descriptor comes from current B52 bytes");
            check(!contract.indexed_tangent_table ||
                (table[1].binding==40 && table[1].element==128 && table[1].offset==1024),
                "the two-table shader must resolve its separate current B40 input");
            if(!single) {
                const auto& extra=table[contract.indexed_tangent_table ? 2 : 1];
                check(extra.binding==39 && extra.element==138 && extra.offset==768,
                    "the second live B52 row is included; zero-count indirect draws do not consume a row");
            }
            if(scenario==18) write(1,39,137,storage,positions,1792,256);
            r.complete_submission(receipt,scenario>=18 ? VK_SUCCESS : VK_ERROR_DEVICE_LOST);
            check(receipt->submitted_position_reads.size()==unsigned(scenario==19),
                "only a successful submit with an unchanged selected slot can retain the position receipt");
        }
    }
}
void native_cluster_layout_tests(const char* path,bool skinning_only=false,bool footprint=false) {
    const auto words=shader_words(path);
    for(unsigned scenario{};scenario<6;++scenario) {
        PrivateCameraResources r;
        if(skinning_only) r.enable_skinning_probe(true);
        if(footprint) r.enable_draw_journal();
        const auto allocation_layout=h<VkDescriptorSetLayout>(511), pipeline_set_layout=h<VkDescriptorSetLayout>(512);
        const auto pl=h<VkPipelineLayout>(513);const auto pool=h<VkDescriptorPool>(514);
        const auto set=h<VkDescriptorSet>(515);const auto shader=h<VkShaderModule>(516);
        const auto pipeline=h<VkPipeline>(517);const auto command=h<VkCommandBuffer>(518);
        const auto buffer=h<VkBuffer>(519);const auto memory=h<VkDeviceMemory>(520);
        constexpr auto dyn=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, storage=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr uint32_t slots[]{24,25,26,27,28,29,44,45};
        constexpr uint32_t counts[]{1,1000,40,16,400,1,1,1};
        std::array<VkDescriptorSetLayoutBinding,8> bindings{};
        std::array<VkDescriptorBindingFlags,8> flags{};
        for(size_t i{};i<bindings.size();++i) {
            const bool dynamic=i==0 || i==5;
            bindings[i]={slots[i],dynamic ? dyn : storage,counts[i],VK_SHADER_STAGE_ALL,nullptr};
            flags[i]=dynamic ? 0 : VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
        }
        if(scenario==2) bindings[1].descriptorCount=999;
        if(scenario==3) bindings[0].stageFlags=VK_SHADER_STAGE_COMPUTE_BIT;
        const VkDescriptorSetLayoutBindingFlagsCreateInfo chain{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
            nullptr,static_cast<uint32_t>(flags.size()),flags.data()};
        VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,&chain,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,static_cast<uint32_t>(bindings.size()),bindings.data()};
        r.layout(allocation_layout,layout);
        // Identical definitions do not require the same input order or handle.
        std::reverse(bindings.begin(),bindings.end()); std::reverse(flags.begin(),flags.end());
        r.layout(pipeline_set_layout,layout);
        const auto expected=scenario==0 ? allocation_layout : pipeline_set_layout;
        VkPipelineLayoutCreateInfo lp{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};lp.setLayoutCount=1;lp.pSetLayouts=&expected;
        r.pipeline_layout(pl,lp);
        if(scenario==4) {r.destroy_layout(pipeline_set_layout);r.layout(pipeline_set_layout,layout);}
        VkDescriptorPoolCreateInfo p{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        p.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;r.pool(pool,p);
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        a.descriptorPool=pool;a.descriptorSetCount=1;a.pSetLayouts=&allocation_layout;r.allocated(a,{&set,1});
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};b.size=32768;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if(skinning_only) b.usage|=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        r.buffer(buffer,b);
        VkMemoryAllocateInfo m{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};m.allocationSize=b.size;r.memory(memory,m);r.bind_memory(buffer,memory,0);
        std::vector<VkDescriptorBufferInfo> infos(1000,{buffer,0,512});
        for(const auto& binding:bindings) {
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w.dstSet=set;w.dstBinding=binding.binding;
            w.descriptorType=binding.descriptorType;w.descriptorCount=binding.descriptorCount;w.pBufferInfo=infos.data();
            if((skinning_only || footprint) && binding.binding==25) --w.descriptorCount;
            r.updated({&w,1},{});
        }
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};sm.pCode=words.data();sm.codeSize=words.size()*4;
        r.shader(shader,sm);
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;stage.module=shader;stage.pName="main";
        r.pipeline(pipeline,pl,VK_PIPELINE_BIND_POINT_COMPUTE,{&stage,1},true);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r.commands(h<VkCommandPool>(521),VK_COMMAND_BUFFER_LEVEL_PRIMARY,{&command,1});
        r.begin(command,VK_SUCCESS,(skinning_only || footprint) ? &begin : nullptr);
        r.bind_pipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
        const uint32_t offsets[]{1280,21504};
        const auto compute=VK_PIPELINE_BIND_POINT_COMPUTE;
        r.bind(command,compute,pl,0,{&set,1},{offsets,scenario==5 ? 1u : 2u});
        r.bind(command,VK_PIPELINE_BIND_POINT_GRAPHICS,h<VkPipelineLayout>(999),0,{&set,1},{});
        if(footprint) {
            r.shader_command(command,PrivateCameraResources::ShaderCommand::Dispatch,true,true,{},
                std::array<uint32_t,3>{529,1,1});
            r.end(command,VK_SUCCESS);
            const auto next_buffer=h<VkBuffer>(522);
            r.buffer(next_buffer,b);r.bind_memory(next_buffer,memory,0);
            VkDescriptorBufferInfo latest{next_buffer,4096,256};
            VkWriteDescriptorSet update{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            update.dstSet=set;update.dstBinding=44;update.descriptorCount=1;update.descriptorType=storage;update.pBufferInfo=&latest;
            r.updated({&update,1},{});
            r.semaphore(h<VkSemaphore>(524),VkSemaphoreCreateInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO});
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount=1;si.pCommandBuffers=&command;
            const auto queue=h<VkQueue>(523);
            const auto submit=r.prepare_submission(queue,0,{&si,1},{});
            check(submit && (submit->submitted_skinning_stores.count(1)==(scenario<2)),
                "only a pinned shader and an exact original dispatch may claim possible skinning stores");
            if(scenario<2) {
                const auto& writes=submit->submitted_skinning_stores.at(1);
                check(writes[0].buffer==next_buffer && writes[0].offset==4096 && writes[0].size==256 &&
                    writes[1].buffer==buffer && writes[1].size==512,
                    "UAB outputs use the submitted range, not the previously recorded entry");
                check(!submit->execution_order.front().recording->calls[0].buffer_bindings_complete,
                    "write footprint never certifies the unread bindless array");
                r.complete_submission(submit,VK_ERROR_DEVICE_LOST);
                check(submit->submitted_skinning_stores.empty(),"failed application submission discards the footprint");
                r.suspend_binary_sync();
                const auto uncertain=r.prepare_submission(queue,0,{&si,1},{});
                check(uncertain && uncertain->submitted_skinning_stores.empty(),
                    "untracked Vulkan work disables the submit-scoped UAB proof");
            }
            continue;
        }
        if(skinning_only) {
            check(r.maybe_skinning_set(set)==(scenario!=2 && scenario!=3),"only the exact skinning set is published to the write filter");
            const auto candidate=r.capture_skinning_only(command,{16,1,1});
            const auto snapshot=r.skinning_readback_source(command);
            check(candidate==bool(snapshot) && candidate==(scenario<2),"only a pinned shader and valid binding can snapshot");
            r.end(command,VK_SUCCESS);
            if(snapshot) {
                check(snapshot->input.rows.offset==1280 && snapshot->input.groups.offset==21504 &&
                    snapshot->input.rejected_slot==999,"copy sources retain actual dynamic offsets and the first missing entry");
                const auto seen=r.skinning_readback_slots(*snapshot);
                check(seen && seen->count()==999 && !seen->test(999),"unknown descriptor slots are not certified");
                r.reset_command(command);
                check(!r.skinning_readback_slots(*snapshot),"a reused command recording cannot certify an old snapshot");
            }
            continue;
        }
        const auto access=r.buffer_accesses(command,compute);
        check(bool(access)==(scenario<2),"exact cluster declaration is observed; near matches and stale layouts are rejected");
        if(access) {
            const auto find=[&](uint32_t binding) {
                return std::find_if(access->begin(),access->end(),[&](const auto& entry){return entry.binding==binding;});
            };
            const auto grid=find(24), coordinate=find(29), output=find(44);
            check(grid!=access->end() && grid->offset==1280 && grid->read_only &&
                coordinate!=access->end() && coordinate->offset==21504 &&
                output!=access->end() && !output->read_only && output->update_after_bind,
                "cluster access keeps exact dynamic intervals and writable reflected output");
            check(!r.bound_set(command,compute,0,true),"native metadata cannot authorize a replacement descriptor set");
        }
    }
}
void pipeline_tests(const char* path,const char* runtime_path) {
    const auto words=shader_words(path);
    {
        auto stock=std::make_unique<PrivateCameraResources>();
        stock->enable_stock_sample_filter(2);
        stock->enable_draw_journal(false);
        std::array<std::thread,4> threads;
        for(size_t n=0;n<threads.size();++n) threads[n]=std::thread([&,n] {
            const auto module=h<VkShaderModule>(100+n);
            const VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,
                words.size()*sizeof(uint32_t),words.data()};
            for(unsigned iteration=0;iteration<32;++iteration) {
                stock->shader(module,info);
                stock->destroy_shader(module);
            }
        });
        for(auto& thread:threads) thread.join();
        check(stock->healthy(),"parallel stock shader reflection and module reuse");
    }
    // Remap the synthetic shader's ordinary descriptors to representative
    // bindings in the captured world table, without requiring game shaders.
    auto world_words=words;
    unsigned world_bindings{};
    for(size_t i=5;i<world_words.size();) {
        const auto count=world_words[i]>>16;
        check(count && count<=world_words.size()-i,"valid synthetic SPIR-V instruction bounds");
        if((world_words[i]&0xffff)==71 && count==4) { // OpDecorate
            auto& value=world_words[i+3];
            if(world_words[i+2]==34 && value==0) value=1; // DescriptorSet
            if(world_words[i+2]==33) { // Binding
                if(value==53) {value=54;++world_bindings;}
                else if(value==28) {value=24;++world_bindings;}
                else if(value==44) {value=25;++world_bindings;}
            }
        }
        i+=count;
    }
    check(world_bindings==3,"synthetic shader has all three world-table bindings");
    for (bool exact : {true,false}) {
        PipelineFixture f(world_words);
        constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
        const auto world=h<VkDescriptorSetLayout>(190),empty=h<VkDescriptorSetLayout>(191);
        constexpr uint32_t slots[]{12,13,14,17,18,19,24,25,26,33,34,35,39,40,54,58,59,60,61};
        constexpr uint32_t counts[]{8000,200,128,64,2,32,1,500,300,3000,5000,4000,2000,1500,1,1,1,1,1};
        std::array<VkDescriptorSetLayoutBinding,std::size(slots)> layout{};
        std::array<VkDescriptorBindingFlags,std::size(slots)> flags{};
        for(size_t i=0;i<layout.size();++i) {
            layout[i]={slots[i],i<6 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER :
                i<14 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                counts[i],VK_SHADER_STAGE_ALL,nullptr};
            flags[i]=i<14 ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0;
        }
        if(!exact) --layout[12].descriptorCount;
        VkDescriptorSetLayoutBindingFlagsCreateInfo flag_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        flag_info.bindingCount=flags.size();flag_info.pBindingFlags=flags.data();
        VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        f.r.layout(empty,dl);
        dl.pNext=&flag_info;dl.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        dl.bindingCount=layout.size();dl.pBindings=layout.data();f.r.layout(world,dl);
        const VkDescriptorSetLayout set_layouts[]{empty,world};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount=2;pl.pSetLayouts=set_layouts;f.r.pipeline_layout(f.pipeline_layout,pl);
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;f.r.pool(f.pool,pi);
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool=f.pool;alloc.descriptorSetCount=1;alloc.pSetLayouts=&world;
        f.r.allocated(alloc,{&f.set,1});
        const uint32_t bindings[]{54,24,25};
        for(size_t i=0;i<std::size(bindings);++i) {
            VkDescriptorBufferInfo info{f.buffers[i],0,f.sizes[i]};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet=f.set;w.dstBinding=bindings[i];w.descriptorCount=1;w.pBufferInfo=&info;
            w.descriptorType=i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            f.r.updated({&w,1},{});
        }
        const uint32_t offsets[5]{};
        f.r.bind(f.cmd,point,f.pipeline_layout,1,{&f.set,1},offsets);
        f.make_pipeline();f.r.bind_pipeline(f.cmd,point,f.pipeline);
        const auto inventory=f.r.buffer_accesses(f.cmd,point);
        check(bool(inventory)==exact,"only the exact 19-binding retail world table is recognized");
        if(inventory) {
            check(inventory->size()==3 && std::ranges::any_of(*inventory,[](const auto& a){
                return a.set==1 && a.binding==24 && a.update_after_bind;
            }),"world metadata retains its real B24 binding and mutability");
            check(!f.r.bound_set(f.cmd,point,1,true),"world metadata never authorizes a clone");
            const VkDescriptorBufferInfo info{f.buffers[1],0,f.sizes[1]};
            VkWriteDescriptorSet same{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            same.dstSet=f.set;same.dstBinding=24;same.descriptorCount=1;
            same.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;same.pBufferInfo=&info;
            const auto guard=f.r.lock();
            check(f.r.redundant_descriptor_write(guard,same,true),"an unchanged observation-table binding needs no ledger update");
            const VkDescriptorBufferInfo camera{f.buffers[0],0,f.sizes[0]};
            same.dstBinding=54;same.descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;same.pBufferInfo=&camera;
            check(!f.r.redundant_descriptor_write(guard,same,true),"ordinary camera binding never uses the unlocked fast path");
        }
    }
    for(unsigned scenario=0;scenario<4;++scenario) {
        PipelineFixture f(words);
        constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
        const auto lower=h<VkDescriptorSetLayout>(180),empty=h<VkDescriptorSetLayout>(181);
        const auto other=h<VkPipelineLayout>(182);
        const auto upper=h<VkDescriptorSet>(183);
        std::array<VkDescriptorSetLayoutBinding,3> bindings{};
        for(size_t i=0;i<bindings.size();++i)
            bindings[i]={f.bindings[i],i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        if(scenario==1) bindings[0].stageFlags|=VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dl.bindingCount=bindings.size();dl.pBindings=bindings.data();f.r.layout(lower,dl);
        if(scenario==3) f.r.layout(f.layout,dl); // same handle, new lifetime
        dl.bindingCount=0;dl.pBindings=nullptr;f.r.layout(empty,dl);
        const std::array set_layouts{lower,empty};
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,4};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount=set_layouts.size();pl.pSetLayouts=set_layouts.data();
        if(scenario==2) {pl.pushConstantRangeCount=1;pl.pPushConstantRanges=&push;}
        f.r.pipeline_layout(other,pl);
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool=f.pool;alloc.descriptorSetCount=1;alloc.pSetLayouts=&empty;
        f.r.allocated(alloc,{&upper,1});
        f.r.bind(f.cmd,point,other,1,{&upper,1},{});
        f.pipeline_layout=other;f.make_pipeline();f.r.bind_pipeline(f.cmd,point,f.pipeline);
        const auto access=f.r.buffer_accesses(f.cmd,point);
        check(bool(access)==(scenario==0),"higher descriptor bind keeps a lower set only with a current compatible prefix");
        if(access) {
            check(access->size()==3 && std::ranges::all_of(*access,[&](const auto& a){return a.descriptor_set==f.set;}),
                "retained lower-set observation uses its original resources");
            check(!f.r.bound_set(f.cmd,point,0),"observation does not promote compatible layouts into private replay");
        }
    }
    auto higher_words=words;
    for(size_t i=5;i<higher_words.size();i+=higher_words[i]>>16)
        if((higher_words[i]&0xffff)==71 && (higher_words[i]>>16)==4 && higher_words[i+2]==34)
            higher_words[i+3]=1;
    for(unsigned scenario=0;scenario<3;++scenario) {
        PipelineFixture f(higher_words);
        constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
        const auto lower=h<VkDescriptorSetLayout>(196);
        std::array<VkDescriptorSetLayoutBinding,3> bindings{};
        for(size_t i=0;i<bindings.size();++i)
            bindings[i]={f.bindings[i],i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        if(scenario==1) bindings[0].stageFlags|=VK_SHADER_STAGE_FRAGMENT_BIT;
        f.r.layout(lower,{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,uint32_t(bindings.size()),bindings.data()});
        const auto lower_only=h<VkPipelineLayout>(197);
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,4};
        VkPipelineLayoutCreateInfo lp{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        lp.setLayoutCount=1;lp.pSetLayouts=&lower;
        if(scenario==2) {lp.pushConstantRangeCount=1;lp.pPushConstantRanges=&push;}
        f.r.pipeline_layout(lower_only,lp);
        const auto original=h<VkPipelineLayout>(198);
        const VkDescriptorSetLayout both[]{f.layout,f.layout};
        lp={VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};lp.setLayoutCount=2;lp.pSetLayouts=both;
        f.r.pipeline_layout(original,lp);
        f.pipeline_layout=original;f.make_pipeline();f.r.bind_pipeline(f.cmd,point,f.pipeline);
        const VkDescriptorSet bound[]{f.set,f.set};
        f.r.bind(f.cmd,point,original,0,bound,{});
        check(bool(f.r.buffer_accesses(f.cmd,point)),"world set initially valid");
        const auto opaque=h<VkDescriptorSet>(200);
        f.r.bind(f.cmd,point,original,0,{&opaque,1},{});
        check(bool(f.r.buffer_accesses(f.cmd,point)),"an untracked compatible lower set cannot erase unrelated higher sets");
        const auto new_lower=h<VkDescriptorSet>(199);
        f.r.allocated({VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,f.pool,1,&lower},{&new_lower,1});
        f.r.bind(f.cmd,point,lower_only,0,{&new_lower,1},{});
        const auto access=f.r.buffer_accesses(f.cmd,point);
        check(bool(access)==(scenario==0),"only compatible lower rebinds preserve the upper set");
        if(access) check(std::ranges::all_of(*access,[&](const auto& b){return b.set==1 && b.descriptor_set==f.set;}),
            "preserved set retains the original binding and world resources");
        f.r.bind(f.cmd,point,original,0,{&f.set,1},{});
        check(bool(f.r.buffer_accesses(f.cmd,point))==(scenario==0),"rebinding a lower set never resurrects disturbed world bindings");
    }
    for(const auto flags:{VkDescriptorBindingFlags(0),VkDescriptorBindingFlags(VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT)}) {
        PipelineFixture f(shader_words(runtime_path),true,flags);
        VkDescriptorBufferInfo slot{f.buffers[1],0,64};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet=f.set;write.dstBinding=39;write.descriptorCount=1;write.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo=&slot;
        auto lock=f.r.lock();
        check(f.r.redundant_descriptor_write(lock,write)==bool(flags),
            "only an exact observed update-after-bind slot can leave the observer unchanged");
        slot.offset=64;
        check(!f.r.redundant_descriptor_write(lock,write),"different range is not an idempotent rewrite");
        slot.offset=0;write.dstArrayElement=2;
        check(!f.r.redundant_descriptor_write(lock,write),"unpopulated slot is not an idempotent rewrite");
        write.dstArrayElement=0;
        VkBufferCreateInfo replacement{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        replacement.size=8192;replacement.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        f.r.buffer(f.buffers[1],replacement);
        check(!f.r.redundant_descriptor_write(lock,write),"same raw buffer handle with a new generation is not a rewrite");
    }
    for(int variant=0;variant<6;++variant) {
        using R=PrivateCameraResources;
        PipelineFixture f(words,false,0,0,false,true);
        auto& r=f.r;
        r.begin(f.cmd,VK_SUCCESS);
        constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
        if(variant==0) {
            f.bind();
            check(r.command_point(f.cmd,point) && f.resolve(1),"immediate compute binds visible to a pre-dispatch query");
        }
        const auto stage=[&] {
            r.stock_compute_pipeline(f.cmd,f.pipeline);
            auto set=f.set;
            r.stock_bind(f.cmd,f.pipeline_layout,0,{&set,1},{},point);
            set=VK_NULL_HANDLE;
        };
        auto guard=r.lock();
        auto worker=std::async(std::launch::async,stage);
        const auto ready=worker.wait_for(std::chrono::milliseconds(500));
        guard.unlock();worker.get();
        check(ready==std::future_status::ready,"stock compute bind arguments are command-owned");
        if(variant==0)
            check(!r.command_point(f.cmd,point) && !f.resolve(1),"a staged bind cannot expose the prior dispatch");
        if(variant==1) {
            r.destroy_pipeline(f.pipeline);f.make_pipeline();
        } else if(variant==2) {
            VkDescriptorBufferInfo info{f.buffers[1],0,128};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet=f.set;w.dstBinding=44;w.descriptorCount=1;w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo=&info;r.updated({&w,1},{});
        } else if(variant==3) {
            r.reset_command(f.cmd);r.begin(f.cmd,VK_SUCCESS);
        } else if(variant==4) {
            // An immediate spill must come after all pending bindings.
            for(int i=0;i<4;++i) r.stock_bind(f.cmd,f.pipeline_layout,0,{&f.set,1},{},point);
            r.stock_graphics_pipeline(f.cmd,h<VkPipeline>(9001));
        } else if(variant==5) {
            const auto child=h<VkCommandBuffer>(991);
            r.commands(h<VkCommandPool>(992),VK_COMMAND_BUFFER_LEVEL_SECONDARY,{&child,1});
            r.begin(child,VK_SUCCESS);r.end(child,VK_SUCCESS);r.executed(f.cmd,{&child,1});
        }
        r.shader_command(f.cmd,R::ShaderCommand::Dispatch,true,true,{},std::array<uint32_t,3>{1,1,1});
        r.end(f.cmd,VK_SUCCESS);
        const auto recorded=r.recorded_camera_commands(f.cmd);
        check(recorded && recorded->calls.size()==1,"one observer record per real dispatch");
        const auto& call=recorded->calls.front();
        if(variant==0 || variant==4)
            check(call.pipeline==f.pipeline && call.access_reflected && call.buffer_bindings_complete &&
                !call.buffers.empty(),"compute sees the staged storage buffer even with graphics binds");
        else if(variant==2)
            check(call.access_reflected && !call.buffer_bindings_complete,"ordinary update invalidates staged compute set");
        else check(!call.access_reflected,"compute state does not survive reuse, reset or secondary execution");
    }
    for (const uint32_t table_size : {0u, 2048u}) {
        PipelineFixture f(words, false, 0, table_size);
        f.upload(0,true);f.upload(1,true);
        const auto start = std::chrono::steady_clock::now();
        const bool timed = std::getenv("DETROITVR_BENCH_DESCRIPTOR_WALKS") != nullptr;
        for (unsigned i=0; i<(timed ? 100000u : 1u); ++i)
            f.r.potential_shader_writes(f.cmd, VK_PIPELINE_BIND_POINT_COMPUTE);
        if (timed) std::cout << "100000 storage-write checks, " << table_size << " unrelated samplers: "
            << std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count()
            << " us\n";
        check(f.r.camera_sources(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE).size()==2,
            "large unrelated descriptor table does not contaminate read-only camera input");
        const std::vector<std::byte> bytes(f.sizes[2]);
        check(!f.r.cpu_upload({102,f.buffers[2],0,f.pointer(2),bytes}),
            "writable storage still invalidates CPU data alongside a large texture table");
    }
    {
        PipelineFixture f(words,false,0,0,true);
        constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
        const auto start=std::chrono::steady_clock::now();
        for(unsigned i{};i<10000;++i) f.r.potential_shader_writes(f.cmd,point);
        const auto first=f.r.finish_draw_window({},nullptr);
        check(first.storage_taint_walks==1 && first.storage_taint_reuses==9999,
            "unchanged repeated calls walk writable storage once");
        if(std::getenv("DETROITVR_BENCH_DESCRIPTOR_WALKS"))
            std::cout<<"10000 cached taint checks: "<<std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now()-start).count()<<" us\n";
        f.r.destroy_buffer(f.buffers[2]);VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        b.size=8192;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;f.r.buffer(f.buffers[2],b);
        VkMemoryAllocateInfo m{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};m.allocationSize=b.size;
        f.r.memory(f.memories[2],m);f.r.bind_memory(f.buffers[2],f.memories[2],0);
        f.r.mapped(f.memories[2],0,VK_WHOLE_SIZE,f.pointer(2));f.upload(2);
        f.r.potential_shader_writes(f.cmd,point);
        const std::vector<std::byte> data(f.sizes[2]);
        check(!f.r.cpu_upload({102,f.buffers[2],0,f.pointer(2),data}) &&
            f.r.finish_draw_window({},nullptr).storage_taint_walks==1,
            "reused buffer and allocation handles are tainted again, not admitted from cached writes");
        VkDescriptorBufferInfo slot{f.buffers[1],0,512};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=f.set;w.dstBinding=44;w.descriptorCount=1;w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w.pBufferInfo=&slot;
        f.r.updated({&w,1},{});f.bind();
        f.r.potential_shader_writes(f.cmd,point);
        check(!f.resolve(1) && f.r.finish_draw_window({},nullptr).storage_taint_walks==1,
            "descriptor rewrites taint newly writable ranges instead of reusing the previous walk");
    }
    {
        PipelineFixture f(words);
        check(f.r.camera_sources(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE).empty(),"shader ABI and mapped bytes are not native ownership");
        f.upload(0,true);f.upload(1,true);
        const auto sources=f.r.camera_sources(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE);
        check(sources.size()==2,"both CPU camera routes expose their owned upload, never generated GPU output");
        check(sources[0].pipeline==f.pipeline && sources[0].pipeline_generation!=0,"actual compiled pipeline version retained");
        check(sources[0].pipeline_generation!=sources[0].source.pipeline_layout_generation,
            "pipeline and pipeline-layout generations are separate lifetime identities");
        check(f.r.source_slice(sources[0].source).has_value(),"current CPU publication resolves its real allocation slice");
        auto stale=sources[0].source;++stale.generation.buffer;
        check(!f.r.source_slice(stale),"recycled buffer cannot resolve an old CPU source");
        stale=sources[0].source;++stale.generation.contents;
        check(!f.r.source_slice(stale),"another CPU publication is not the recorded source");
        f.r.destroy_shader(f.shader);
        f.r.potential_shader_writes(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE);
        check(f.resolve(0) && f.resolve(1) && !f.resolve(2),"compiled pipeline survives module destruction; only writable output tainted");
        check(f.r.camera_sources(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE).size()==2,"read-only viewport survives actual compute consumption");
    }
    {
        PipelineFixture f(words); f.upload(0,true); f.upload(1,true);
        const auto child=h<VkCommandBuffer>(190);
        f.r.commands(h<VkCommandPool>(191),VK_COMMAND_BUFFER_LEVEL_SECONDARY,{&child,1});
        f.r.begin(child,VK_SUCCESS); f.r.end(child,VK_SUCCESS);
        check(f.r.camera_sources(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE).size()==2,"primary bindings initially observed");
        f.r.executed(f.cmd,{&child,1});
        check(f.r.camera_sources(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE).empty(),
            "secondary execution invalidates primary pipeline and descriptor state, not only raster state");
        f.bind();
        check(f.r.camera_sources(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE).size()==2,
            "explicit native rebind restores observable primary state");
    }
    for(unsigned scenario=0;scenario<10;++scenario) {
        PipelineFixture f(words);f.upload(0,true);f.upload(1,true);
        switch(scenario) {
        case 0:f.r.destroy_pipeline(f.pipeline);break;
        case 1:f.make_pipeline();break; // handle ABA: the old bind is not the new pipeline
        case 2:f.r.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,h<VkPipeline>(999));break;
        case 3:f.make_pipeline(false);f.bind();break;
        case 4:f.make_pipeline(true,"other");f.bind();break;
        case 5:f.make_pipeline(true,"main",VK_SHADER_STAGE_VERTEX_BIT);f.bind();break;
        case 6:f.r.destroy_pipeline_layout(f.pipeline_layout);break;
        case 7:f.r.begin(f.cmd,VK_SUCCESS);f.r.bind(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,f.pipeline_layout,0,std::span(&f.set,1),{});break;
        case 8:f.r.destroy_shader(f.shader);f.make_pipeline();f.bind();break;
        case 9:f.r.end(f.cmd,VK_SUCCESS);break;
        }
        check(f.r.camera_sources(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE).empty(),"missing/stale/unsupported pipeline never proves consumption");
        f.r.potential_shader_writes(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE);
        check(!f.resolve(1),"unknown compiled access must not protect storage camera inputs");
    }
    {
        PipelineFixture f(words);
        // A writable alias must invalidate the read-only binding too.
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};b.size=800;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        f.r.buffer(f.buffers[2],b);f.r.bind_memory(f.buffers[2],f.memories[1],0);
        VkDescriptorBufferInfo info{f.buffers[2],0,512};VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=f.set;w.dstBinding=44;w.descriptorCount=1;w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w.pBufferInfo=&info;
        f.r.updated(std::span(&w,1),{});f.bind();
        f.r.potential_shader_writes(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE);
        check(!f.resolve(1),"NonWritable does not excuse a writable memory alias in another binding");
    }
    {
        PipelineFixture f(words);f.upload(0,true);f.upload(1,true);
        using Kind=PrivateCameraResources::ShaderCommand;
        check(!f.r.recorded_camera_commands(f.cmd),"an unfinished recording is not executable camera evidence");
        f.r.shader_command(f.cmd,Kind::Dispatch,false,true);
        f.r.shader_command(f.cmd,Kind::Dispatch,true,true);
        f.r.potential_shader_writes(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE);
        f.r.shader_command(f.cmd,Kind::DispatchIndirect,true,true);
        f.r.end(f.cmd,VK_SUCCESS);
        const auto recorded=f.r.recorded_camera_commands(f.cmd);
        check(recorded && recorded->calls.size()==3 && recorded->calls[0].cameras.empty(),"zero-work command never stamps camera consumption");
        check(recorded->calls[1].cameras.size()==2 && recorded->calls[2].cameras.size()==2,"original calls retain both exact input routes");
        check(recorded->calls[1].buffer_bindings_complete && recorded->calls[2].buffer_bindings_complete &&
            recorded->calls[2].buffers.size()==3,"GPU-owned output keeps resource identity without fabricating a CPU snapshot");
        for(const auto& access:recorded->calls[2].buffers) if(access.binding==44) {
            check(!access.read_only && access.camera_role==QuanticCameraBufferRole::GeneratedMatrices &&
                access.buffer==f.buffers[2] && access.allocation==f.memories[2] && access.range==512 &&
                access.buffer_generation && access.allocation_generation,"generated output keeps its exact writable allocation/slice");
        }
        check(recorded->calls[1].cameras[0]==recorded->calls[2].cameras[0],"immutable camera versions shared, not recopied for every draw");
        check(recorded->calls[2].kind==Kind::DispatchIndirect && recorded->calls[2].order==3,"indirect is distinct from proven actual invocation count");
        f.r.begin(f.cmd,VK_SUCCESS);f.bind();
        f.r.shader_command(f.cmd,Kind::Dispatch,true,true);f.r.end(f.cmd,VK_SUCCESS);
        const auto second=f.r.recorded_camera_commands(f.cmd);
        check(second && second->generation!=recorded->generation && second->calls.size()==1,"command reset cannot inherit an older call list");
        f.r.free_commands(std::span(&f.cmd,1));
        check(!f.r.recorded_camera_commands(f.cmd) && recorded->calls[1].cameras[0]->source.bytes.size()!=0,
            "held immutable snapshot survives retirement, but retired handle cannot authorize submission");
    }
    {
        PipelineFixture f(words);f.upload(0,true);
        f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,false);f.r.end(f.cmd,VK_SUCCESS);
        check(!f.r.healthy() && !f.r.recorded_camera_commands(f.cmd),"legacy redirect cannot masquerade as original descriptor consumption");
    }
    {
        PipelineFixture f(words);f.upload(0,true);
        f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);f.r.end(f.cmd,VK_ERROR_UNKNOWN);
        check(!f.r.recorded_camera_commands(f.cmd),"failed EndCommandBuffer discards camera evidence");
    }
    for(const bool journal:{false,true}) {
        PipelineFixture f(words,false,0,0,journal);f.upload(0,true);
        f.r.destroy_buffer(f.buffers[2]);
        f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);f.r.end(f.cmd,VK_SUCCESS);
        const auto recorded=f.r.recorded_camera_commands(f.cmd);
        check(recorded && !recorded->calls[0].buffer_bindings_complete && recorded->calls[0].buffers.empty(),
            "partial descriptor resource history cannot count as a complete generated-buffer dependency");
        const auto& rejection=recorded->calls[0].buffer_rejection;
        check(bool(rejection.reason)==journal,"binding detail is recorded only with the draw journal");
        if(journal) check(std::string_view(rejection.reason)=="untracked-buffer" && !rejection.set &&
            rejection.binding==44 && !rejection.element,"first missing binding names the exact reflected descriptor");
    }
    {
        PipelineFixture f(words,false,0,0,true);
        constexpr auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
        const auto not_observed=h<VkDescriptorSet>(19999);
        f.r.bind(f.cmd,point,f.pipeline_layout,0,{&not_observed,1},{});
        f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);
        f.r.end(f.cmd,VK_SUCCESS);
        const auto observed=f.r.recorded_camera_commands(f.cmd);
        check(observed && observed->calls.size()==1 && !observed->calls[0].buffer_bindings_complete &&
            observed->calls[0].buffer_rejection.reason &&
            std::string_view(observed->calls[0].buffer_rejection.reason)=="bind-set-allocation-untracked" &&
            observed->calls[0].buffer_rejection.shader_digest_prefix,
            "capture the actual bind failure and owning shader instead of the generic disturbed-set label");
    }
    for(const auto flags:{VkDescriptorBindingFlags(0),VkDescriptorBindingFlags(VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT)}) {
        PipelineFixture f(shader_words(runtime_path),true,flags);f.upload(0,true);f.upload(1,true);
        f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);
        f.r.potential_shader_writes(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE);f.r.end(f.cmd,VK_SUCCESS);
        const auto recorded=f.r.recorded_camera_commands(f.cmd);
        check(recorded && recorded->calls[0].access_reflected && recorded->calls[0].buffer_bindings_complete,
            "runtime descriptor array extent resolved from real layout, not zero or an assumed element");
        const auto& call=recorded->calls[0];check(call.buffers.size()==5,"both bounded runtime array elements observed");
        size_t count{};for(const auto& a:call.buffers) if(a.binding==39) {
            check(a.element==count && a.offset==count*64 && a.range==64 && a.read_only && a.update_after_bind==bool(flags),
                "array element interval and mutable descriptor status retained");++count;
        }
        check(count==2,"runtime array is not silently omitted");
        check(flags ? call.cameras.empty() : call.cameras.size()==2,
            "mutable whole set is metadata only, never cloned as an immutable camera source");
    }
    {
        PipelineFixture f(shader_words(runtime_path),true,0,0,true);
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};b.size=8192;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        f.r.buffer(f.buffers[1],b);f.r.bind_memory(f.buffers[1],f.memories[1],0);
        const VkDescriptorBufferInfo infos[]{{f.buffers[1],0,800},{f.buffers[1],0,64}};
        VkWriteDescriptorSet writes[2]{};
        for(size_t i{};i<std::size(writes);++i) {
            auto& w=writes[i];w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet=f.set;w.dstBinding=i ? 39 : 28;w.descriptorCount=1;
            w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w.pBufferInfo=&infos[i];
        }
        f.r.updated(writes,{});f.bind();
        f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);
        f.r.end(f.cmd,VK_SUCCESS);
        const auto recording=f.r.recorded_camera_commands(f.cmd);
        check(recording && !recording->calls.front().buffer_bindings_complete,"reuse does not authenticate the stale array slot");
        const auto& reject=recording->calls.front().buffer_rejection;
        check(reject.reason && std::string_view(reject.reason)=="stale-buffer" && reject.binding==39 && reject.element==1,
            "each resource checks its buffer generation even when neighboring slots share a handle");
    }
}
}
namespace {
struct ImageFixture {
    PrivateCameraResources r;
    VkCommandBuffer cmd=h<VkCommandBuffer>(900);
    VkRenderPass pass=h<VkRenderPass>(901);
    VkFramebuffer framebuffer=h<VkFramebuffer>(902);
    VkDeviceMemory memory=h<VkDeviceMemory>(903);
    std::array<VkImage,4> images{h<VkImage>(910),h<VkImage>(911),h<VkImage>(912),h<VkImage>(913)};
    std::array<VkImageView,4> views{h<VkImageView>(920),h<VkImageView>(921),h<VkImageView>(922),h<VkImageView>(923)};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    explicit ImageFixture(unsigned dedicated_case=0,bool journal=false,bool stock=false,bool retain=true) {
        if(stock) r.enable_stock_sample_filter();
        if(journal) r.enable_draw_journal(retain);
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mi.allocationSize=8*1024*1024;
        r.memory(memory,mi);
        info.imageType=VK_IMAGE_TYPE_2D; info.format=VK_FORMAT_R8G8B8A8_UNORM; info.extent={512,256,1};
        info.mipLevels=2; info.arrayLayers=2; info.samples=VK_SAMPLE_COUNT_1_BIT;
        info.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_STORAGE_BIT;
        vi.viewType=VK_IMAGE_VIEW_TYPE_2D; vi.format=info.format;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,1,VK_REMAINING_MIP_LEVELS,1,VK_REMAINING_ARRAY_LAYERS};
        for(size_t n{};n<images.size();++n) {
            r.image(images[n],info);
            if(!n && dedicated_case) {
                const auto dedicated=h<VkDeviceMemory>(989);
                VkMemoryDedicatedAllocateInfo target{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
                target.image=images[n];
                if(dedicated_case==2) {
                    target.image=h<VkImage>(980); r.image(target.image,info);
                }
                if(dedicated_case==3) target.pNext=&vi;
                auto allocation=mi;allocation.pNext=&target;r.memory(dedicated,allocation);
                if(dedicated_case==4) {r.destroy_image(images[n]);r.image(images[n],info);}
                r.bind_image_memory(images[n],dedicated,dedicated_case==5?4096:0,1024*1024);
            } else r.bind_image_memory(images[n],memory,n*1024*1024,1024*1024);
            vi.image=images[n]; r.image_view(views[n],vi);
        }
        r.commands(h<VkCommandPool>(904),VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&cmd,1)); r.begin(cmd,VK_SUCCESS);
        std::array<VkAttachmentDescription,4> attachments{};
        for(auto& a:attachments) {
            a.format=info.format; a.samples=info.samples; a.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp=VK_ATTACHMENT_STORE_OP_STORE; a.initialLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            a.finalLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        const VkAttachmentReference color0{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkAttachmentReference input1{0,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkAttachmentReference color1{1,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        std::array<VkSubpassDescription,2> subpasses{};
        for(auto& s:subpasses) {s.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;s.colorAttachmentCount=1;}
        subpasses[0].pColorAttachments=&color0; subpasses[1].pColorAttachments=&color1;
        subpasses[1].inputAttachmentCount=1; subpasses[1].pInputAttachments=&input1;
        const VkSubpassDependency dependency{0,1,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
            VK_DEPENDENCY_BY_REGION_BIT};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount=attachments.size();rp.pAttachments=attachments.data();rp.subpassCount=subpasses.size();
        rp.pSubpasses=subpasses.data();rp.dependencyCount=1;rp.pDependencies=&dependency;r.render_pass(pass,rp);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fi.renderPass=pass;
        fi.attachmentCount=views.size();fi.pAttachments=views.data();fi.width=256;fi.height=128;fi.layers=1;r.framebuffer(framebuffer,fi);
        begin.renderPass=pass;begin.framebuffer=framebuffer;begin.renderArea={{0,0},{256,128}};
    }
    void draw() {r.shader_command(cmd,PrivateCameraResources::ShaderCommand::Draw,true,true);}
};
void stock_reflection_target() {
    ImageFixture f(0,false,true);
    auto& r=f.r;
    check(!r.stock_color_target(f.cmd).generation,"no reflection area outside a render pass");
    r.begin_render_pass(f.cmd,f.begin);
    check(!r.stock_color_target(f.cmd).generation,"do not redirect a multi-subpass scissor");
    r.next_subpass(f.cmd);
    r.end_render_pass(f.cmd);
    VkAttachmentDescription color{};
    color.format=f.info.format;color.samples=VK_SAMPLE_COUNT_1_BIT;
    color.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;color.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    color.initialLayout=color.finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount=1;sub.pColorAttachments=&ref;
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount=1;pass.pAttachments=&color;pass.subpassCount=1;pass.pSubpasses=&sub;
    f.begin.renderPass=h<VkRenderPass>(960);
    r.render_pass(f.begin.renderPass,pass);
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass=f.begin.renderPass;fb.attachmentCount=1;fb.width=256;fb.height=128;fb.layers=1;
    f.begin.renderArea={{8,4},{240,120}};
    uint64_t previous{};
    for(unsigned i=0;i<2;++i) {
        fb.pAttachments=&f.views[i];
        f.begin.framebuffer=h<VkFramebuffer>(961+i);
        r.framebuffer(f.begin.framebuffer,fb);
        r.begin_render_pass(f.cmd,f.begin);
        const auto t=r.stock_color_target(f.cmd);
        check(t.generation && t.generation!=previous && t.area.offset.x==8 && t.area.extent.width==240,
            "target identity follows the live color attachment, not the pipeline template");
        previous=t.generation;
        r.end_render_pass(f.cmd);
        check(!r.stock_color_target(f.cmd).generation,"retired pass cannot supply an area");
    }
}
void stock_framebuffer_growth() {
    ImageFixture f(0,false,true);
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass=f.pass;info.width=256;info.height=128;info.layers=1;
    info.attachmentCount=static_cast<uint32_t>(f.views.size());info.pAttachments=f.views.data();
    VkFramebufferAttachmentsCreateInfo imageless{VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO};
    auto opaque=info;
    opaque.flags=VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT;opaque.pNext=&imageless;opaque.pAttachments=nullptr;
    constexpr uintptr_t base=100000;
    for(uintptr_t n{};n<70000;++n) f.r.framebuffer(h<VkFramebuffer>(base+n),opaque);
    for(uintptr_t n{};n<60000;++n) f.r.framebuffer(h<VkFramebuffer>(base+n),info);
    f.begin.framebuffer=h<VkFramebuffer>(base);
    f.r.begin_render_pass(f.cmd,f.begin);f.r.end_render_pass(f.cmd);
    for(uintptr_t n=60000;n<110000;++n) f.r.framebuffer(h<VkFramebuffer>(base+n),info);
    check(f.r.healthy(),"chapter and loading framebuffer population must not disable stock recording");
    f.r.begin_render_pass(f.cmd,f.begin);f.r.end_render_pass(f.cmd);
    f.begin.framebuffer=h<VkFramebuffer>(base+1);
    f.r.begin_render_pass(f.cmd,f.begin);f.r.end_render_pass(f.cmd);
    f.begin.framebuffer=h<VkFramebuffer>(base+109999);
    f.r.begin_render_pass(f.cmd,f.begin);f.r.end_render_pass(f.cmd);
    f.r.destroy_framebuffer(f.begin.framebuffer);
    f.r.framebuffer(f.begin.framebuffer,opaque);
    f.r.begin_render_pass(f.cmd,f.begin);f.r.end_render_pass(f.cmd);f.r.end(f.cmd,VK_SUCCESS);
    const auto r=f.r.recorded_camera_commands(f.cmd);
    check(r && r->render_passes.size()==10 && r->render_passes[0].after && r->render_passes[2].after &&
        !r->render_passes[4].after && r->render_passes[6].after && !r->render_passes[8].after,
        "recent concrete attachments survive churn; evicted or recycled handles never prove a store");
}
void command_tests() {
    using R = PrivateCameraResources;
    {
        Fixture f(true);
        check(f.upload(),"stock bind test upload");
        const auto draw=[&](VkCommandBuffer cb){f.r.stock_draw(cb,R::ShaderCommand::Draw,true);};
        const auto bind=[&](VkCommandBuffer cb){
            auto offsets=f.offsets;
            auto set=f.set;
            f.r.stock_bind(cb,f.pipeline,0,{&set,1},offsets);
            offsets.fill(0);set={};
        };
        f.r.begin(f.cmd,VK_SUCCESS);
        std::thread worker([&]{bind(f.cmd);});
        worker.join();
        draw(f.cmd);
        check(bool(f.resolve()),"a bind keeps its own arguments and follows the command across recording threads");
        bind(f.cmd);f.write();draw(f.cmd);
        check(!f.resolve(),"a non-UAB write between a buffered bind and draw invalidates the bind");
        for(unsigned i{};i<35;++i) bind(f.cmd);
        draw(f.cmd);
        check(bool(f.resolve()),"bounded stock queue drains through immediate observer in order");
        bind(f.cmd);f.r.reset_command(f.cmd);f.r.begin(f.cmd,VK_SUCCESS);draw(f.cmd);
        check(!f.resolve(),"a discarded recording cannot lend a bind to another recording");
        const auto other=h<VkCommandBuffer>(8); // same bind slot as handle 7
        f.r.commands(h<VkCommandPool>(9),VK_COMMAND_BUFFER_LEVEL_SECONDARY,{&other,1});
        f.r.begin(other,VK_SUCCESS);
        bind(f.cmd);bind(other);draw(other);
        check(bool(f.r.resolve(other,VK_PIPELINE_BIND_POINT_GRAPHICS,0,53,1)),"colliding secondary keeps independent binds");
        f.r.end(other,VK_SUCCESS);draw(f.cmd);
        check(bool(f.resolve()),"a colliding command cannot evict another command's pending bind");
        bind(f.cmd);f.r.executed(f.cmd,{&other,1});draw(f.cmd);
        check(!f.resolve(),"executing secondary commands loses pending graphics bindings");
    }
    {
        ImageFixture f(0,false,true);
        const auto child=h<VkCommandBuffer>(1200),other=h<VkCommandBuffer>(1201);
        const auto pool=h<VkCommandPool>(1202);
        f.r.commands(pool,VK_COMMAND_BUFFER_LEVEL_SECONDARY,std::span(&child,1));
        f.r.commands(pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&other,1));
        constexpr auto draws=192u;
        // Repeated references exceed the expanded submit budget, but occupy
        // only one small immutable recording plus the primary edges.
        const std::vector<VkCommandBuffer> repeat(1+(32u<<20)/(draws*sizeof(R::RecordedCameraCommand)),child);
        for(unsigned i{};i<180;++i) {
            f.r.begin(child,VK_SUCCESS);
            for(unsigned n{};n<draws;++n) f.r.stock_draw(child,R::ShaderCommand::Draw,true);
            f.r.end(child,VK_SUCCESS);
            f.r.begin(f.cmd,VK_SUCCESS);f.r.executed(f.cmd,repeat);f.r.end(f.cmd,VK_SUCCESS);
            f.r.begin(other,VK_SUCCESS);f.r.executed(other,std::span(&child,1));f.r.end(other,VK_SUCCESS);
            check(f.r.healthy(),"shared execution edges cannot exhaust the recording budget");
            if(!i) {
                VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                submit.commandBufferCount=1;submit.pCommandBuffers=&f.cmd;
                auto oversized=f.r.prepare_submission(h<VkQueue>(1100),2,std::span(&submit,1),{});
                check(oversized && !oversized->recordings_current && oversized->execution_order.empty(),
                    "a shared allocation cannot bypass the expanded submit limit");
            }
            if(i%3==0) f.r.reset_command(child);
            f.r.reset_command(f.cmd);
            if(i%3==1) f.r.reset_command(child);
            f.r.reset_command(other);
            if(i%3==2) f.r.reset_command(child);
        }
        check(f.r.healthy(),"last ledger owner returns both bytes and events in every reset order");
    }
    for(unsigned mode=0;mode<6;++mode) {
        ImageFixture f;
        const auto active=h<VkRenderPass>(990),creation=h<VkRenderPass>(991);
        VkAttachmentDescription a{};a.format=f.info.format;a.samples=VK_SAMPLE_COUNT_1_BIT;
        a.storeOp=VK_ATTACHMENT_STORE_OP_STORE;a.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
        VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1;sub.pColorAttachments=&ref;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.subpassCount=rp.attachmentCount=1;rp.pSubpasses=&sub;rp.pAttachments=&a;
        f.r.render_pass(creation,rp);
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass=creation;fb.attachmentCount=1;fb.pAttachments=f.views.data();fb.width=256;fb.height=128;fb.layers=1;
        f.r.framebuffer(f.framebuffer,fb);
        a.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a.initialLayout=VK_IMAGE_LAYOUT_GENERAL;
        if(mode==1) a.format=VK_FORMAT_B8G8R8A8_UNORM;
        if(mode==2) a.samples=VK_SAMPLE_COUNT_2_BIT;
        if(mode==3) ref.attachment=VK_ATTACHMENT_UNUSED;
        if(mode==4) f.r.render_pass(creation,rp);
        if(mode==5) f.r.destroy_image_view(f.views[0]);
        f.r.render_pass(active,rp);f.begin.renderPass=active;
        const auto child=h<VkCommandBuffer>(993);f.r.commands(h<VkCommandPool>(994),VK_COMMAND_BUFFER_LEVEL_SECONDARY,{&child,1});
        VkCommandBufferInheritanceInfo inherit{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};inherit.renderPass=active;inherit.framebuffer=f.framebuffer;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};bi.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;bi.pInheritanceInfo=&inherit;
        f.r.begin(child,VK_SUCCESS,&bi);f.r.end(child,VK_SUCCESS);
        f.r.begin_render_pass(f.cmd,f.begin,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);f.r.executed(f.cmd,{&child,1});
        f.r.end_render_pass(f.cmd);f.r.end(f.cmd,VK_SUCCESS);
        auto rec=f.r.recorded_camera_commands(f.cmd);check(rec && rec->executions.size()==1,"secondary observation");
        const auto& e=rec->executions.front();
        check(e.inheritance_complete==(mode==0),"different pass requires compatible live wiring and framebuffer generation");
        if(!mode) check(e.inherited_scope->render_pass==active && e.inherited_scope->attachments[0].description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD,
            "use the active load, not the creation pass clear");
        if(mode==5) check(e.inheritance_failure && std::string_view(e.inheritance_failure)=="parent-attachment-view-untracked",
            "distinguish a missing view from pass incompatibility");
    }
    // The flat-menu trace enables NV dedicated image aliasing. Equal image
    // descriptors and the cross-format alias must not be treated alike.
    for (unsigned mode = 0; mode < 14; ++mode) {
        PrivateCameraResources r;
        const char* names[]{VK_NV_DEDICATED_ALLOCATION_IMAGE_ALIASING_EXTENSION_NAME,
            VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME};
        VkPhysicalDeviceDedicatedAllocationImageAliasingFeaturesNV feature{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEDICATED_ALLOCATION_IMAGE_ALIASING_FEATURES_NV};
        feature.dedicatedAllocationImageAliasing = mode != 1;
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &feature};
        device.ppEnabledExtensionNames = names;
        device.enabledExtensionCount = mode == 2 ? 1u : 3u;
        r.configure_image_aliasing(device);
        const auto owner = h<VkImage>(921), alias = h<VkImage>(1089);
        const auto memory = h<VkDeviceMemory>(922);
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.flags = VK_IMAGE_CREATE_ALIAS_BIT; info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_B8G8R8A8_UNORM; info.extent = {64,64,1};
        info.mipLevels = info.arrayLayers = 1; info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        const uint32_t families[]{0,1};
        const uint32_t reordered[]{1,0};
        const uint32_t foreign[]{0,2};
        if(mode>=12) {
            info.sharingMode=VK_SHARING_MODE_CONCURRENT;
            info.queueFamilyIndexCount=2;
            info.pQueueFamilyIndices=families;
        }
        r.image(owner, info);
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image = owner;
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated};
        allocation.allocationSize = 32768;
        r.memory(memory, allocation);
        r.bind_image_memory(owner, memory, 0, 16384);
        if (mode == 3) info.format = VK_FORMAT_B8G8R8A8_SRGB;
        if (mode == 4) info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        if (mode == 5) info.extent.width++;
        if (mode == 8) {r.destroy_image(owner); r.image(owner, info);}
        if (mode == 9) info.extent.width /= 2;
        if (mode == 10 || mode == 11) {
            info.queueFamilyIndexCount = 2;
            info.pQueueFamilyIndices = families;
            if (mode == 11) info.sharingMode = VK_SHARING_MODE_CONCURRENT;
        }
        if(mode>=12) info.pQueueFamilyIndices=mode==12 ? reordered : foreign;
        r.image(alias, info);
        check(r.needs_alias_requirements(alias, memory) == (mode != 1 && mode != 2),
            "only query dedicated requirements when the captured extension and feature are enabled");
        r.bind_image_memory(alias, memory, mode == 6 ? 256 : 0, 16384, mode != 7);
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        const auto result = r.image_slice(alias, range);
        check(bool(result) == (!mode || mode == 9 || mode == 10 || mode == 12), "strict dedicated alias acceptance");
        if (result) {
            const auto original = r.image_slice(owner, range);
            check(original && original->image != result->image &&
                original->image_generation != result->image_generation &&
                original->allocation_generation == result->allocation_generation &&
                original->allocation == result->allocation && original->memory_offset == result->memory_offset,
                "an allocation overlap does not merge two image identities or their eye history");
        }
    }
    // GFXR frame 0: images 930/935, rendered using secondary command buffers
    // in pass 5237. The cross-format binding is known only as a memory hazard.
    for(unsigned mode{};mode<8;++mode) {
        ImageFixture f;
        auto& r=f.r;
        const char* names[]{VK_NV_DEDICATED_ALLOCATION_IMAGE_ALIASING_EXTENSION_NAME,
            VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME};
        VkPhysicalDeviceDedicatedAllocationImageAliasingFeaturesNV feature{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEDICATED_ALLOCATION_IMAGE_ALIASING_FEATURES_NV};
        feature.dedicatedAllocationImageAliasing=VK_TRUE;
        VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,&feature};
        device.enabledExtensionCount=3;device.ppEnabledExtensionNames=names;r.configure_image_aliasing(device);
        constexpr auto usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|
            VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        const uint32_t families[]{4,0,2};
        const uint32_t wrong_families[]{4,0,3};
        auto ci=f.info;
        ci.extent={1920,1080,1};ci.mipLevels=ci.arrayLayers=1;ci.flags=VK_IMAGE_CREATE_ALIAS_BIT;
        ci.sharingMode=VK_SHARING_MODE_CONCURRENT;ci.queueFamilyIndexCount=3;ci.pQueueFamilyIndices=families;
        ci.format=mode==5 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_B8G8R8A8_UNORM;
        ci.usage=usage|VK_IMAGE_USAGE_STORAGE_BIT;
        const auto original=f.images[0],alias=f.images[1];const auto allocation=h<VkDeviceMemory>(914);
        r.destroy_image(original);r.image(original,ci);
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image=original;
        VkMemoryAllocateInfo memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&dedicated};memory.allocationSize=16u<<20;
        r.memory(allocation,memory);r.bind_image_memory(original,allocation,0,12u<<20);
        if(mode==5) ci.format=VK_FORMAT_R32G32_SINT;
        else if(mode>=4) {
            ci.format=VK_FORMAT_R32_UINT;
            if(mode!=6) ci.flags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        } else {ci.format=VK_FORMAT_B8G8R8A8_SRGB;ci.usage=usage;}
        if(mode==2) ci.pQueueFamilyIndices=wrong_families;
        r.destroy_image(alias);r.image(alias,ci);r.bind_image_memory(alias,allocation,0,12u<<20,mode!=1);
        auto vi=f.vi;vi.format=ci.format;vi.image=alias;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        r.destroy_image_view(f.views[1]);r.image_view(f.views[1],vi);
        check(!r.image_slice(alias,vi.subresourceRange) && !r.image_slice(f.views[1]),
            "cross-format attachment is not a certifiable image or descriptor input");
        const VkAttachmentDescription color{0,ci.format,VK_SAMPLE_COUNT_1_BIT,VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE,VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1;sub.pColorAttachments=&ref;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=1;rp.pAttachments=&color;
        rp.subpassCount=1;rp.pSubpasses=&sub;r.destroy_render_pass(f.pass);r.render_pass(f.pass,rp);
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fb.renderPass=f.pass;
        fb.attachmentCount=1;fb.pAttachments=&f.views[1];fb.width=ci.extent.width;fb.height=ci.extent.height;fb.layers=1;
        r.destroy_framebuffer(f.framebuffer);r.framebuffer(f.framebuffer,fb);
        const auto child=h<VkCommandBuffer>(995);
        r.commands(h<VkCommandPool>(992),VK_COMMAND_BUFFER_LEVEL_SECONDARY,{&child,1});
        VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        inheritance.renderPass=f.pass;inheritance.framebuffer=f.framebuffer;
        VkCommandBufferBeginInfo child_begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        child_begin.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;child_begin.pInheritanceInfo=&inheritance;
        r.begin(child,VK_SUCCESS,&child_begin);r.end(child,VK_SUCCESS);
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};barrier.image=alias;
        barrier.subresourceRange=vi.subresourceRange;barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        barrier.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;barrier.newLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        barrier.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        if(mode>=4) {
            barrier.oldLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;barrier.newLayout=VK_IMAGE_LAYOUT_GENERAL;
            barrier.srcAccessMask=VK_ACCESS_SHADER_READ_BIT;barrier.dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
            if(mode==7) barrier.dstQueueFamilyIndex=2;
        }
        r.pipeline_barrier(f.cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,0,{},{},{&barrier,1});
        f.begin.renderArea={{0,0},{fb.width,fb.height}};
        r.begin_render_pass(f.cmd,f.begin,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
        r.executed(f.cmd,{&child,1});r.end_render_pass(f.cmd);
        r.end(f.cmd,VK_SUCCESS);
        const auto rec=r.recorded_camera_commands(f.cmd);
        const bool captured=mode==0 || mode==3 || mode==4 || mode==5 || mode==7;
        check(rec && rec->executions.size()==1 && rec->executions.front().inheritance_complete==captured &&
            rec->barriers.size()==1 && rec->barriers.front().declarations_complete==(captured && mode!=7),
            "driver-observed alias preserves the actual parent access; unverifiable aliases still fail closed");
        if(captured) {
            const auto& scope=*rec->executions.front().inherited_scope;
            check(scope.has_opaque_alias && scope.attachments.front().image.storage_format==VK_FORMAT_UNDEFINED &&
                scope.attachments.front().image.allocation==allocation && scope.attachments.front().image.image==alias,
                "opaque attachment keeps alias identity and overlapping allocation, not linear content");
        }
        if(mode==3) {r.destroy_image(original);r.image(original,ci);}
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&f.cmd;
        const auto queued=r.prepare_submission(h<VkQueue>(996),0,{&submit,1},{});
        check(queued && queued->recordings_current==(mode==0 || mode==4 || mode==5 || mode==7),
            "only a current owner and generation may survive the real submit recorder");
    }
    for(unsigned n=1;n<=5;++n) {
        ImageFixture f(n);
        const auto child=h<VkCommandBuffer>(991);
        f.r.commands(h<VkCommandPool>(992),VK_COMMAND_BUFFER_LEVEL_SECONDARY,{&child,1});
        VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        inheritance.renderPass=f.pass;inheritance.framebuffer=f.framebuffer;
        inheritance.occlusionQueryEnable=VK_TRUE;inheritance.queryFlags=VK_QUERY_CONTROL_PRECISE_BIT;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;begin.pInheritanceInfo=&inheritance;
        f.r.begin(child,VK_SUCCESS,&begin);f.r.end(child,VK_SUCCESS);
        f.r.begin_render_pass(f.cmd,f.begin,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
        f.r.executed(f.cmd,{&child,1});f.r.end_render_pass(f.cmd);f.r.end(f.cmd,VK_SUCCESS);
        const auto rec=f.r.recorded_camera_commands(f.cmd);
        check(rec && rec->executions.size()==1 && rec->executions[0].inheritance_complete==(n==1),
            "only a matching live dedicated allocation at offset zero resolves the parent attachments");
        if(n==1) check(rec->executions[0].inherited_scope->attachments[0].image.allocation==h<VkDeviceMemory>(989),
            "inherited attachment retains the dedicated allocation identity");
    }
    for(unsigned scenario{};scenario<8;++scenario) {
        ImageFixture f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,1,VK_REMAINING_MIP_LEVELS,1,VK_REMAINING_ARRAY_LAYERS};
        VkClearValue clear{};clear.color.float32[0]=0.25f;
        const auto source=h<VkBuffer>(1250);const auto allocation=h<VkDeviceMemory>(1251);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=8192;bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};mi.allocationSize=16384;
        f.r.buffer(source,bi);f.r.memory(allocation,mi);f.r.bind_memory(source,allocation,2048);
        VkBufferImageCopy region{};region.bufferOffset=128;region.bufferRowLength=8;region.bufferImageHeight=8;
        region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,1,1,1};region.imageOffset={3,5,0};region.imageExtent={4,4,1};
        if(scenario==2) f.r.destroy_image(f.images[0]);
        if(scenario==3) range.baseMipLevel=4;
        if(scenario==4) f.r.begin_render_pass(f.cmd,f.begin);
        if(scenario==5) f.r.free_memory(allocation);
        if(scenario==6) {
            f.info.format=VK_FORMAT_D32_SFLOAT;f.info.usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            f.r.image(f.images[0],f.info);f.r.bind_image_memory(f.images[0],f.memory,0,1024*1024);
            range.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;clear.depthStencil={0.5f,0};
        }
        if(scenario==1 || scenario==5) f.r.buffer_to_image(f.cmd,source,f.images[0],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,std::span(&region,1));
        else f.r.clear_image(f.cmd,f.images[0],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,clear,scenario==6,
            scenario==7 ? std::span<const VkImageSubresourceRange>{} : std::span(&range,1));
        if(scenario==4) f.r.end_render_pass(f.cmd);
        f.r.end(f.cmd,VK_SUCCESS);
        const auto recording=f.r.recorded_camera_commands(f.cmd);
        if(scenario==7) {check(!recording,"unbounded or invalid mutation metadata fails observation closed");continue;}
        check(recording && recording->image_mutations.size()==1,"explicit image mutation recorded independently of shader draws");
        const auto& event=recording->image_mutations[0];
        check(event.resources_complete==(scenario<2 || scenario==6),"unknown resource, allocation, subresource and in-pass transfer rejected");
        if(event.resources_complete) {
            check(event.images.size()==1 && event.images[0].image==f.images[0] && event.images[0].subresource.levelCount==1 &&
                event.images[0].subresource.layerCount==1,"normalized image slice retains exact generation and mip/layer");
            if(scenario==1) check(event.source && event.source->memory_offset==2048 && event.regions[0].bufferOffset==128 &&
                event.regions[0].bufferRowLength==8 && event.regions[0].imageOffset.y==5,"upload addressing retained without invented byte-to-pixel provenance");
            else check(scenario==6 ? event.clear.depthStencil.depth==0.5f : event.clear.color.float32[0]==0.25f,"literal clear value preserved");
        }
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&f.cmd;
        auto snapshot=f.r.prepare_submission(h<VkQueue>(1252),0,std::span(&si,1),{});
        check(snapshot && snapshot->recordings_current,"mutation joins original submission");
        const auto position=scenario==4?1u:0u;
        check(snapshot->execution_order[position].kind==R::Submission::Execution::Kind::ImageMutation &&
            snapshot->execution_order[position].event==event.order,"mutation keeps ordered execution identity");
        clear={};region={};f.r.reset_command(f.cmd);
        check(recording->image_mutations[0].images.size()==1,"retained metadata survives caller edits and command reset");
    }
    for(unsigned scenario{};scenario<3;++scenario) {
        ImageFixture f;const auto child=h<VkCommandBuffer>(1260);
        VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT,0,{}};
        VkClearRect rectangle{{{3,4},{5,6}},0,1};
        f.r.begin_render_pass(f.cmd,f.begin);
        if(scenario) {
            f.r.commands(h<VkCommandPool>(1261),VK_COMMAND_BUFFER_LEVEL_SECONDARY,std::span(&child,1));
            VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};inheritance.renderPass=f.pass;
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};bi.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
            bi.pInheritanceInfo=&inheritance;f.r.begin(child,VK_SUCCESS,&bi);
        }
        f.r.clear_attachments(scenario?child:f.cmd,std::span(&attachment,1),std::span(&rectangle,1));
        if(scenario) {
            f.r.end(child,VK_SUCCESS);f.r.executed(f.cmd,std::span(&child,1));
            if(scenario==2) f.r.reset_command(child);
        }
        f.r.end_render_pass(f.cmd);f.r.end(f.cmd,VK_SUCCESS);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&f.cmd;
        const auto snapshot=f.r.prepare_submission(h<VkQueue>(1252),0,std::span(&si,1),{});
        check(snapshot && snapshot->recordings_current==(scenario!=2),"attachment mutation requires current inherited recording");
        if(scenario==2) continue;
        const auto& execution=snapshot->execution_order[1];
        const auto& mutation=execution.recording->image_mutations[execution.index];
        check(execution.kind==R::Submission::Execution::Kind::ImageMutation && mutation.rectangles[0].rect.offset.x==3 &&
            mutation.rectangles[0].rect.extent.height==6,"partial attachment rectangle and submitted event preserved");
        check(scenario ? (!mutation.render_scope && execution.inherited_scope && execution.inherited_scope->framebuffer==f.framebuffer) :
            (mutation.render_scope && !execution.inherited_scope),"secondary clear resolves against actual primary framebuffer, never guessed while recording");
    }
    for (unsigned scenario{}; scenario < 11; ++scenario) {
        ImageFixture f;
        const auto swapchain = h<VkSwapchainKHR>(1200); const auto image = h<VkImage>(1201); const auto view = h<VkImageView>(1202);
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        info.imageExtent = {1920, 1080}; info.imageFormat = VK_FORMAT_B8G8R8A8_UNORM; info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        const VkBaseInStructure unknown{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,nullptr};
        const VkBaseInStructure monitor{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT,
            scenario == 10 ? &unknown : nullptr};
        const VkBaseInStructure fullscreen{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
            scenario == 9 ? &unknown : &monitor};
        if (scenario == 1) info.pNext = &f.info;
        if (scenario >= 8) info.pNext = &fullscreen;
        f.r.swapchain(swapchain, info);
        f.r.swapchain_images(swapchain, std::span(&image, 1), scenario == 2 ? VK_INCOMPLETE : VK_SUCCESS);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = info.imageFormat; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        f.r.image_view(view, vi);
        const auto initial = f.r.image_slice(view);
        if (scenario == 3) f.r.destroy_swapchain(swapchain);
        if (scenario == 4) {f.r.destroy_swapchain(swapchain);f.r.swapchain(swapchain, info);f.r.swapchain_images(swapchain, std::span(&image, 1), VK_SUCCESS);}
        if (scenario == 5) {const auto other = h<VkImage>(1203);f.r.swapchain_images(swapchain, std::span(&other, 1), VK_SUCCESS);}
        if (scenario == 6) f.r.swapchain_images(swapchain, std::span(&image, 1), VK_SUCCESS);
        if (scenario == 7) f.r.destroy_swapchain({});
        const auto slice = f.r.image_slice(view);
        check(slice.has_value() == (scenario == 0 || (scenario >= 6 && scenario <= 8)),
            "WSI inventory accepts the fullscreen-only chain but not unknown metadata or stale images");
        if (slice) {
            check(slice->swapchain == swapchain && slice->swapchain_generation && !slice->allocation && !slice->allocation_generation &&
                slice->extent.width == 1920 && slice->extent.height == 1080 && slice->image_generation == initial->image_generation,
                "WSI metadata has no fabricated memory handle/acquire ticket and stable repeated enumeration");
            check(!!f.r.image_slice(f.views[0]), "null swapchain destruction cannot retire unrelated regular images");
        }
        if (scenario >= 8) {
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.image = image;
            barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,VK_REMAINING_MIP_LEVELS,0,VK_REMAINING_ARRAY_LAYERS};
            f.r.pipeline_barrier(f.cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                0, {}, {}, std::span(&barrier,1));
            f.r.end(f.cmd,VK_SUCCESS);
            const auto recording=f.r.recorded_camera_commands(f.cmd);
            check(recording && recording->barriers.size()==1 &&
                recording->barriers[0].declarations_complete==(scenario==8),
                "fullscreen inventory resolves the exact present transition, not unknown WSI chains");
        }
    }
    {
        ImageFixture f;
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcQueueFamilyIndex = 2; barrier.dstQueueFamilyIndex = 3;
        barrier.image = f.images[0]; barrier.subresourceRange = f.vi.subresourceRange;
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; memory.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        f.r.pipeline_barrier(f.cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_DEPENDENCY_BY_REGION_BIT, std::span(&memory, 1), {}, std::span(&barrier, 1));
        VkClearValue clear{}; clear.color.float32[2] = 0.75f;
        f.begin.clearValueCount = 1; f.begin.pClearValues = &clear;
        f.r.begin_render_pass(f.cmd, f.begin); f.draw(); f.r.next_subpass(f.cmd); f.draw(); f.r.end_render_pass(f.cmd);
        VkImageCopy copy{}; copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, 1};
        copy.srcOffset = {4, 5, 0}; copy.dstOffset = {7, 8, 0}; copy.extent = {32, 16, 1};
        f.r.copy_image(f.cmd, f.images[0], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, f.images[1],
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, std::span(&copy, 1));
        VkImageBlit blit{}; blit.srcSubresource = blit.dstSubresource = copy.srcSubresource;
        blit.srcOffsets[0] = {200, 100, 0}; blit.srcOffsets[1] = {8, 4, 1}; blit.dstOffsets[1] = {100, 50, 1};
        f.r.blit_image(f.cmd, f.images[1], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, f.images[2],
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, std::span(&blit, 1), VK_FILTER_LINEAR);
        f.r.end(f.cmd, VK_SUCCESS);
        const auto recorded = f.r.recorded_camera_commands(f.cmd);
        check(recorded && recorded->barriers.size() == 1 && recorded->render_passes.size() == 3 && recorded->transfers.size() == 2,
            "barriers, empty-work boundaries and copies retained separately from draws");
        const auto& b = recorded->barriers[0];
        check(b.declarations_complete && !b.inside_render_pass && b.images[0].resource->subresource.levelCount == 1 &&
            b.images[0].declaration.dstQueueFamilyIndex == 3 && b.source_stages == VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT &&
            b.destination_stages == VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT && b.flags == VK_DEPENDENCY_BY_REGION_BIT,
            "literal access, stage, subresource, layout and ownership scopes retained; not implied synchronization");
        check(b.order < recorded->render_passes[0].order && recorded->render_passes[0].order < recorded->calls[0].order &&
            recorded->calls[0].order < recorded->render_passes[1].order && recorded->calls[1].order < recorded->render_passes[2].order &&
            recorded->render_passes[2].order < recorded->transfers[0].order, "one total recording order across command kinds");
        clear.color.float32[2] = 0; barrier.dstAccessMask = 0; copy.extent.width = 512;
        check(recorded->render_passes[0].clear_values[0].color.float32[2] == 0.75f &&
            b.images[0].declaration.dstAccessMask == VK_ACCESS_SHADER_READ_BIT && recorded->transfers[0].copies[0].extent.width == 32,
            "no borrowed stack pointers or promotion of partial copies to full-image coverage");
        check(recorded->transfers[1].blits[0].srcOffsets[0].x == 200 && recorded->transfers[1].filter == VK_FILTER_LINEAR &&
            recorded->transfers[1].resources[0].second.image == f.images[2], "flipped blit axes, filter and exact images retained");
        f.r.reset_command(f.cmd); check(f.r.healthy() && !f.r.recorded_camera_commands(f.cmd), "reset retires all event kinds without count underflow");
    }
    for (unsigned scenario{}; scenario < 7; ++scenario) {
        ImageFixture f(0,true); VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.image = f.images[0]; b.subresourceRange = f.vi.subresourceRange;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (scenario == 1) b.pNext = &f.info;
        if (scenario == 2) b.subresourceRange.levelCount = 3;
        if (scenario == 3) f.r.destroy_image(f.images[0]);
        if (scenario == 4) f.r.free_memory(f.memory);
        if (scenario == 5) b.subresourceRange.baseArrayLayer = 2;
        if (scenario == 6) f.r.begin_render_pass(f.cmd, f.begin);
        f.r.pipeline_barrier(f.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, {}, {}, std::span(&b, 1));
        if (scenario == 6) f.r.end_render_pass(f.cmd);
        f.r.end(f.cmd, VK_SUCCESS);
        const auto recorded = f.r.recorded_camera_commands(f.cmd);
        check(recorded && recorded->barriers.size() == 1, "unsupported barrier still leaves explicit incomplete event");
        const auto& barrier = recorded->barriers[0];
        check(barrier.declarations_complete == (scenario == 0 || scenario == 6) && !barrier.images[0].declaration.pNext,
            "incomplete image history, ranges and extension chains never fabricate a complete barrier");
        check(barrier.images[0].declaration.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED && barrier.inside_render_pass == (scenario == 6),
            "discard and render-pass-local scope cannot turn into an external full-image dependency");
        const auto& rejection=barrier.rejection;
        check(bool(rejection.reason)==!barrier.declarations_complete,"barrier detail does not change completeness");
        if(scenario==1 || scenario==3) check(rejection.kind==PrivateCameraResources::BarrierCommand::Rejection::Kind::Image &&
            !rejection.index && std::string_view(rejection.reason)==(scenario==1 ? "image-header" : "untracked-image"),
            "first incomplete barrier distinguishes unsupported declarations from unobserved resources");
    }
    {
        Fixture f; VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.buffer = f.buffer; b.offset = 768; b.size = VK_WHOLE_SIZE;
        f.r.pipeline_barrier(f.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, {}, std::span(&b, 1), {});
        f.r.end(f.cmd, VK_SUCCESS); auto recorded = f.r.recorded_camera_commands(f.cmd);
        check(recorded && recorded->barriers[0].buffers[0].resource->memory_offset == 4096 + 768 &&
            recorded->barriers[0].buffers[0].resource->size == 16384 - 768, "barrier covers exact buffer allocation slice, not whole allocation");
    }
    for (unsigned scenario{}; scenario < 8; ++scenario) {
        ImageFixture f; f.r.begin_render_pass(f.cmd, f.begin); f.draw(); f.r.end_render_pass(f.cmd); f.r.end(f.cmd, VK_SUCCESS);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO}; info.commandBufferCount = 1; info.pCommandBuffers = &f.cmd;
        const auto queue = h<VkQueue>(1100); VkSemaphore wait = h<VkSemaphore>(1101), signal = h<VkSemaphore>(1102);
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        info.waitSemaphoreCount = info.signalSemaphoreCount = 1; info.pWaitSemaphores = &wait;
        info.pWaitDstStageMask = &stage; info.pSignalSemaphores = &signal;
        if (scenario == 1) f.r.reset_command(f.cmd);
        if (scenario == 2) info.pNext = &f.info;
        if (scenario == 3) info.pWaitDstStageMask = nullptr;
        if (scenario == 4) f.r.free_commands(std::span(&f.cmd, 1));
        if (scenario == 5) {f.r.begin(f.cmd, VK_SUCCESS);f.r.end(f.cmd, VK_ERROR_UNKNOWN);}
        auto prepared = f.r.prepare_submission(queue, 2, std::span(&info, 1), h<VkFence>(1103));
        check(prepared && !f.r.last_submission(), "preparation does not publish an unsubmitted frame");
        check(prepared->recordings_current == (scenario == 0 || scenario >= 6), "submit accepts only current complete command generations");
        stage = 0; wait = nullptr;
        f.r.complete_submission(std::move(prepared), scenario == 6 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS);
        const auto submitted = f.r.last_submission();
        check(submitted && submitted->recordings_current == (scenario == 0 || scenario == 7), "failed submit cannot reuse earlier successful evidence");
        if (scenario == 0 || scenario == 7) {
            check(submitted->batches[0].wait_stages[0] == VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT &&
                submitted->batches[0].waits[0] == h<VkSemaphore>(1101) && submitted->queue == queue && submitted->family == 2,
                "submitted waits, stages and queue copied before original call");
            f.r.reset_command(f.cmd);
            check(submitted->batches[0].commands[0].recording->calls.size() == 1, "submitted immutable history survives valid post-completion reset");
            auto next = f.r.prepare_submission(queue, 2, std::span(&info, 1), {});
            check(next && !next->recordings_current && !f.r.last_submission(), "old command bytes never authorize a new submit");
        }
    }
}
void image_tests(const char* shader_path) {
    command_tests();
    for (unsigned scenario{};scenario<5;++scenario) {
        ImageFixture f;const auto child=h<VkCommandBuffer>(1200),other=h<VkCommandBuffer>(1201);
        f.r.commands(h<VkCommandPool>(1202),VK_COMMAND_BUFFER_LEVEL_SECONDARY,std::span(&child,1));
        f.r.commands(h<VkCommandPool>(1202),VK_COMMAND_BUFFER_LEVEL_PRIMARY,std::span(&other,1));
        VkCommandBufferInheritanceInfo inherited{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        inherited.renderPass=f.pass;inherited.subpass=0;
        VkCommandBufferInheritanceConditionalRenderingInfoEXT conditional{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_CONDITIONAL_RENDERING_INFO_EXT};
        conditional.conditionalRenderingEnable=VK_TRUE;
        if(scenario==4) inherited.pNext=&conditional;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};bi.pInheritanceInfo=&inherited;
        bi.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT|VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        f.r.begin(child,VK_SUCCESS,&bi);
        if(scenario==3) f.r.conditional_rendering(child);
        f.r.stock_draw(child,PrivateCameraResources::ShaderCommand::Draw,true);
        f.r.stock_draw(child,PrivateCameraResources::ShaderCommand::Draw,true);f.r.end(child,VK_SUCCESS);
        f.r.begin_render_pass(f.cmd,f.begin);
        const std::array repeated{child,child};f.r.executed(f.cmd,repeated);
        f.r.end_render_pass(f.cmd);f.r.end(f.cmd,VK_SUCCESS);
        f.r.begin(other,VK_SUCCESS);
        VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        f.r.pipeline_barrier(other,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,std::span(&b,1),{},{});
        f.r.end(other,VK_SUCCESS);
        if (scenario==1) f.r.reset_command(child);
        std::array<VkSubmitInfo,2> submits{{{VK_STRUCTURE_TYPE_SUBMIT_INFO},{VK_STRUCTURE_TYPE_SUBMIT_INFO}}};
        submits[0].commandBufferCount=submits[1].commandBufferCount=1;submits[0].pCommandBuffers=&f.cmd;submits[1].pCommandBuffers=&other;
        auto s=f.r.prepare_submission(h<VkQueue>(1100),2,submits,{});
        check(s && s->recordings_current==(scenario==0 || scenario==2),
            "flatten only current, unpredicated original root/secondary versions");
        f.r.complete_submission(std::move(s),scenario==2?VK_ERROR_DEVICE_LOST:VK_SUCCESS);
        const auto submitted=f.r.last_submission();
        if (scenario) {check(submitted && submitted->execution_order.empty(),"stale or failed submission cannot publish executed-camera order");continue;}
        const auto& order=submitted->execution_order;
        check(order.size()==7,"begin, two repeated two-draw secondaries, end, second submit barrier");
        for (size_t i{};i<order.size();++i) check(order[i].ordinal==i+1,"one bounded monotonic execution ordinal across original submit batches");
        check(order[1].command==child && order[3].command==child && order[1].event==order[3].event &&
            order[1].recording==order[3].recording && order[1].ordinal!=order[3].ordinal,
            "repeated secondary invocation is distinct even with identical local event and recording");
        check(order[1].inherited_scope && order[1].inherited_scope->framebuffer==f.framebuffer &&
            order[6].batch==1 && order[6].command==other && order[6].kind==PrivateCameraResources::Submission::Execution::Kind::Barrier,
            "actual primary render scope and cross-batch position accompany immutable event");
        const auto parent=f.r.recorded_camera_commands(f.cmd),child_record=f.r.recorded_camera_commands(child);
        check(parent && parent->executions.size()==2 && child_record && child_record->calls.size()==2,
            "frozen primary and secondary remain readable");
        auto again=f.r.prepare_submission(h<VkQueue>(1100),2,submits,{});
        check(again && again->recordings_current && again->batches[0].commands[0].recording==
            submitted->batches[0].commands[0].recording,"repeated submit shares the same immutable generation");
        f.r.complete_submission(std::move(again),VK_SUCCESS);
        f.r.reset_command(child);check(order[1].recording->calls.size()==2,"submitted event retains immutable bytes after later reset");
        check(!f.r.recorded_camera_commands(f.cmd),"a retained child cannot authorize the reset generation");
    }
    {
        ImageFixture f;
        f.r.begin_render_pass(f.cmd,f.begin);f.draw();f.r.end(f.cmd,VK_SUCCESS);
        check(!f.r.recorded_camera_commands(f.cmd),"unfinished render pass cannot be executable evidence");
    }
    {
        ImageFixture f;const VkCommandBuffer child=h<VkCommandBuffer>(1002);
        f.r.commands(h<VkCommandPool>(1003),VK_COMMAND_BUFFER_LEVEL_SECONDARY,std::span(&child,1));
        f.r.begin(child,VK_SUCCESS);f.r.end(child,VK_SUCCESS);
        f.begin.pNext=&f.vi;f.r.begin_render_pass(f.cmd,f.begin);
        f.r.executed(f.cmd,std::span(&child,1));f.r.end_render_pass(f.cmd);f.r.end(f.cmd,VK_SUCCESS);
        const auto recording=f.r.recorded_camera_commands(f.cmd);
        check(recording && !recording->executions[0].inheritance_complete,
            "unknown render-pass scope is never treated as outside-render-pass execution");
    }
    for(unsigned scenario{};scenario<6;++scenario) {
        ImageFixture f; const VkCommandBuffer secondary=h<VkCommandBuffer>(1000);
        f.r.commands(h<VkCommandPool>(1001),VK_COMMAND_BUFFER_LEVEL_SECONDARY,std::span(&secondary,1));
        VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        inheritance.renderPass=f.pass;inheritance.subpass=scenario==2?1:0;
        inheritance.framebuffer=scenario==1?VK_NULL_HANDLE:f.framebuffer;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;bi.pInheritanceInfo=&inheritance;
        f.r.begin(secondary,VK_SUCCESS,&bi);
        f.r.shader_command(secondary,PrivateCameraResources::ShaderCommand::Draw,true,true); f.r.end(secondary,VK_SUCCESS);
        const auto child=f.r.recorded_camera_commands(secondary);
        check(child && !child->calls[0].render_scope,"secondary cannot invent primary render area during recording");
        if(scenario==3) f.r.reset_command(secondary);
        if(scenario==4) f.r.destroy_render_pass(f.pass);
        if(scenario==5) {f.r.begin(secondary,VK_SUCCESS,&bi);f.r.reset_command(secondary);}
        f.r.begin_render_pass(f.cmd,f.begin);f.draw();f.r.executed(f.cmd,std::span(&secondary,1));f.draw();
        f.r.end_render_pass(f.cmd);f.r.end(f.cmd,VK_SUCCESS);
        const auto parent=f.r.recorded_camera_commands(f.cmd);
        if(scenario==3 || scenario==5) {
            check(!parent,"a reset secondary invalidates executable parent evidence"); continue;
        }
        check(parent && parent->executions.size()==1,"actual secondary invocation recorded");
        const auto& event=parent->executions[0];
        check(event.inheritance_complete==(scenario<2),"match generations/subpass and actual primary inheritance; reject reset/ABA");
        check(parent->calls[0].order<event.order && event.order<parent->calls[1].order,"interleaved draws and secondary execution preserve order");
        if(scenario<2) {
            check(event.recording_generation==child->generation && event.inherited_scope &&
                event.inherited_scope->framebuffer==f.framebuffer && event.inherited_scope->area.extent.width==256,
                "secondary resolves to the actual primary attachment, not an arbitrary same-sized texture");
            f.r.reset_command(secondary);
            check(!f.r.recorded_camera_commands(secondary) && !f.r.recorded_camera_commands(f.cmd) && event.recording->calls.size()==1,
                "retained immutable execution is historical only; reset child and its parent cannot authorize a submission");
        }
    }
    {
        ImageFixture f;
        const auto image=f.r.image_slice(f.views[1]);
        check(image && image->extent.width==256 && image->extent.height==128 && image->subresource.levelCount==1 &&
            image->subresource.baseArrayLayer==1 && image->memory_offset==1024*1024,"exact view subresource and allocation extent");
        f.r.begin_render_pass(f.cmd,f.begin); f.draw(); f.r.next_subpass(f.cmd); f.draw();
        f.r.end_render_pass(f.cmd); f.draw(); f.r.end(f.cmd,VK_SUCCESS);
        const auto recorded=f.r.recorded_camera_commands(f.cmd); check(recorded && recorded->calls.size()==3,"image scope recording");
        const auto a=recorded->calls[0].render_scope, b=recorded->calls[1].render_scope;
        check(a && a->subpass==0 && a->attachments.size()==1 && a->attachments[0].image.image==f.images[0] &&
            a->attachments[0].description.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD,"draw linked to actual attachment LOAD, not screen-size guess");
        check(b && b->subpass==1 && b->attachments.size()==2 && b->dependencies.size()==1 &&
            !recorded->calls[2].render_scope,"subpass input/output dependencies retained and scope ends");
        f.r.begin(f.cmd,VK_SUCCESS);f.draw();f.r.end(f.cmd,VK_SUCCESS);
        check(!f.r.recorded_camera_commands(f.cmd)->calls[0].render_scope && a->attachments.size()==1,
            "new recording cannot inherit old attachment; old immutable evidence survives");
    }
    for(unsigned scenario{};scenario<7;++scenario) {
        ImageFixture f;
        switch(scenario) {
        case 0:f.r.destroy_image(f.images[0]);f.r.image(f.images[0],f.info);break;
        case 1:f.vi.image=f.images[0];f.r.image_view(f.views[0],f.vi);break;
        case 2:f.r.free_memory(f.memory);break;
        case 3:f.r.destroy_render_pass(f.pass);break;
        case 4:f.begin.renderArea.extent.width=257;break;
        case 5:f.r.destroy_framebuffer(f.framebuffer);break;
        case 6:f.begin.pNext=&f.vi;break;
        }
        f.r.begin_render_pass(f.cmd,f.begin);f.draw();f.r.end_render_pass(f.cmd);f.r.end(f.cmd,VK_SUCCESS);
        const auto recorded=f.r.recorded_camera_commands(f.cmd);
        check(recorded && !recorded->calls[0].render_scope,"stale/missing/unsupported attachment history never manufactures an output");
    }
    for(unsigned variant{};variant<10;++variant) {
        ImageFixture f(0,true);
        auto info=f.info;
        info.imageType=VK_IMAGE_TYPE_3D;info.flags=VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        info.format=variant==1 ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8_UNORM;
        info.extent=variant==1 ? VkExtent3D{128,128,32} : VkExtent3D{32,32,16};
        info.arrayLayers=1;info.mipLevels=variant==1 ? 8 : 1;
        info.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        if(variant==2) info.flags|=VK_IMAGE_CREATE_SPARSE_BINDING_BIT;
        if(variant==3) info.usage|=VK_IMAGE_USAGE_STORAGE_BIT;
        if(variant==4) info.pNext=&f.vi;
        if(variant==6) info.flags=VK_IMAGE_CREATE_ALIAS_BIT;
        if(variant>=7) {
            info.format=variant==8 ? VK_FORMAT_R16_SFLOAT : VK_FORMAT_B10G11R11_UFLOAT_PACK32;
            info.usage|=VK_IMAGE_USAGE_STORAGE_BIT;
            info.extent={120,135,64};
            if(variant>=8) info.flags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        }
        const auto image=h<VkImage>(948);
        const auto view=h<VkImageView>(949);
        f.r.image(image,info);f.r.bind_image_memory(image,f.memory,4*1024*1024,4*1024*1024);
        auto vi=f.vi;vi.image=image;vi.format=info.format;
        vi.viewType=variant==5 ? VK_IMAGE_VIEW_TYPE_2D : VK_IMAGE_VIEW_TYPE_3D;
        if(variant==9) vi.format=VK_FORMAT_R32_UINT;
        vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,info.mipLevels,0,1};
        f.r.image_view(view,vi);
        const auto slice=f.r.image_slice(view);
        check(bool(slice)==(variant<2 || variant==7 || variant==8),
            "sampled and storage volumes require ordinary same-format tracked 3D views");
        if(slice) check(slice->dimension==VK_IMAGE_TYPE_3D && slice->extent.depth==info.extent.depth &&
            slice->subresource.levelCount==info.mipLevels && slice->allocation==f.memory,
            "3D noise retains actual extent, subresources and allocation");
        if(variant==0) {
            const auto inventory=f.r.image_rejection_inventory(image,view,slice->image_generation,slice->view_generation);
            check(inventory.find("image_flags=0x20")!=std::string::npos && inventory.find("extent=32x32x16")!=std::string::npos &&
                inventory.find("view_chain=none")!=std::string::npos,"read the exact retail B5 image and view shape");
            check(f.r.image_rejection_inventory(image,view,slice->image_generation,slice->view_generation+1)==" view_inventory=retired",
                "diagnostic does not follow a recycled view handle");
        }
    }
    for(unsigned variant{};variant<4;++variant) {
        ImageFixture f;
        const auto layout=h<VkDescriptorSetLayout>(930);
        const auto set=h<VkDescriptorSet>(933);
        const auto pool=h<VkDescriptorPool>(932);
        const auto sampler=h<VkSampler>(937);
        const VkDescriptorSetLayoutBinding binding{7,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        const VkDescriptorBindingFlags flags=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
        const VkDescriptorSetLayoutBindingFlagsCreateInfo fl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,nullptr,1,&flags};
        const VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,&fl,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,1,&binding};
        f.r.layout(layout,li);
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;f.r.pool(pool,pi);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=pool;
        ai.descriptorSetCount=1;ai.pSetLayouts=&layout;f.r.allocated(ai,{&set,1});
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};f.r.sampler(sampler,si);
        VkDescriptorImageInfo info{sampler,f.views[0],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};write.dstSet=set;
        write.dstBinding=7;write.descriptorCount=1;write.descriptorType=binding.descriptorType;write.pImageInfo=&info;
        f.r.updated({&write,1},{});
        auto guard=f.r.lock();
        check(f.r.redundant_descriptor_write(guard,write) && f.r.redundant_descriptor_write(guard,write),
            "a tracked identical image rewrite uses the current cached view");
        if(variant==0) f.r.free_memory(f.memory);
        if(variant==1) {f.r.destroy_sampler(sampler);f.r.sampler(sampler,si);}
        if(variant==2) {f.vi.image=f.images[0];f.r.destroy_image_view(f.views[0]);f.r.image_view(f.views[0],f.vi);}
        if(variant==3) info.imageLayout=VK_IMAGE_LAYOUT_GENERAL;
        check(!f.r.redundant_descriptor_write(guard,write),"cached view never grants a stale or changed rewrite");
    }
    const auto words=shader_words(shader_path);
    for(unsigned scenario{};scenario<7;++scenario) {
        ImageFixture f(0,true);
        const VkDescriptorSetLayout layout=h<VkDescriptorSetLayout>(930);
        const VkPipelineLayout pl=h<VkPipelineLayout>(931);const VkDescriptorPool pool=h<VkDescriptorPool>(932);
        const VkDescriptorSet set=h<VkDescriptorSet>(933),copied=h<VkDescriptorSet>(934);
        const VkShaderModule shader=h<VkShaderModule>(935);const VkPipeline pipeline=h<VkPipeline>(936);
        const std::array<VkDescriptorSetLayoutBinding,2> bindings{{
            {7,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},
            {11,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}}};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};li.bindingCount=2;li.pBindings=bindings.data();f.r.layout(layout,li);
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};pli.setLayoutCount=1;pli.pSetLayouts=&layout;f.r.pipeline_layout(pl,pli);
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};f.r.pool(pool,pi);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&layout;
        f.r.allocated(ai,std::span(&set,1));f.r.allocated(ai,std::span(&copied,1));
        std::array<VkDescriptorImageInfo,3> infos{{{h<VkSampler>(1),f.views[0],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {h<VkSampler>(1),f.views[1],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},{VK_NULL_HANDLE,f.views[3],VK_IMAGE_LAYOUT_GENERAL}}};
        std::array<VkWriteDescriptorSet,2> writes{};
        for(size_t n{};n<2;++n) {writes[n]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};writes[n].dstSet=set;
            writes[n].dstBinding=bindings[n].binding;writes[n].descriptorCount=bindings[n].descriptorCount;
            writes[n].descriptorType=bindings[n].descriptorType;writes[n].pImageInfo=&infos[n?2:0];}
        if(scenario==6) writes[0].descriptorCount=1;
        f.r.updated(writes,{});
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};sm.codeSize=words.size()*4;sm.pCode=words.data();f.r.shader(shader,sm);
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;stage.module=shader;stage.pName="main";
        f.r.pipeline(pipeline,pl,VK_PIPELINE_BIND_POINT_COMPUTE,std::span(&stage,1),true);
        auto bound_set=set;
        if(scenario==1) {
            std::array<VkCopyDescriptorSet,2> copies{};
            for(size_t n{};n<2;++n) {copies[n]={VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};copies[n].srcSet=set;copies[n].dstSet=copied;
                copies[n].srcBinding=copies[n].dstBinding=bindings[n].binding;copies[n].descriptorCount=bindings[n].descriptorCount;}
            f.r.updated({},copies);bound_set=copied;
        }
        f.r.bind(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,std::span(&bound_set,1),{});
        f.r.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
        if(scenario==2) {f.r.destroy_image(f.images[1]);f.r.image(f.images[1],f.info);}
        if(scenario==3) {f.vi.image=f.images[1];f.r.image_view(f.views[1],f.vi);}
        if(scenario==4) f.r.free_memory(f.memory);
        if(scenario==5) f.r.updated(writes,{}); // binding generation no longer current
        f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);
        f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);f.r.end(f.cmd,VK_SUCCESS);
        const auto recorded=f.r.recorded_camera_commands(f.cmd);check(!!recorded,"image shader recording");
        const auto& call=recorded->calls[0];
        check(call.image_bindings_complete==(scenario<2),"exact image descriptor versions, including copies and ABA rejection");
        if(scenario>=2) {
            constexpr std::array expected{"image-parent-generation","image-view-generation","image-slice-unproven",
                "image-set-generation","image-descriptor-unwritten"};
            const auto& rejection=call.image_rejection;
            check(rejection.reason && std::string_view(rejection.reason)==expected[scenario-2] &&
                rejection.set==0 && rejection.binding==7 && rejection.stages==VK_SHADER_STAGE_COMPUTE_BIT &&
                rejection.shader_digest_prefix && rejection.element==(scenario==5 ? UINT32_MAX : scenario==4 ? 0u : 1u),
                "image rejection identifies the reflected shader and exact failing slot");
            check(rejection.view==(scenario<5 ? f.views[scenario==4 ? 0 : 1] : VK_NULL_HANDLE) &&
                rejection.image==(scenario<5 ? f.images[scenario==4 ? 0 : 1] : VK_NULL_HANDLE),
                "existing stale views retain their parent image for diagnostics only");
        }
        if(scenario<2) {
            const auto& images=*call.images;
            check(images.size()==3 && images[0].read_only && images[1].read_only && !images[2].read_only,
                "both sampled array elements plus separate storage output retained");
            check(images[2].image.image==f.images[3] && images[2].layout==VK_IMAGE_LAYOUT_GENERAL &&
                images[1].element==1 && !images[0].update_after_bind && images[0].stages==VK_SHADER_STAGE_COMPUTE_BIT,
                "descriptor identity, layout, stage and array index retained");
            check(call.images==recorded->calls[1].images,"unchanged image descriptor versions shared across draws, not copied per draw");
        }
        if(!scenario) {
            // One older version remains live; churn exceeds the production
            // cache's entry budget without retaining the intervening versions.
            const auto first=call.images;
            for(unsigned n{};n<4200;++n) {
                f.r.begin(f.cmd,VK_SUCCESS);
                f.r.updated(writes,{});
                f.r.bind(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,{&set,1},{});
                f.r.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
                f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);
                f.r.end(f.cmd,VK_SUCCESS);
                const auto snapshot=f.r.recorded_camera_commands(f.cmd);
                check(snapshot && snapshot->calls[0].image_bindings_complete && snapshot->calls[0].images!=first &&
                    snapshot->calls[0].images->front().descriptor_generation!=first->front().descriptor_generation,
                    "expired image snapshots release budget without substituting a retained version");
            }
            check(first->size()==3 && first->front().image.image==f.images[0],
                "cache reclamation cannot change an earlier submission's image identities");
            f.r.begin(f.cmd,VK_SUCCESS);
            f.r.bind(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,{&set,1},{});
            f.r.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
            f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);
            f.r.mapped(f.memory,0,4096,0x10000);
            f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);
            f.r.free_memory(f.memory);
            f.r.shader_command(f.cmd,PrivateCameraResources::ShaderCommand::Dispatch,true,true);
            f.r.end(f.cmd,VK_SUCCESS);
            const auto snapshot=f.r.recorded_camera_commands(f.cmd);
            check(snapshot && snapshot->calls[0].image_bindings_complete && snapshot->calls[0].images==snapshot->calls[1].images &&
                !snapshot->calls[2].image_bindings_complete,
                "mapping does not churn image metadata; freeing its allocation invalidates cached slices immediately");
        }
    }
}
}
static void occlusion_submit_snapshot_test(const char* frag_path,const char* vert_path) {
    const auto frag=shader_words(frag_path),vert=shader_words(vert_path);
    {
        using R=PrivateCameraResources;
        ImageFixture f(0,true,true,false);
        auto& r=f.r;
        const auto layout=h<VkPipelineLayout>(945);
        const auto pipeline=h<VkPipeline>(946);
        const auto shader=h<VkShaderModule>(947);
        r.pipeline_layout(layout,{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO});
        r.shader(shader,{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,vert.size()*4,vert.data()});
        const VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,shader,"main"};
        r.pipeline(pipeline,layout,VK_PIPELINE_BIND_POINT_GRAPHICS,{&stage,1},true);
        // Handles 946 and 7711 share raster bucket 5407. The first hint
        // must still be available to a cold worker after the second publish.
        r.pipeline(h<VkPipeline>(7711),layout,VK_PIPELINE_BIND_POINT_GRAPHICS,{&stage,1},true);
        const auto child=h<VkCommandBuffer>(1200);
        r.commands(h<VkCommandPool>(1202),VK_COMMAND_BUFFER_LEVEL_SECONDARY,{&child,1});
        VkCommandBufferInheritanceInfo inherited{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        inherited.framebuffer=f.framebuffer;inherited.renderPass=f.pass;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags=VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;bi.pInheritanceInfo=&inherited;
        r.begin(child,VK_SUCCESS,&bi);
        r.stock_graphics_pipeline(child,pipeline);
        // A different worker can record the first draw of this pipeline
        // while the submission thread owns the ledger.
        {
            auto held=r.lock();
            auto cold=std::async(std::launch::async,[&] { r.stock_draw(child,R::ShaderCommand::Draw,true); });
            const auto result=cold.wait_for(std::chrono::milliseconds(300));
            held.unlock();cold.get();
            check(result==std::future_status::ready,"cold attachment-only worker stalled behind a submit");
        }
        std::promise<void> warmed,proceed;
        auto job=std::async(std::launch::async,[&] {
            r.stock_draw(child,R::ShaderCommand::Draw,true);
            warmed.set_value();
            proceed.get_future().wait();
            r.stock_draw(child,R::ShaderCommand::DrawIndexed,true);
        });
        warmed.get_future().wait();
        auto lock=r.lock();
        proceed.set_value();
        const auto status=job.wait_for(std::chrono::milliseconds(300));
        lock.unlock();job.get();
        check(status==std::future_status::ready,"an offscreen attachment-only secondary never waits on another recorder");
        r.stock_draw(child,R::ShaderCommand::Draw,true);
        r.destroy_pipeline(pipeline);
        r.stock_draw(child,R::ShaderCommand::Draw,true);
        auto held=r.lock();
        auto sealed=std::async(std::launch::async,[&]{r.end(child,VK_SUCCESS);});
        const auto finished=sealed.wait_for(std::chrono::milliseconds(500));
        held.unlock();sealed.get();
        check(finished==std::future_status::ready,"a valid narrow secondary can finish while another worker owns the ledger");
        auto counts=r.finish_draw_window({},nullptr);
        check(counts.ended==1 && counts.indexed_draws==1 && r.finish_draw_window({},nullptr).ended==0,
            "secondary completion and elided draw statistics publish once");
        const auto recording=r.recorded_camera_commands(child);
        check(recording && recording->calls.size()==1 && recording->calls.front().order==5,
            "elided draws count in order; a retired pipeline cannot elide the next draw");

        r.pipeline(pipeline,layout,VK_PIPELINE_BIND_POINT_GRAPHICS,{&stage,1},true);
        r.begin(child,VK_SUCCESS,&bi);
        r.stock_graphics_pipeline(child,pipeline);
        r.destroy_pipeline(pipeline);
        r.pipeline(pipeline,layout,VK_PIPELINE_BIND_POINT_GRAPHICS,{&stage,1},true);
        std::async(std::launch::async,[&] { r.stock_draw(child,R::ShaderCommand::Draw,true); }).get();
        r.end(child,VK_SUCCESS);
        const auto reused=r.recorded_camera_commands(child);
        check(reused && reused->calls.size()==1 && !reused->calls.front().access_reflected,
            "a new worker cannot apply a shared raster hint created after the recorded bind");

        // The same secondary has no framebuffer of its own. Check its
        // actual attachments on each execution, including a WSI reuse.
        const auto pass=h<VkRenderPass>(1271);
        const auto depth=h<VkImage>(1272),screen=h<VkImage>(1273);
        const auto depth_view=h<VkImageView>(1274),screen_view=h<VkImageView>(1275);
        const auto chain=h<VkSwapchainKHR>(1276);
        auto di=f.info;di.format=VK_FORMAT_D32_SFLOAT;di.usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        r.image(depth,di);r.bind_image_memory(depth,f.memory,4*1024*1024,1024*1024);
        auto vi=f.vi;vi.format=di.format;vi.image=depth;vi.subresourceRange.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
        r.image_view(depth_view,vi);
        VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sc.imageExtent={256,128};sc.imageFormat=f.info.format;sc.imageArrayLayers=1;
        sc.imageUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        r.swapchain(chain,sc);r.swapchain_images(chain,{&screen,1},VK_SUCCESS);
        vi.image=screen;vi.format=sc.imageFormat;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        r.image_view(screen_view,vi);
        VkAttachmentDescription att[2]{};
        att[0].format=sc.imageFormat;att[1].format=di.format;
        for(auto& a:att) {
            a.samples=VK_SAMPLE_COUNT_1_BIT;a.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
            a.storeOp=VK_ATTACHMENT_STORE_OP_STORE;a.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        }
        VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference z{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1;sub.pColorAttachments=&color;sub.pDepthStencilAttachment=&z;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount=2;rp.pAttachments=att;rp.subpassCount=1;rp.pSubpasses=&sub;
        r.render_pass(pass,rp);
        r.pipeline(pipeline,layout,VK_PIPELINE_BIND_POINT_GRAPHICS,{&stage,1},true);
        inherited.renderPass=pass;inherited.framebuffer=VK_NULL_HANDLE;
        r.begin(child,VK_SUCCESS,&bi);r.stock_graphics_pipeline(child,pipeline);
        r.stock_draw(child,R::ShaderCommand::Draw,true);r.end(child,VK_SUCCESS);
        const auto abbreviated=r.recorded_camera_commands(child);
        check(abbreviated && abbreviated->calls.empty(),"defer framebuffer check for attachment-only depth pass");
        for(unsigned screen_target=0;screen_target<2;++screen_target) {
            const VkImageView views[]={screen_target ? screen_view : f.views[0],depth_view};
            VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fi.renderPass=pass;fi.attachmentCount=2;fi.pAttachments=views;fi.width=256;fi.height=128;fi.layers=1;
            f.begin.renderPass=pass;f.begin.framebuffer=h<VkFramebuffer>(1280+screen_target);
            r.framebuffer(f.begin.framebuffer,fi);r.begin(f.cmd,VK_SUCCESS);
            r.begin_render_pass(f.cmd,f.begin,VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            r.executed(f.cmd,{&child,1});r.end_render_pass(f.cmd);r.end(f.cmd,VK_SUCCESS);
            const auto rec=r.recorded_camera_commands(f.cmd);
            check(rec && rec->executions.size()==1 && rec->executions.front().inheritance_complete==!screen_target,
                "only the offscreen execution may abbreviate attachment-only secondary draws");
        }
        r.begin(f.cmd,VK_SUCCESS);
        r.stock_graphics_pipeline(f.cmd,pipeline);
        for(unsigned target : {0u,1u,0u}) {
            f.begin.framebuffer=h<VkFramebuffer>(1280+target);
            r.begin_render_pass(f.cmd,f.begin,VK_SUBPASS_CONTENTS_INLINE);
            r.stock_draw(f.cmd,R::ShaderCommand::Draw,true);
            r.end_render_pass(f.cmd);
        }
        r.end(f.cmd,VK_SUCCESS);
        const auto direct=r.recorded_camera_commands(f.cmd);
        check(direct && direct->calls.size()==1 && direct->calls.front().render_scope &&
            direct->calls.front().render_scope->framebuffer==h<VkFramebuffer>(1281),
            "a warmed primary checks its current target on every pass and retains the WSI draw");
    }
    for(unsigned scenario{};scenario<3;++scenario) {
        ImageFixture f;
        const VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        f.r.semaphore(h<VkSemaphore>(940),sem);
        const auto sampler=h<VkSampler>(941);
        f.r.sampler(sampler,VkSamplerCreateInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO});
        uint32_t families[]{4,0,2};
        f.info.queueFamilyIndexCount=3;f.info.pQueueFamilyIndices=families;
        f.info.sharingMode=VK_SHARING_MODE_CONCURRENT;f.info.format=f.vi.format=VK_FORMAT_R8_UNORM;
        f.info.mipLevels=f.info.arrayLayers=1;
        f.vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        for(unsigned n{};n<2;++n) {
            f.r.image(f.images[n],f.info);f.r.bind_image_memory(f.images[n],f.memory,n*1024*1024,1024*1024);
            f.vi.image=f.images[n];f.r.image_view(f.views[n],f.vi);
        }
        families[0]=UINT32_MAX; // the image record owns its copy
        const std::array layouts{h<VkDescriptorSetLayout>(942),h<VkDescriptorSetLayout>(943)};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        f.r.layout(layouts[0],li);
        const VkDescriptorBindingFlags flag=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT|
            (scenario==2 ? VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT : 0);
        const VkDescriptorSetLayoutBindingFlagsCreateInfo flags{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,nullptr,1,&flag};
        const VkDescriptorSetLayoutBinding binding{17,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,12,VK_SHADER_STAGE_FRAGMENT_BIT};
        li.pNext=&flags;li.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        li.bindingCount=1;li.pBindings=&binding;f.r.layout(layouts[1],li);
        const auto pl=h<VkPipelineLayout>(944);
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount=2;pli.pSetLayouts=layouts.data();f.r.pipeline_layout(pl,pli);
        const auto pool=h<VkDescriptorPool>(945);
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;f.r.pool(pool,pi);
        const auto set=h<VkDescriptorSet>(946);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&layouts[1];f.r.allocated(ai,std::span(&set,1));
        std::array<VkDescriptorImageInfo,12> infos;
        infos.fill({sampler,f.views[0],VK_IMAGE_LAYOUT_GENERAL});
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=set;w.dstBinding=17;w.descriptorType=binding.descriptorType;
        w.descriptorCount=12;w.pImageInfo=infos.data();f.r.updated(std::span(&w,1),{});
        const std::array modules{h<VkShaderModule>(947),h<VkShaderModule>(948)};
        VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        si.codeSize=vert.size()*4;si.pCode=vert.data();f.r.shader(modules[0],si);
        si.codeSize=frag.size()*4;si.pCode=frag.data();f.r.shader(modules[1],si);
        const VkPipelineShaderStageCreateInfo stages[]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_VERTEX_BIT,modules[0],"main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_FRAGMENT_BIT,modules[1],"main"}};
        const auto pipeline=h<VkPipeline>(949);
        f.r.pipeline(pipeline,pl,VK_PIPELINE_BIND_POINT_GRAPHICS,stages,true);
        f.r.bind(f.cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pl,1,std::span(&set,1),{});
        f.r.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);
        f.draw();f.r.end(f.cmd,VK_SUCCESS);
        const auto before=f.r.recorded_camera_commands(f.cmd);
        check(before && before->calls.size()==1,"synthetic draw is recorded");
        if(scenario<2) check(before->calls.front().images &&
            before->calls.front().images->back().image.view==f.views[0],"recording holds the original descriptor");
        const VkDescriptorImageInfo replacement{sampler,f.views[1],VK_IMAGE_LAYOUT_GENERAL};
        w.descriptorCount=1;w.dstArrayElement=11;w.pImageInfo=&replacement;f.r.updated(std::span(&w,1),{});
        if(scenario==1) f.r.destroy_image_view(f.views[1]);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount=1;info.pCommandBuffers=&f.cmd;
        const auto submit=f.r.prepare_submission(h<VkQueue>(950),0,std::span(&info,1),{});
        check(submit && submit->recordings_current && submit->submitted_occlusion_samples.size()==(scenario==0 ? 1u : 0u),
            "only the live UPDATE_AFTER_BIND slot is snapshotted at original submit");
        if(!scenario) {
            const auto& refreshed=submit->submitted_occlusion_samples.at(1);
            check(refreshed.image.view==f.views[1] && refreshed.descriptor_generation!=before->calls.front().images->back().descriptor_generation &&
                refreshed.image.concurrent_family_count==3 && refreshed.image.concurrent_families[2]==4 &&
                refreshed.update_after_bind,"new view, descriptor generation and creation families reach the receipt");
        }
    }
}

static void ao_submit_test(const char* path,std::string_view mode) {
    const auto words=shader_words(path);
    const bool downsample=mode=="--ao-downsample", filter=mode=="--ao-filter";
    for(unsigned scenario{};scenario<8;++scenario) {
        PrivateCameraResources r;
        const auto layout=h<VkDescriptorSetLayout>(1201);
        const auto pl=h<VkPipelineLayout>(1202);
        const auto pool=h<VkDescriptorPool>(1203);
        const auto set=h<VkDescriptorSet>(1204);
        const auto buffer=h<VkBuffer>(1205);
        const auto memory=h<VkDeviceMemory>(1206);
        const auto cb=h<VkCommandBuffer>(1207);
        auto sampler=h<VkSampler>(1208);
        const auto shader=h<VkShaderModule>(1209);
        const auto pipeline=h<VkPipeline>(1210);
        const auto point=VK_PIPELINE_BIND_POINT_COMPUTE;
        std::vector<VkDescriptorSetLayoutBinding> bindings{
            {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
        if(filter) for(uint32_t slot:{1u,2u})
            bindings.push_back({slot,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
        bindings.push_back({16,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
        bindings.push_back({52,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
        r.semaphore(h<VkSemaphore>(1211),VkSemaphoreCreateInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO});
        r.layout(layout,{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,uint32_t(bindings.size()),bindings.data()});
        r.pipeline_layout(pl,{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&layout});
        r.pool(pool,{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO});
        r.allocated({VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&layout},{&set,1});
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        b.size=256;b.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if(scenario==4) b.usage|=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        r.buffer(buffer,b);
        VkMemoryAllocateInfo m{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};m.allocationSize=512;
        r.memory(memory,m,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|(scenario==2 ? 0 : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
        r.bind_memory(buffer,memory,64);
        std::array<std::byte,512> data{};
        r.mapped(memory,16,496,reinterpret_cast<uintptr_t>(data.data()+16));
        VkDescriptorBufferInfo ubo{buffer,0,32};
        std::vector<VkWriteDescriptorSet> writes(bindings.size());
        std::vector<VkDescriptorImageInfo> images(bindings.size()-1);
        VkSamplerCreateInfo sampling{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampling.minFilter=sampling.magFilter=VK_FILTER_LINEAR;
        sampling.addressModeU=sampling.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        r.sampler(sampler,sampling);
        VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image_info.imageType=VK_IMAGE_TYPE_2D;image_info.format=VK_FORMAT_R32_SFLOAT;image_info.extent={960,540,1};
        image_info.mipLevels=2;image_info.arrayLayers=1;image_info.samples=VK_SAMPLE_COUNT_1_BIT;
        image_info.usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT;
        if(scenario==7) image_info.flags=VK_IMAGE_CREATE_SPARSE_BINDING_BIT;
        const auto image=h<VkImage>(1212);
        const auto image_memory=h<VkDeviceMemory>(1213);
        r.image(image,image_info);m.allocationSize=4*1024*1024;r.memory(image_memory,m);
        r.bind_image_memory(image,image_memory,0,m.allocationSize);
        if(scenario==7) check(!r.image_slice(image,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}),
            "sparse images cannot supply an AO coverage witness");
        for(uint32_t i{};i<bindings.size();++i) {
            writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,bindings[i].binding,0,1,bindings[i].descriptorType};
            if(bindings[i].binding==52) {writes[i].pBufferInfo=&ubo;break;}
            const bool storage=bindings[i].binding==16;
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image=image;view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=image_info.format;
            view.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,storage ? 1u : 0u,storage || !downsample ? 1u : 2u,0,1};
            const auto handle=h<VkImageView>(1224+i);
            r.image_view(handle,view);
            images[i]={storage ? VkSampler{} : sampler,handle,VK_IMAGE_LAYOUT_GENERAL};
            writes[i].pImageInfo=&images[i];
        }
        r.updated(writes,{});
        r.shader(shader,{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,words.size()*4,words.data()});
        const VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,
            VK_SHADER_STAGE_COMPUTE_BIT,shader,"main"};
        r.pipeline(pipeline,pl,point,{&stage,1},true);
        r.commands(h<VkCommandPool>(1218),VK_COMMAND_BUFFER_LEVEL_PRIMARY,{&cb,1});r.begin(cb,VK_SUCCESS);
        uint32_t offset=128;r.bind(cb,point,pl,0,{&set,1},{&offset,1});r.bind_pipeline(cb,point,pipeline);
        r.shader_command(cb,PrivateCameraResources::ShaderCommand::Dispatch,true,true,{},std::array<uint32_t,3>{60,34,1});
        r.end(cb,VK_SUCCESS);
        data[64+offset]=std::byte{0xf0}; // Uploaded after command recording.
        if(scenario==1) r.unmapped(memory);
        if(scenario==3) r.gpu_memory(memory);
        if(scenario==6) {ubo.offset=16;r.updated({&writes.back(),1},{});}
        const auto read=+[](uintptr_t address,void* output,size_t size) noexcept {
            std::memcpy(output,reinterpret_cast<const void*>(address),size);return true;
        };
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&cb;
        auto proof=r.prepare_submission(h<VkQueue>(1219),2,{&submit,1},{},scenario==5 ? nullptr : read);
        check(bool(proof),"submit returns a receipt even if AO evidence is unavailable");
        const auto& uniforms=downsample ? proof->submitted_downsample_uniforms : proof->submitted_ao_tail_uniforms;
        check(uniforms.size()==(scenario==0 ? 1u : 0u),
            "original submit reads only current, coherent, read-only B52 from the exact capture shader");
        if(!scenario) {
            const auto& w=uniforms.at(1);
            check(w.slice.offset==offset && w.slice.memory_offset==64+offset && w.bytes[0]==std::byte{0xf0},
                "observation uses the submitted dynamic offset and fresh bytes, not recording-time contents");
            if(filter) {
                const auto& images=*proof->execution_order.front().recording->calls.front().images;
                const auto p=std::find_if(images.begin(),images.end(),[](const auto& i){return i.binding==1;});
                check(p!=images.end() && p->sampler_linear_clamp && p->sampler_lod_zero,
                    "filter gather records the original linear edge clamp and LOD zero");
            }
            r.complete_submission(std::move(proof),VK_ERROR_DEVICE_LOST);
            check(r.last_submission()->submitted_downsample_uniforms.empty() &&
                r.last_submission()->submitted_ao_tail_uniforms.empty(),"failed submit cannot publish the observation");
        }
    }
}

static void ao_noise_submit_test(const char* path) {
    std::ifstream capture(path,std::ios::binary);
    check(bool(capture),"open local walking export payload");
    for(const auto width:{16u,32u}) for(unsigned scenario{};scenario<10;++scenario) {
        using R=PrivateCameraResources;
        R r;
        const auto image=h<VkImage>(1301);
        const auto buffer=h<VkBuffer>(1302);
        const auto staging=h<VkDeviceMemory>(1303);
        const auto texels=h<VkDeviceMemory>(1304);
        const auto cb=h<VkCommandBuffer>(1305);
        constexpr VkDeviceSize binding=128,offset=64;
        VkMemoryAllocateInfo m{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};m.allocationSize=4096;
        r.memory(staging,m,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|
            (scenario==5 ? 0 : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
        r.memory(texels,m);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=2048;
        bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|(scenario==6 ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : 0);
        r.buffer(buffer,bi);r.bind_memory(buffer,staging,binding);
        std::array<std::byte,4096> mapped{};
        r.mapped(staging,0,mapped.size(),reinterpret_cast<uintptr_t>(mapped.data()));
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType=VK_IMAGE_TYPE_2D;ci.format=VK_FORMAT_R8_UNORM;ci.extent={width,width,1};
        ci.mipLevels=width==16 ? 5 : 1;ci.arrayLayers=1;ci.samples=VK_SAMPLE_COUNT_1_BIT;
        ci.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
        r.image(image,ci);r.bind_image_memory(image,texels,0,4096);
        r.commands(h<VkCommandPool>(1306),VK_COMMAND_BUFFER_LEVEL_PRIMARY,{&cb,1});
        r.begin(cb,VK_SUCCESS);
        const VkBufferImageCopy regions[]{
            {offset,scenario==2 ? width*2 : 0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{},
                {width,scenario==3 ? width-1 : width,1}},
            {offset+256,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,1,0,1},{},{8,8,1}}};
        r.buffer_to_image(cb,buffer,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            std::span(regions).first(width==16 ? 2 : 1));
        r.end(cb,VK_SUCCESS);
        if(scenario==4) r.gpu_memory(staging);
        if(scenario==7) r.unmapped(staging);
        if(scenario==8) {
            r.destroy_image(image);r.image(image,ci);r.bind_image_memory(image,texels,0,4096);
        }
        capture.seekg(width==16 ? 1946456708LL : 2867405062LL);
        capture.read(reinterpret_cast<char*>(mapped.data()+binding+offset),width*width);
        check(bool(capture),"read only the original mip-zero payload");
        if(scenario==1) mapped[binding+offset]^=std::byte{1};
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&cb;
        const auto read=+[](uintptr_t address,void* output,size_t bytes) noexcept {
            std::memcpy(output,reinterpret_cast<const void*>(address),bytes);return true;
        };
        auto pending=r.prepare_submission(h<VkQueue>(1307),2,{&submit,1},{},read);
        check(pending && pending->submitted_ao_noise_uploads.size()==size_t(!scenario || scenario==9),
            "the original offset and both captured byte pins are required on the actual submit");
        if(scenario==9) {
            r.complete_submission(std::move(pending),VK_ERROR_DEVICE_LOST);
            check(r.last_submission() && r.last_submission()->submitted_ao_noise_uploads.empty(),
                "a failed submit drops even an otherwise valid upload receipt");
        }
    }
}

#include "PrivateSceneZoneSubmitFixture.inl"

void test_cluster_recording(const char*,const char*,unsigned);
// The compact ledger only reports successful submissions, not module creates
// or abandoned recordings. No Vulkan work is issued by this fixture.
static void stock_taa_window(const char* path) {
    using R=PrivateCameraResources;
    const auto native=shader_words(path);
    const auto current=stock_taa_current_color(native);
    const auto area=stock_taa_area_color(native);
    check(bool(current)!=bool(area),"one known stock TAA comparison");
    // Keep the private 1:1 path distinct from the scaled stock-only program.
    for(unsigned mode=0;mode<(area ? 1u : 3u);++mode) {
        const bool replacement=area || mode!=0;
        if(mode==2) check(stock_taa_center_depth(*current),"known center-depth comparison");
        ImageFixture f(0,true,true,false);
        auto& r=f.r;
        const auto queue=h<VkQueue>(127);
        const R::Submission::Acquisition target{h<VkSwapchainKHR>(21),2,30,h<VkImage>(22),0};
        const auto set=h<VkDescriptorSetLayout>(27);
        const auto layout=h<VkPipelineLayout>(28);
        const auto module=h<VkShaderModule>(29);
        const auto pipe=h<VkPipeline>(30);
        const std::span<const uint32_t> code=area ? std::span<const uint32_t>(*area) :
            replacement ? std::span<const uint32_t>(*current) : std::span<const uint32_t>(native);
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for(const auto& res:reflect_quantic_camera_contract(code).resources) {
            check(!res.set && res.count==1,"single-set TAA program");
            const auto type=res.binding==52 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VkDescriptorType(res.type);
            bindings.push_back({res.binding,type,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
        }
        bindings.push_back({9,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount=uint32_t(bindings.size());li.pBindings=bindings.data();r.layout(set,li);
        const auto pool=h<VkDescriptorPool>(9999);
        r.pool(pool,{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,8});
        const auto dst=h<VkDescriptorSet>(12345);
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;w.dstSet=dst;w.dstBinding=7;
        check(r.skip_stock_sample(w),"skip texture writes outside stock TAA sets");
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&set};
        r.allocated(alloc,{&dst,1});
        check(!r.skip_stock_sample(w),"keep speed/flags on stock TAA sets");
        w.dstBinding=9;
        check(r.skip_stock_sample(w),"ignore unused B9 on stock TAA sets");
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount=1;pl.pSetLayouts=&set;r.pipeline_layout(layout,pl);
        r.shader(module,{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,code.size_bytes(),code.data()});
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.module=module;stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;stage.pName="main";
        r.pipeline(pipe,layout,VK_PIPELINE_BIND_POINT_COMPUTE,{&stage,1},true);
        r.destroy_shader(module);
        r.bind_pipeline(f.cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);
        r.shader_command(f.cmd,R::ShaderCommand::Dispatch,true,true,{},std::array{240u,135u,1u});
        r.shader_command(f.cmd,R::ShaderCommand::Dispatch,false,true,{},std::array{0u,135u,1u});
        r.end(f.cmd,VK_SUCCESS);
        const auto recorded=r.finish_draw_window(queue,&target);
        check(!recorded.stock_taa_native && !recorded.stock_taa_current && !recorded.stock_taa_area,
            "recording is not submission");
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};info.commandBufferCount=1;info.pCommandBuffers=&f.cmd;
        for(auto result:{VK_SUCCESS,VK_ERROR_DEVICE_LOST}) {
            auto s=r.prepare_submission(queue,0,{&info,1},{});
            check(s && s->recordings_current,"tracked TAA command");
            s->acquisitions_complete=true;s->acquisitions={target};
            r.complete_submission(s,result);
            const auto window=r.finish_draw_window(queue,&target);
            check(window.stock_taa_current==(replacement && result==VK_SUCCESS) &&
                window.stock_taa_area==(bool(area) && result==VK_SUCCESS) &&
                window.stock_taa_depth==(mode==2 && result==VK_SUCCESS) &&
                window.stock_taa_native==(!replacement && result==VK_SUCCESS),"only the submitted TAA variant counted");
        }
    }
}

// Optional capture-backed regression. The game's shader binaries stay outside
// the repository. Reproduce grade -> stencil HUD -> glyph target -> shadow.
static void stock_hud_recording(const char* grade_path,const char* hud_dir,const char* gfx=nullptr,
                                const char* prompts=nullptr) {
    using R=PrivateCameraResources;
    R r;
    r.enable_stock_sample_filter();
    r.enable_draw_journal(false);
    const auto cb=h<VkCommandBuffer>(253902);
    r.commands(h<VkCommandPool>(99),VK_COMMAND_BUFFER_LEVEL_PRIMARY,{&cb,1});
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    r.begin(cb,VK_SUCCESS,&begin);
    const auto image=[&](uint32_t id,VkExtent2D size,VkFormat format,VkImageAspectFlags aspect) {
        const auto handle=h<VkImage>(id);
        const auto memory=h<VkDeviceMemory>(id);
        const auto view=h<VkImageView>(id);
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType=VK_IMAGE_TYPE_2D;info.extent={size.width,size.height,1};info.format=format;
        info.arrayLayers=info.mipLevels=1;info.samples=VK_SAMPLE_COUNT_1_BIT;
        info.usage=aspect==VK_IMAGE_ASPECT_COLOR_BIT ?
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT :
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};alloc.allocationSize=32<<20;
        r.image(handle,info);r.memory(memory,alloc);r.bind_image_memory(handle,memory,0,alloc.allocationSize);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image=handle;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;vi.subresourceRange={aspect,0,1,0,1};
        r.image_view(view,vi);
        return view;
    };
    const VkExtent2D full{1920,1080},strip{1440,64};
    VkClearValue hud_clear[2]{};
    const auto pass=[&](uint32_t id,uint32_t target,VkExtent2D extent,VkFormat format) {
        const auto color=image(target,extent,format,VK_IMAGE_ASPECT_COLOR_BIT);
        const auto depth=image(target+1,extent,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT);
        const VkImageView views[]{color,depth};
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.renderPass=h<VkRenderPass>(id);info.framebuffer=h<VkFramebuffer>(id);info.renderArea.extent=extent;
        VkAttachmentDescription a[2]{};
        a[0].format=format;a[1].format=VK_FORMAT_D32_SFLOAT_S8_UINT;
        if(prompts) {
            a[1].stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
            a[1].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
            info.clearValueCount=2;info.pClearValues=hud_clear;
        }
        for(auto& attachment:a) {
            attachment.samples=VK_SAMPLE_COUNT_1_BIT;
            attachment.initialLayout=attachment.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        }
        const VkAttachmentReference c{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},d{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};sub.colorAttachmentCount=1;sub.pColorAttachments=&c;sub.pDepthStencilAttachment=&d;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount=2;rp.pAttachments=a;rp.subpassCount=1;rp.pSubpasses=&sub;r.render_pass(info.renderPass,rp);
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass=info.renderPass;fb.attachmentCount=2;fb.pAttachments=views;
        fb.width=extent.width;fb.height=extent.height;fb.layers=1;r.framebuffer(info.framebuffer,fb);
        return info;
    };
    const auto scene=pass(2699,1360,full,VK_FORMAT_R16G16B16A16_SFLOAT);
    const auto glyphs=pass(8972,43032,strip,VK_FORMAT_R8G8B8A8_UNORM);
    const auto filtered=pass(8974,43040,strip,VK_FORMAT_R8G8B8A8_UNORM);
    const auto other=pass(2703,5440,full,VK_FORMAT_R16G16B16A16_SFLOAT);
    const auto grade=shader_words(grade_path);
    const auto layout=h<VkDescriptorSetLayout>(101);
    const auto pl=h<VkPipelineLayout>(102);
    const auto pool=h<VkDescriptorPool>(103);
    const auto set=h<VkDescriptorSet>(104);
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    for(const auto& res:reflect_quantic_camera_contract(grade).resources)
        bindings.push_back({res.binding,VkDescriptorType(res.type),res.count,VK_SHADER_STAGE_COMPUTE_BIT,nullptr});
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount=uint32_t(bindings.size());li.pBindings=bindings.data();r.layout(layout,li);
    r.pipeline_layout(pl,{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&layout});
    r.pool(pool,{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO});
    r.allocated({VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&layout},{&set,1});
    VkDescriptorImageInfo out{VK_NULL_HANDLE,h<VkImageView>(1360),VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,16,0,1,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,&out};
    r.updated({&write,1},{});
    VkDescriptorImageInfo input{h<VkSampler>(21),h<VkImageView>(5440),VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet sample{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,set,0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&input};
    r.updated({&sample,1},{});
    const auto text_layout=h<VkDescriptorSetLayout>(106);
    const auto text_pl=h<VkPipelineLayout>(107);
    const auto text_set=h<VkDescriptorSet>(108);
    const VkDescriptorSetLayoutBinding scaleform[]{
        {0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_VERTEX_BIT},
        {1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        {2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        {3,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT}};
    stock_synced_sequential=true;
    li.bindingCount=4;li.pBindings=scaleform;r.layout(text_layout,li);
    r.pipeline_layout(text_pl,{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&text_layout});
    r.allocated({VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&text_layout},{&text_set,1});
    const auto cached_layout=h<VkDescriptorSetLayout>(111);
    const auto cached_pl=h<VkPipelineLayout>(112);
    const auto cached_set=h<VkDescriptorSet>(113);
    li.bindingCount=3;r.layout(cached_layout,li);
    r.pipeline_layout(cached_pl,{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&cached_layout});
    r.allocated({VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&cached_layout},{&cached_set,1});
    stock_synced_sequential=false;
    const auto stage=[&](uint32_t id,VkShaderStageFlagBits flag,const std::vector<uint32_t>& words) {
        VkPipelineShaderStageCreateInfo s{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        s.stage=flag;s.module=h<VkShaderModule>(id);s.pName="main";
        r.shader(s.module,{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,nullptr,0,words.size()*4,words.data()});
        return s;
    };
    const auto cs=stage(1668,VK_SHADER_STAGE_COMPUTE_BIT,grade);
    const auto compute=h<VkPipeline>(1668);
    r.pipeline(compute,pl,VK_PIPELINE_BIND_POINT_COMPUTE,{&cs,1},true);
    const auto dispatch=[&] {
        r.bind_pipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,compute);
        r.bind(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pl,0,{&set,1},{});
        r.shader_command(cb,R::ShaderCommand::Dispatch,true,true,{},std::array{241u,136u,1u});
        check(r.healthy() && r.stock_hud_pending(cb),"viewport grade recognized on storage binding 16");
    };
    const auto graphics=[&](uint32_t vertex,uint32_t fragment,StockPromptClip clip=StockPromptClip::None) {
        const auto words=[&](uint32_t id) {
            if(clip==StockPromptClip::Mask)
                return shader_words((std::string(prompts)+(id==vertex ? "/61907940ec5a83b2.spv" : "/65b097fbf02c5a5d.spv")).c_str());
            if(fragment==23503) return shader_words((std::string(gfx)+"/sh"+std::to_string(id)).c_str());
            return shader_words((std::string(hud_dir)+"/shader-"+std::to_string(id)+".spv").c_str());
        };
        const uint32_t offset=clip==StockPromptClip::None ? 0 : 1000000;
        const auto pipe=h<VkPipeline>(vertex+offset);
        VkPipelineShaderStageCreateInfo stages[]{stage(vertex+offset,VK_SHADER_STAGE_VERTEX_BIT,words(vertex)),
            stage(fragment+offset,VK_SHADER_STAGE_FRAGMENT_BIT,words(fragment))};
        const auto graphics_pl=fragment==8990 ? text_pl : fragment==23503 ? cached_pl : pl;
        r.pipeline(pipe,graphics_pl,VK_PIPELINE_BIND_POINT_GRAPHICS,stages,true);
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount=vp.scissorCount=1;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState blend{};blend.blendEnable=VK_TRUE;
        if(clip!=StockPromptClip::None) {
            const bool mask=clip==StockPromptClip::Mask;
            ds.stencilTestEnable=true;
            ds.front.compareOp=mask ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL;
            ds.front.passOp=mask ? VK_STENCIL_OP_INCREMENT_AND_CLAMP : VK_STENCIL_OP_KEEP;
            ds.back=ds.front;
            blend.blendEnable=!mask;blend.colorWriteMask=mask ? 0 : 15;
        }
        VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        color.attachmentCount=1;color.pAttachments=&blend;
        const VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR,VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,nullptr,0,3,states};
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount=2;info.pStages=stages;info.layout=graphics_pl;info.renderPass=scene.renderPass;info.pVertexInputState=&vi;
        info.pViewportState=&vp;info.pDepthStencilState=&ds;info.pColorBlendState=&color;info.pDynamicState=&dyn;
        r.graphics_raster(pipe,info);
        return pipe;
    };
    const auto screen=graphics(8701,8702),marker=graphics(225634,225636),shadow=graphics(8984,8990);
    const VkPipeline objectives[]{marker,graphics(225650,225651),graphics(249400,249419),graphics(249421,249422)};
    const auto enter=[&](const auto& info,VkPipeline pipe) {
        r.begin_render_pass(cb,info,VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport v{0,0,1920,1080,0,1};
        r.set_viewports(cb,0,{&v,1});r.set_scissors(cb,0,{&scene.renderArea,1});
        r.stock_graphics_pipeline(cb,pipe);
    };
    dispatch();r.stock_hud_place(cb,{});
    enter(scene,screen);check(!r.stock_hud_raster(cb,true,21),"no eye, no HUD");r.end_render_pass(cb);
    for(unsigned eye=0;eye<2;++eye) {
        dispatch();r.stock_hud_place(cb,{77,eye,.5f,.5f,2.f,2.f});
        enter(other,screen);check(!r.stock_hud_raster(cb,true,21),"other color untouched");r.end_render_pass(cb);
        enter(scene,marker);check(!r.stock_hud_raster(cb,true,66),"world marker stays in place");
        r.stock_graphics_pipeline(cb,screen);
        const auto hint=r.stock_hud_raster(cb,true,21);
        check(hint && hint->eye==eye && hint->kind==StockHudKind::Screen,"captured HUD draw");
        r.stock_graphics_pipeline(cb,shadow);
        check(!r.stock_hud_raster(cb,false,6),"no false subtitle without glyph pass");r.end_render_pass(cb);
        enter(glyphs,screen);check(!r.stock_hud_raster(cb,true,66),"glyph pass unchanged");r.end_render_pass(cb);
        enter(scene,shadow);
        check(!r.stock_hud_raster(cb,true,6),"not an indexed blit");
        const auto text=r.stock_hud_raster(cb,false,6);
        check(text && text->pair==77 && text->eye==eye && text->kind==StockHudKind::Strip,"captured subtitle composite");
        const auto& rect=text->adjusted;
        const float display_row=1080.f-(rect.y+rect.height*98.f/1080);
        check(display_row>625.f && display_row<675.f,"hallway subtitle survives display pass Y reversal");
        r.end_render_pass(cb);
        r.end(cb,VK_SUCCESS);r.begin(cb,VK_SUCCESS,&begin);
        enter(scene,screen);check(!r.stock_hud_raster(cb,true,21),"no reuse across recordings");r.end_render_pass(cb);
        dispatch();
        r.stock_hud_place(cb,{79,eye,.5f,.5f,2.f,2.f,1.f,{0,0,0,2},.064f});
        for(auto p:objectives) {
            enter(other,p);check(!r.stock_hud_raster(cb,true,66),"non-scene objective untouched");r.end_render_pass(cb);
            enter(scene,p);
            const auto adjusted=r.stock_hud_raster(cb,true,66);
            check(adjusted && adjusted->kind==StockHudKind::Marker && adjusted->eye==eye &&
                std::abs(adjusted->adjusted.x-(eye ? 9.216f : -9.216f))<.001f &&
                adjusted->adjusted.width==1920 && adjusted->adjusted.y==0 && !adjusted->clip,
                "opt-in marker relief preserves raster dimensions for every known depth pair");
            check(!r.stock_hud_raster(cb,false,6),"indexed marker only");
            r.end_render_pass(cb);
        }
        r.end(cb,VK_SUCCESS);r.begin(cb,VK_SUCCESS,&begin);
        // Neither zoom nor shared input needs a non-zero relief to pass
        // the command-buffer shortcut. Exercise all real objective pairs.
        for(bool synced:{false,true}) for(bool shared:{false,true}) {
            stock_synced_sequential=synced;
            StockHudLens lens{80,eye,eye ? .46f:.54f,.5f,2,2};
            lens.tuning.shared_markers=int8_t(shared);
            lens.tuning.marker_zoom=shared ? 0:3;
            lens.common_x=lens.common_y=2;
            dispatch();r.stock_hud_place(cb,lens);
            for(auto p:objectives) {
                enter(scene,p);
                const auto draw=r.stock_hud_raster(cb,true,66);
                const float scale=shared ? 1.f:1.6f;
                const float center=draw ? draw->adjusted.x+draw->adjusted.width*(shared ? .5f:lens.center_x):0.f;
                check(draw && draw->eye==eye && draw->kind==StockHudKind::Marker &&
                    std::abs(draw->adjusted.width-scale*1920)<.001f &&
                    std::abs(center-1920*lens.center_x)<.001f,"separate-eye prompt resize and alignment with relief off");
                r.end_render_pass(cb);
            }
            r.end(cb,VK_SUCCESS);r.begin(cb,VK_SUCCESS,&begin);
        }
        stock_synced_sequential=false;
    }
    const auto original_route=stock_display_launch.load();
    if(prompts) {
        stock_display_launch=StockDisplayLaunch::NativeHeadset;
        const auto mask=graphics(1,2,StockPromptClip::Mask);
        const auto solid=graphics(225634,225636,StockPromptClip::Ink);
        const auto glyph=graphics(249421,249422,StockPromptClip::Ink);
        dispatch();
        r.stock_hud_place(cb,{89,0,.62f,.5f,2.f,2.f});
        enter(scene,mask);
        const auto draw=r.stock_hud_raster(cb,true,6);
        check(draw && draw->prompt_mask,"colourless unblended Native stencil writer");
        r.stock_graphics_pipeline(cb,solid);
        r.stock_prompt_mask_recorded(cb,88);
        check(!r.stock_hud_raster(cb,true,30),"another pair cannot authorize clipped ink");
        r.stock_prompt_mask_recorded(cb,89);
        check(bool(r.stock_hud_raster(cb,true,30)),"motel outline follows recorded mask");
        r.stock_graphics_pipeline(cb,glyph);
        check(bool(r.stock_hud_raster(cb,true,6)),"motel glyph follows recorded mask");
        VkClearAttachment clear{VK_IMAGE_ASPECT_STENCIL_BIT};
        const VkClearRect rect{scene.renderArea,0,1};
        r.clear_attachments(cb,{&clear,1},{&rect,1});
        check(!r.stock_hud_raster(cb,true,6),"explicit stencil clear retires paired mask");
        r.end_render_pass(cb);
        enter(scene,glyph);
        check(!r.stock_hud_raster(cb,true,6),"clipped ink never borrows a previous pass");
        r.end_render_pass(cb);
        r.end(cb,VK_SUCCESS);r.begin(cb,VK_SUCCESS,&begin);
    }
    for(auto route:{StockDisplayLaunch::NativeFrame,StockDisplayLaunch::NativeHeadset}) for(bool plane:{false,true}) {
        stock_display_launch=route;
        dispatch();
        StockHudLens left{90,0,.62f,.5f,2.f,2.f};
        left.tuning.native_plane=int8_t(plane);
        r.stock_hud_place(cb,left);
        const VkRect2D mask{{745,455},{410,126}};
        enter(scene,screen);
        r.set_scissors(cb,0,{&mask,1});
        const auto subpanel=r.stock_hud_raster(cb,true,24);
        check(!r.stock_hud_raster(cb,true,24,nullptr,true) && !r.stock_hud_raster(cb,false,12),
            "non-marker HUD never inherits the Native glyph batch exception");
        check(subpanel && subpanel->kind==StockHudKind::Screen && subpanel->clip &&
            subpanel->clip->original.offset.x==745 && subpanel->clip->adjusted.offset.x!=745,
            "captured Scaleform pipeline admits a bounded panel mask on the graded image");
        r.end_render_pass(cb);
        for(auto p:objectives) {
            enter(other,p);check(!r.stock_hud_raster(cb,true,30) && !r.stock_hud_raster(cb,false,12),
                "no marker on ungraded image");r.end_render_pass(cb);
            enter(scene,p);
            check(r.stock_hud_raster(cb,false,12) && r.stock_hud_raster(cb,false,6,nullptr,true) &&
                r.stock_hud_raster(cb,true,30,nullptr,true) && !r.stock_hud_raster(cb,false,2),
                "a Native glyph run, offset quad or indexed batch keeps the outline's projection");
            const auto native=r.stock_hud_raster(cb,true,30);
            check(native && native->kind==StockHudKind::Marker && native->pair==90 && native->clip &&
                native->adjusted.x==0 && native->adjusted.width==1920,
                "both world and reading plane markers still use both depth tiles");
            r.end_render_pass(cb);
        }
        r.end(cb,VK_SUCCESS);r.begin(cb,VK_SUCCESS,&begin);
    }
    stock_display_launch=original_route;
    // The second draw samples a different, filtered glyph target via B2.
    const auto cached=gfx ? graphics(23222,23503) : VK_NULL_HANDLE;
    for(unsigned scenario=0;cached && scenario<6;++scenario) for(unsigned eye=0;eye<2;++eye) {
        stock_synced_sequential=scenario!=4;
        dispatch();
        r.stock_hud_place(cb,{100+scenario+unsigned(scenario==1 && eye),eye,.5f,.5f,2.f,2.f});
        if(!eye || scenario!=3) { enter(eye ? filtered : glyphs,screen);r.end_render_pass(cb); }
        sample.dstSet=eye ? cached_set : text_set;
        sample.dstBinding=2;
        input.imageView=h<VkImageView>(eye ? (scenario==2 ? 43032 : 43040) : 43032);
        check(!r.skip_stock_sample(sample),"track shadow sampler only on candidate sets");
        r.updated({&sample,1},{});
        enter(scene,eye ? cached : shadow);
        r.stock_bind(cb,eye ? cached_pl : text_pl,0,{&sample.dstSet,1},{},VK_PIPELINE_BIND_POINT_GRAPHICS);
        if(eye && scenario==5) r.updated({&sample,1},{});
        const auto result=r.stock_hud_raster(cb,false,6);
        check(bool(result)==(!eye || !scenario),"cached subtitle needs same pair, own glyph, live binding and sync route");
        if(result) check(result->kind==StockHudKind::Strip,"both eyes use the same subtitle transform");
        if(eye) check(!r.stock_hud_raster(cb,false,6),"second draw cannot spend a consumed ticket");
        r.end_render_pass(cb);r.end(cb,VK_SUCCESS);r.begin(cb,VK_SUCCESS,&begin);
    }
    stock_synced_sequential=false;
    // Commands sharing all probe indices keep distinct grades and raster
    // state even when the first owner retires or the probe saturates.
    r.end(cb,VK_SUCCESS);
    const auto busy=h<VkCommandBuffer>(253903);
    const VkCommandBuffer spill[]{h<VkCommandBuffer>(253901),h<VkCommandBuffer>(253900),h<VkCommandBuffer>(253899)};
    r.commands(h<VkCommandPool>(98),VK_COMMAND_BUFFER_LEVEL_PRIMARY,{&busy,1});
    r.commands(h<VkCommandPool>(97),VK_COMMAND_BUFFER_LEVEL_PRIMARY,spill);
    for(size_t used=0;used<=std::size(spill);++used) for(unsigned eye=0;eye<2;++eye) {
        const bool saturated=used==std::size(spill);
        r.begin(busy,VK_SUCCESS,&begin);
        for(auto other:std::span(spill).first(used)) r.begin(other,VK_SUCCESS,&begin);
        r.begin(cb,VK_SUCCESS,&begin);
        dispatch();
        bool immediate{};
        check(r.stock_hud_pending(cb,&immediate) && immediate==saturated,"only a full bucket requires the fallback");
        check(!r.stock_hud_pending(busy),"a colliding command cannot claim the grade");
        if(eye) r.end(busy,VK_SUCCESS);
        check(r.stock_hud_pending(cb,&immediate) && immediate==saturated,"grade ownership survives neighbour retirement");
        r.stock_hud_place(cb,{78,eye,.5f,.5f,2.f,2.f});
        enter(scene,marker);
        check(!r.stock_hud_raster(cb,true,66),"collision leaves world markers alone");
        r.stock_graphics_pipeline(cb,screen);
        const auto hint=r.stock_hud_raster(cb,true,21);
        check(hint && hint->pair==78 && hint->eye==eye,"screen HUD survives cached and immediate recording");
        r.end_render_pass(cb);
        enter(glyphs,screen);r.end_render_pass(cb);
        enter(scene,shadow);
        const auto text=r.stock_hud_raster(cb,false,6);
        check(text && text->eye==eye && text->kind==StockHudKind::Strip &&
            text->adjusted.y>300 && text->adjusted.y<380,"colliding eye keeps its lifted subtitle");
        const VkRect2D line{{0,67},{1920,64}};
        r.set_scissors(cb,0,{&line,1});
        const auto clipped=r.stock_hud_raster(cb,false,6);
        check(clipped && clipped->clip && clipped->clip->original.offset.y==67 &&
            clipped->adjusted.y==text->adjusted.y && clipped->clip->adjusted.offset.y>300,
            "both recording paths preserve the raised subtitle when only its scissor changes");
        r.end_render_pass(cb);
        r.end(cb,VK_SUCCESS);
        for(auto other:std::span(spill).first(used)) r.end(other,VK_SUCCESS);
        if(!eye) r.end(busy,VK_SUCCESS);
    }
}

static void mapping_and_alias_tests();

int main(int argc,char** argv) {
    if(argc>=4 && argc<=6 && std::string_view(argv[1])=="--stock-hud") {
        stock_hud_recording(argv[2],argv[3],argc>=5 ? argv[4] : nullptr,argc==6 ? argv[5] : nullptr);return 0;
    }
    if(argc==3 && std::string_view(argv[1])=="--stock-taa-window") {stock_taa_window(argv[2]);return 0;}
    stock_native_target_tests();
    stock_framebuffer_growth();
    stock_reflection_target();
    {
        ImageFixture f;
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.image=f.images[0];b.subresourceRange=f.vi.subresourceRange;
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        const auto event=h<VkEvent>(35);const auto src=VK_PIPELINE_STAGE_TRANSFER_BIT;
        f.r.event_marker(f.cmd,event,src,true);f.r.event_marker(f.cmd,event,src,false);
        f.r.event_wait(f.cmd,{&event,1},src,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,{},{},{&b,1});
        f.r.end(f.cmd,VK_SUCCESS);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};info.commandBufferCount=1;info.pCommandBuffers=&f.cmd;
        auto prep=[&]{return f.r.prepare_submission(h<VkQueue>(26),0,{&info,1},{});};
        const auto before=prep();
        check(before && before->recordings_current && before->execution_order.size()==3 &&
            before->batches[0].commands[0].recording->barriers.empty(),"event waits are not replayable pipeline barriers");
        f.r.destroy_image(b.image);f.r.image(b.image,f.info);f.r.bind_image_memory(b.image,f.memory,0,1024*1024);
        const auto after=prep();
        check(after && !after->recordings_current,"image reuse invalidates the event barrier recording");
    }
    {
        PrivateCameraResources resources;
        const auto queue=h<VkQueue>(123);
        const PrivateCameraResources::Submission::Acquisition target{h<VkSwapchainKHR>(1),1,1,h<VkImage>(2),0};
        resources.enable_draw_journal();
        resources.finish_draw_window(queue,&target);
        resources.note_submit_import_forward();
        const auto missed=resources.finish_draw_window(queue,&target);
        check(missed.journal_enabled && missed.anchored && !missed.complete && missed.calls.empty() &&
            missed.import_forwards==1 && missed.prepare_calls==0 && !missed.first_rejection,
            "a forwarded import alone is not a recorded queue submission");
        const auto command=h<VkCommandBuffer>(45);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount=1;info.pCommandBuffers=&command;
        auto bad=resources.prepare_submission(queue,0,{&info,1},{});
        resources.complete_submission(bad,VK_SUCCESS);
        const auto rejected=resources.finish_draw_window(queue,&target);
        check(!rejected.complete && rejected.calls.empty() && rejected.prepare_calls==1 && rejected.import_forwards==0 &&
            rejected.first_rejection && std::string_view(rejected.first_rejection)=="unseen-command-buffer",
            "a reached but rejected submit retains the first reason, not a false missed-callback result");
        resources.suspend_binary_sync();
        const auto failure=std::source_location::current();
        resources.unsupported(failure);resources.unsupported();
        check(!resources.prepare_submission(queue,0,{&info,1},{}),"failed observer does not admit a submit");
        const auto failed=resources.finish_draw_window(queue,&target);
        check(failed.observer_failed && failed.sync_suspended && failed.observer_failure.line()==failure.line() &&
            failed.sync_suspension.line() && failed.prepare_calls==1 && !failed.complete,
            "persistent resource and semaphore failures remain distinguishable even with an empty journal");
        resources.reset();resources.enable_draw_journal();
        const auto reset=resources.finish_draw_window(queue,&target);
        check(!reset.anchored && !reset.observer_failed && !reset.observer_failure.line() &&
            !reset.first_rejection && !reset.prepare_calls && !reset.import_forwards,
            "device recreation does not inherit stale submission diagnostics");
    }
    {
        using Resources=PrivateCameraResources;
        Resources r;
        r.enable_draw_journal(false);
        const auto queue=h<VkQueue>(123);
        const Resources::Submission::Acquisition target{h<VkSwapchainKHR>(21),2,30,h<VkImage>(22),0};
        check(!r.finish_draw_window(queue,&target).complete,"first Present anchors compact telemetry");
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        uint64_t last{};
        for(unsigned n{};n<100;++n) {
            auto submit=r.prepare_submission(queue,0,{&info,1},{});
            check(submit && submit->recordings_current,"valid submit for compact window");
            submit->acquisitions_complete=true;
            submit->acquisitions={target};
            last=submit->sequence;
            r.complete_submission(submit,VK_SUCCESS);
        }
        const auto window=r.finish_draw_window(queue,&target);
        check(window.complete && !window.retains_submits && window.calls.empty() && window.original_submits==100 &&
            window.matching_submit==last && window.acquisition_count==1,
            "compact window does not retain or reject 100 submissions to the same acquisition");
        check(window.contains_draw(last-99) && window.contains_draw(last) &&
            !window.contains_draw(last-100) && !window.contains_draw(last+1),
            "only draws between the two Present boundaries can identify this eye");
        auto submit=r.prepare_submission(queue,0,{&info,1},{});
        submit->acquisitions_complete=true;
        submit->acquisitions={target};
        r.complete_submission(submit,VK_SUCCESS);
        auto newer=target;
        ++newer.sequence;
        check(!r.finish_draw_window(queue,&newer).complete,"compact window rejects recycled acquisition identity");
        submit=r.prepare_submission(queue,0,{&info,1},{});
        submit->acquisitions_complete=true;
        submit->acquisitions={newer};
        r.complete_submission(submit,VK_SUCCESS);
        r.complete_submission(r.prepare_submission(queue,0,{&info,1},{}),VK_ERROR_DEVICE_LOST);
        check(!r.finish_draw_window(queue,&newer).complete,"failed submit invalidates compact window");
    }
    if(argc==5 && std::string_view(argv[1])=="--cluster-recording") {
        test_cluster_recording(argv[2],argv[3],std::stoul(argv[4]));return 0;
    }
    const std::string_view mode=argc>1 ? argv[1] : "";
    if(argc==3 && mode=="--native-cluster-layout") {native_cluster_layout_tests(argv[2]);return 0;}
    if(argc==3 && mode=="--position-table") {position_table_submit_test(argv[2]);return 0;}
    if((argc==7 || argc==9) && mode=="--depth-alpha") {
        QuanticDepthAlphaSelector fixture{uint8_t(std::stoul(argv[4]))};
        for(int i=5;i<argc;++i) fixture.texture_offsets[i-5]=uint8_t(std::stoul(argv[i]));
        position_table_submit_test(argv[2],argv[3],fixture);
        return 0;
    }
    if(argc==3 && mode=="--native-skinning-only") {native_cluster_layout_tests(argv[2],true);return 0;}
    if(argc==3 && mode=="--native-skinning-footprint") {native_cluster_layout_tests(argv[2],false,true);return 0;}
    if(argc==4 && mode=="--zone-writers") {scene_zone_submit_test(argv[2],argv[3]);return 0;}
    if(argc==3 && mode=="--ao-noise") {ao_noise_submit_test(argv[2]);return 0;}
    if(argc==3 && (mode=="--ao-downsample" || mode=="--ao-tile" || mode=="--ao-filter")) {
        ao_submit_test(argv[2],mode);return 0;
    }
    for(unsigned scenario{};scenario<9;++scenario) {
        PrivateCameraResources resources;
        VkSemaphore semaphore=h<VkSemaphore>(900);
        const auto compute=h<VkQueue>(901),graphics=h<VkQueue>(902);
        VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        const VkSemaphoreTypeCreateInfo timeline{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,nullptr,
            VK_SEMAPHORE_TYPE_TIMELINE,0};
        if(scenario==1) create.pNext=&timeline;
        resources.semaphore(semaphore,create);
        VkSubmitInfo signal{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        signal.signalSemaphoreCount=1;signal.pSignalSemaphores=&semaphore;
        const auto submit=[&](VkQueue queue,uint32_t family,const VkSubmitInfo& info,VkResult result=VK_SUCCESS) {
            auto lock=resources.lock();
            auto submission=resources.prepare_submission(queue,family,std::span(&info,1),{});
            resources.complete_submission(std::move(submission),result);
            return resources.last_submission();
        };
        const auto signalled=submit(compute,2,signal,scenario==2 ? VK_ERROR_DEVICE_LOST : VK_SUCCESS);
        if(scenario==3) {resources.forget_semaphore(semaphore);resources.semaphore(semaphore,create);}
        if(scenario==4) resources.forget_semaphore(semaphore);
        if(scenario==5) submit(compute,2,signal); // ambiguous signal reuse
        if(scenario==6) resources.suspend_binary_sync();
        if(scenario==7) {
            auto extended=signal;extended.pNext=&timeline;
            submit(compute,2,extended); // an untracked submit breaks continuity
        }
        VkPipelineStageFlags stage=scenario==8 ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSubmitInfo wait{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        wait.waitSemaphoreCount=1;wait.pWaitSemaphores=&semaphore;wait.pWaitDstStageMask=&stage;
        const auto waited=submit(graphics,0,wait);
        const auto& edges=waited->batches.front().binary_waits;
        check(edges.size()==(scenario==0 ? 1u : 0u),"only a successful, unambiguous binary signal can satisfy proof");
        if(!scenario) check(edges.front().generation && edges.front().signal.queue==compute &&
            edges.front().signal.family==2 && edges.front().signal.submit==signalled->sequence &&
            edges.front().wait.queue==graphics && edges.front().wait.submit==waited->sequence,
            "retain both successful submit instances, queue families and semaphore creation generation");
        stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        check(submit(graphics,0,wait)->batches.front().binary_waits.empty(),"binary waits consume the signal even when not certified");
    }
    check(argc==6,"compiled synthetic shader arguments required");
    stock_depth_sample_tests();flat_diagnostic_tests();descriptor_page_tests();
    stock_buffer_inventory_tests();density_allocation_diagnostic_tests();
    compact_world_allocation_tests();pipeline_tests(argv[1],argv[2]);image_tests(argv[3]);
    occlusion_submit_snapshot_test(argv[4],argv[5]);
    {
        Fixture f;
        check(!f.resolve(), "mapping alone is NOT a CPU camera snapshot");
        check(f.upload(), "observed CPU upload accepted");
        const auto a = f.resolve(); check(!!a, "dynamic source resolves after complete producer write");
        check(a->offset == 768 && a->range == 4096 && a->producer == 42 && a->dynamic_offsets == std::vector<uint32_t>({128,64,256}),
            "offset ordering is by binding then array, not declaration order");
        check(a->initialized.size() == 1 && a->initialized[0].count == 2 && a->bindings[0].binding == 1,
            "undefined unrelated descriptors remain undefined");
        f.r.unmapped(f.memory);
        check(!!f.resolve(), "immutable completed CPU write survives unmap; no memory read needed");
        check(!f.upload(), "producer cannot claim a write outside an observed mapping");
    }
    for(const bool stock:{false,true}) {
        Fixture f(stock);
        const auto viewport=std::make_shared<NativeCameraViewport>();
        const auto upload=[&](VkDeviceSize offset,uint64_t producer) {
            return f.r.cpu_upload({producer,f.buffer,offset,0x100000+4096+offset,f.bytes,{},viewport});
        };
        check(upload(768,42) && f.resolve(),"first viewport upload is owned");
        const auto retained=f.resolve();
        check(upload(8192,43) && bool(f.resolve())!=stock,
            "stock mode retains only the latest viewport upload, private proof keeps its disjoint upload");
        f.offsets[2]=8192-512;f.bind();
        check(f.resolve() && retained && retained->producer==42,"latest upload and previously copied proof remain valid");
        f.r.retire_stock_viewport_uploads();
        check(bool(f.resolve())!=stock,"stock present retirement removes stale upload candidates only in stock mode");
    }
    for (unsigned scenario = 0; scenario < 18; ++scenario) {
        Fixture f; check(f.upload(), "fixture upload"); auto a = f.resolve(); check(!!a, "fixture descriptor");
        switch (scenario) {
        case 0: f.r.reset_pool(f.pool, false); break;
        case 1: f.r.freed(std::span(&f.set, 1)); break;
        case 2: f.r.destroy_layout(f.layout); break;
        case 3: f.r.destroy_pipeline_layout(f.pipeline); break;
        case 4: f.r.free_memory(f.memory); break;
        case 5: f.r.destroy_buffer(f.buffer); break;
        case 6: f.r.begin(f.cmd, VK_ERROR_UNKNOWN); break;
        case 7: f.r.end(f.cmd, VK_SUCCESS); break;
        case 8: f.write(); break; // descriptor content generation changed after bind
        case 9: f.r.gpu_write(f.buffer, 768, 4096); break;
        case 10: f.r.mapped(f.memory, 0, VK_WHOLE_SIZE, 0x100000); break;
        case 11: f.r.reset_command_pool(h<VkCommandPool>(8), false); break;
        case 12: f.r.free_commands(std::span(&f.cmd, 1)); break;
        case 13: f.r.unsupported(); break;
        case 14: f.offsets[2] = 512; f.bind(); break;
        case 15: f.write(VK_WHOLE_SIZE); f.bind(); break;
        case 16: f.write(16384); f.bind(); break;
        case 17: f.create_buffer(); f.r.bind_memory(f.buffer, f.memory, 4096); f.upload(); f.bind(); break;
        }
        check(!f.resolve(), "stale, partial, unsupported, rebound or GPU-written source rejected");
    }
    {
        Fixture f; f.r.gpu_write(f.buffer, 0, VK_WHOLE_SIZE);
        check(!f.upload(), "CPU snapshot cannot erase pending GPU-write ownership");
    }
    {
        Fixture f;check(f.upload(), "native Map invalidation fixture");const auto held=f.resolve();
        f.r.cpu_write_pointer(0x100000+4096+800,16);
        check(!f.resolve(), "unowned CPU writer cannot leave an old camera snapshot eligible");
        check(held && held->bytes.size()==4096, "already owned CPU copy remains immutable");
        check(f.upload(768,43), "new completed producer may establish a new snapshot");
        f.r.cpu_write_pointer(0x100000+4096+768+4096,8);
        check(!!f.resolve(), "adjacent write does not overlap the snapshot");
        f.r.cpu_write_pointer(0x100000+4096+760,9);
        check(!f.resolve(), "partial leading overlap retires whole camera claim");
    }
    {
        Fixture f; check(f.upload(), "memory alias fixture"); f.r.gpu_memory(f.memory);
        check(!f.resolve() && !f.upload(), "image-bound allocation cannot authenticate CPU camera aliases");
    }
    {
        Fixture f;
        f.r.enable_viewport_trace();
        const auto viewport=std::make_shared<NativeCameraViewport>();
        using Reject=PrivateCameraResources::UploadRejection;
        using Taint=PrivateCameraResources::TaintChange;
        PrivateCameraResources::UploadWriteEvidence evidence;
        Reject why{};
        const auto upload=[&] {
            return f.r.cpu_upload({42,f.buffer,768,0x100000+4096+768,f.bytes,{},viewport},&why,&evidence);
        };
        f.r.gpu_write(f.buffer,0,768);
        f.r.gpu_write(f.buffer,768+f.bytes.size(),1);
        check(upload() && f.resolve() && why==Reject::None,"disjoint writes in the same allocation leave the viewport interval available");
        check(!f.upload(),"allocation-precise exception is not a generic CPU publication");
        auto alias=h<VkBuffer>(23);
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        b.size=16384;b.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        f.r.buffer(alias,b);f.r.bind_memory(alias,f.memory,4096);
        f.r.gpu_write(alias,767,2,f.cmd);
        f.r.buffer_write(f.cmd,alias,767,2);
        f.r.end(f.cmd,VK_SUCCESS);
        const auto queue=h<VkQueue>(24);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount=1;info.pCommandBuffers=&f.cmd;
        auto submit=f.r.prepare_submission(queue,0,{&info,1},{});
        check(bool(submit),"trace accepted Vulkan submit");
        f.r.complete_submission(submit,VK_SUCCESS);
        check(!f.resolve() && !upload() && why==Reject::GpuWrite,"an overlapping alias still prevents republishing");
        check(evidence.trace_available && evidence.cause==Taint::Range && evidence.allocation==f.memory &&
            evidence.begin==4864 && evidence.write_begin==4863 && evidence.write_bytes==2 &&
            evidence.origin.command==f.cmd && evidence.submit==submit->sequence && evidence.execution==1 &&
            evidence.queue==queue,"trace cites the aliased byte range and original submitted recording");
    }
    {
        Fixture f;
        f.r.enable_viewport_trace();
        const auto viewport=std::make_shared<NativeCameraViewport>();
        PrivateCameraResources::UploadWriteEvidence evidence;
        const auto upload=[&] {return f.r.cpu_upload({42,f.buffer,768,0x100000+4096+768,f.bytes,{},viewport},nullptr,&evidence);};
        check(upload(),"precise viewport fixture");
        for(unsigned i=0;i<65;++i) f.r.gpu_write(f.buffer,2*i,1);
        check(!f.resolve() && !upload(),"overflow of the write interval budget poisons the allocation, never drops hazards");
        check(evidence.trace_available && evidence.cause==PrivateCameraResources::TaintChange::IntervalBudget &&
            evidence.write_begin==4096+128 && evidence.write_bytes==1 && !evidence.submit,
            "interval saturation is distinguishable from a real overlapping command");
    }
    {
        Fixture f(true);
        const auto viewport=std::make_shared<NativeCameraViewport>();
        PrivateCameraResources::UploadWriteEvidence evidence;
        const auto upload=[&](size_t offset,size_t bytes) {
            return f.r.cpu_upload({42,f.buffer,offset,0x100000+4096+offset,std::span(f.bytes).first(bytes),
                {},viewport},nullptr,&evidence);
        };
        for(size_t i=0;i<151;++i) f.r.gpu_write(f.buffer,3*((i*43)%151),1);
        check(upload(768,4096),"stock write saturation preserves a distant viewport interval");
        for(size_t i=0;i<151;++i) check(!upload(3*i,1) && evidence.write_bytes &&
            evidence.write_begin<=4096+3*i && evidence.write_begin+evidence.write_bytes>4096+3*i,
            "interval compaction never loses any actual write");
        f.r.gpu_write(f.buffer,769,1);
        check(!upload(768,4096),"a newly overlapping stock writer remains a hazard after compaction");
        f.r.gpu_write(f.buffer,VK_WHOLE_SIZE,1);
        check(!upload(1024,16) && evidence.cause==PrivateCameraResources::TaintChange::Unbounded,
            "an unknown footprint still retires the complete allocation");
    }
    {
        Fixture f(true);
        const auto viewport=std::make_shared<NativeCameraViewport>();
        PrivateCameraResources::UploadWriteEvidence evidence;
        const auto upload=[&] {
            return f.r.cpu_upload({42,f.buffer,768,0x100000+4096+768,f.bytes,{},viewport},nullptr,&evidence);
        };
        const auto a=h<VkBuffer>(313),b=h<VkBuffer>(314);
        const auto add=[&](VkBuffer writer) {
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size=4096;info.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            f.r.buffer(writer,info);f.r.bind_memory(writer,f.memory,4096+768);
            f.r.gpu_write(writer,0,VK_WHOLE_SIZE);
        };
        check(upload() && f.resolve(),"initial stock viewport before heap reuse");
        add(a);
        check(!f.resolve() && !upload() && evidence.origin.resource_generation,"first active buffer writer");
        const auto first=evidence.origin.resource_generation;
        add(b);f.r.destroy_buffer(a);
        check(!upload() && evidence.origin.resource_generation && evidence.origin.resource_generation!=first,
            "a second live alias survives destroy");
        f.r.destroy_buffer(b);
        check(!f.resolve() && upload() && f.resolve(),"only a fresh CPU upload after both writers retire is visible");
        add(a);
        check(!upload() && evidence.origin.resource_generation!=first,"handle reuse gets a distinct write lifetime");
        add(a);f.r.destroy_buffer(a);
        check(!upload(),"missing destruction of the original generation leaves an unbounded hazard");
    }
    for(bool below:{false,true}) for(bool overlap:{false,true}) for(bool linear:{false,true}) {
        Fixture f(true);
        f.r.configure_image_aliasing({VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO},1024);
        const auto handle=h<VkImage>(220);
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType=VK_IMAGE_TYPE_2D;image.format=VK_FORMAT_R8G8B8A8_UNORM;image.extent={4,4,1};
        image.mipLevels=image.arrayLayers=1;image.samples=VK_SAMPLE_COUNT_1_BIT;
        image.tiling=linear ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
        image.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const auto viewport=std::make_shared<NativeCameraViewport>();
        PrivateCameraResources::UploadWriteEvidence e;
        const auto upload=[&] {return f.r.cpu_upload({42,f.buffer,768,0x100000+4096+768,f.bytes,{},viewport},nullptr,&e);};
        const auto slice=f.r.current_buffer_slice(f.buffer,768,f.bytes.size());
        check(slice && upload() && f.resolve(),"alias test starts with a verified B28");
        const auto offset=below ? slice->memory_offset-64+overlap : slice->memory_offset+slice->size-overlap;
        f.r.image(handle,image);f.r.bind_image_memory(handle,f.memory,offset,64);
        PrivateCameraResources::StockImageConflict c;
        if(linear && !overlap) {
            check(f.resolve() && f.r.stock_excludes_image_aliases(*slice,&c) && !c.reason && upload(),
                "linear neighbors share padding without invalidating a viewport");
        } else {
            check(!f.resolve() && !f.r.stock_excludes_image_aliases(*slice,&c) && !upload() &&
                c.binding.offset==offset && c.binding.size==64 && c.binding.tiling==image.tiling &&
                e.image_binding.offset==offset && e.image_binding.size==64 && e.image_binding.tiling==image.tiling &&
                (!linear || (c.image_begin==offset && c.image_end==offset+64)),
                "one real byte, or an optimal-image page, still blocks both B28 and B44");
        }
    }
    for(bool stock:{false,true}) {
        Fixture f(stock);
        f.r.configure_image_aliasing({VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO},1024);
        const auto a=h<VkImage>(220),b=h<VkImage>(221);
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType=VK_IMAGE_TYPE_2D;image.format=VK_FORMAT_R8G8B8A8_UNORM;image.extent={4,4,1};
        image.mipLevels=image.arrayLayers=1;image.samples=VK_SAMPLE_COUNT_1_BIT;
        image.tiling=VK_IMAGE_TILING_OPTIMAL;image.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        f.r.image(a,image);f.r.image(b,image);
        const auto viewport=std::make_shared<NativeCameraViewport>();
        PrivateCameraResources::UploadWriteEvidence evidence;
        const auto upload=[&] {return f.r.cpu_upload({42,f.buffer,768,0x100000+4096+768,f.bytes,{},viewport},nullptr,&evidence);};
        f.r.bind_image_memory(a,f.memory,9216,64);
        check(upload() && f.resolve() && (!stock || (evidence.generation && evidence.begin==4096+768)) &&
            evidence.image_lifetime.expired(),"disjoint viewport publishes an address, not a conflict");
        for(unsigned i=0;i<300;++i) {
            const auto other=h<VkImage>(100000+i);
            f.r.image(other,image);f.r.bind_image_memory(other,f.memory,9216,64);
        }
        const auto slice=f.r.current_buffer_slice(f.buffer,768,f.bytes.size());
        check(slice && f.r.stock_excludes_image_aliases(*slice) && upload(),
            "a texture heap with more than 256 live bindings retains disjoint matrix evidence");
        f.r.bind_image_memory(b,f.memory,8960,64);
        PrivateCameraResources::StockImageConflict conflict;
        check(!f.resolve() && !upload() && !f.r.stock_excludes_image_aliases(*slice,&conflict) &&
            conflict.reason && conflict.image_generation && conflict.image_begin<=8960 && conflict.image_end>=9024 &&
            conflict.allocation_generation==slice->allocation_generation && conflict.extent.width==4,
            "an image sharing a granularity page still taints the viewport");
        const auto first=evidence.image_lifetime;
        if(stock) {
            check(!first.expired() && evidence.origin.resource_generation==conflict.image_generation &&
                !upload() && !first.owner_before(evidence.image_lifetime) && !evidence.image_lifetime.owner_before(first),
                "a repeated conflict identifies the exact same image binding");
        } else check(first.expired(),"non-stock uploads do not train pacing");
        f.r.destroy_image(b);
        check(first.expired() && f.r.stock_excludes_image_aliases(*slice,&conflict) && !conflict.reason && !conflict.image_generation,
            "retiring the image also retires the conflict diagnostic");
        check(!f.resolve() && upload() && f.resolve(),"destroy retires only the alias, never resurrects its pre-bind snapshot");
        f.r.image(b,image);f.r.bind_image_memory(b,f.memory,8960,64);
        check(!upload() && evidence.image_lifetime.expired()!=stock && first.expired(),"handle reuse cannot revive the old conflict");
        f.r.gpu_write(f.buffer,4090,16);
        check(!upload() && evidence.image_lifetime.expired(),"a buffer write cannot train image conflict pacing");
        f.r.destroy_image(b);
        check(!f.resolve() && !upload(),"image retirement does not retire a live overlapping buffer hazard");
    }
    mapping_and_alias_tests();
    std::cout << "Private resource lifetimes, offsets, immutable CPU provenance and alias tests passed\n";
}

// Keep the large resource fixtures off the main test driver's stack.
static void mapping_and_alias_tests() {
    {
        auto resources=std::make_unique<PrivateCameraResources>();
        resources->enable_stock_sample_filter(2);
        std::array<std::thread,6> workers;
        unsigned updates{};
        for(size_t n=0;n<workers.size();++n) workers[n]=std::thread([&,n] {
            const auto memory=h<VkDeviceMemory>(2000+n);
            VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocation.allocationSize=4096;
            resources->memory(memory,allocation);
            for(unsigned i=0;i<256;++i) {
                auto owner=resources->lock();
                resources->mapped(memory,0,VK_WHOLE_SIZE,0x100000+n*4096,owner);
                {
                    auto callback=resources->lock();
                    ++updates;
                }
                resources->before_unmap(memory,nullptr,nullptr,owner);
                resources->unmapped(memory,owner);
                check(owner.owns_lock(),"driver map transaction retains its lock");
            }
            resources->free_memory(memory);
        });
        for(auto& worker:workers) worker.join();
        check(resources->healthy() && updates==workers.size()*256,"contended maps with recursive callbacks");
    }
    {
        Fixture f;
        constexpr uintptr_t address=0x100000+4096+768;
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize=65536;
        // Grow both the allocation table and the live mapping index. Removing
        // non-tail entries must not lose the moved handle or leave dead nodes.
        for(uintptr_t i=1;i<=512;++i) {
            auto memory=h<VkDeviceMemory>(1000+i);
            f.r.memory(memory,alloc);
            f.r.mapped(memory,0,VK_WHOLE_SIZE,0x100000+i*65536);
        }
        f.r.unmapped(f.memory);
        f.r.mapped(f.memory,0,VK_WHOLE_SIZE,0x100000);
        f.r.free_memory(h<VkDeviceMemory>(1003)); // moves the fixture mapping
        for(uintptr_t i=1;i<=512;++i) {
            const auto memory=h<VkDeviceMemory>(1000+i);
            if(i%2) f.r.unmapped(memory);
            else f.r.free_memory(memory);
        }
        check(f.upload() && f.resolve(),"moved mapping accepts a fresh producer");
        f.r.cpu_write_pointer(address,1);
        check(!f.resolve(),"an overlapping write still finds the moved mapping");
        check(f.upload(),"refresh after overlapping write");
        f.r.unmapped(f.memory);
        f.r.cpu_write_pointer(address,1);
        check(f.resolve() && !f.upload(),"retired pointer cannot invalidate or publish a snapshot");
        f.r.mapped(f.memory,0,VK_WHOLE_SIZE,0x100000);
        f.r.mapped(f.memory,0,VK_WHOLE_SIZE,0x100000);
        f.r.free_memory(f.memory);
        f.r.memory(f.memory,alloc);
        f.r.cpu_write_pointer(address,1);
        check(f.r.healthy() && !f.resolve() && !f.upload(),"reusing a freed handle never inherits the old map");
    }
    {
        Fixture f; check(f.upload(), "first version"); const auto first = f.resolve();
        check(f.upload(768, 43), "new producer write"); const auto second = f.resolve();
        check(second && second->generation.contents != first->generation.contents && second->producer == 43,
            "contents have independent generations");
        f.r.mapped(f.memory, 0, VK_WHOLE_SIZE, 0x200000);
        check(!f.upload(), "stale mapped pointer not accepted after address change");
    }
    {
        Fixture f; check(f.upload(), "alias fixture");
        const auto alias = h<VkBuffer>(10);
        VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; b.size = 8192; b.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        f.r.buffer(alias, b); f.r.bind_memory(alias, f.memory, 4096);
        f.r.gpu_write(alias, 768, 4096);
        check(!f.resolve() && !f.upload(), "GPU writes invalidate every overlapping memory alias");
    }
    {
        Fixture f; check(f.upload(), "copy fixture");
        const auto dst = h<VkDescriptorSet>(10);
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        a.descriptorPool = f.pool; a.descriptorSetCount = 1; a.pSetLayouts = &f.layout; f.r.allocated(a, std::span(&dst, 1));
        VkCopyDescriptorSet c{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET}; c.srcSet = f.set; c.dstSet = dst;
        c.srcBinding = c.dstBinding = 53; c.descriptorCount = 2;
        f.r.updated({}, std::span(&c, 1));
        f.r.bind(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, f.pipeline, 0, std::span(&dst, 1), f.offsets);
        check(!!f.resolve(), "descriptor copies preserve source buffer and exact range");
        c.srcBinding = 1; c.dstArrayElement = 1; c.descriptorCount = 1;
        f.r.updated({}, std::span(&c, 1));
        f.r.bind(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, f.pipeline, 0, std::span(&dst, 1), f.offsets);
        check(!f.resolve(), "copying undefined descriptor does not fabricate initialized camera");
    }
    {
        Fixture f;
        f.r.buffer_write(f.cmd,f.buffer,768,4096);
        f.r.end(f.cmd,VK_SUCCESS);
        auto recorded=f.r.recorded_camera_commands(f.cmd);
        check(recorded && recorded->buffer_writes.size()==1 && recorded->buffer_writes[0].resource,
            "buffer write records owned resource identity rather than a submit-time lookup");
        const auto& write=*recorded->buffer_writes[0].resource;
        check(write.memory_offset==4096+768 && write.offset==768 && write.size==4096,"aliased write allocation interval");
        VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};s.commandBufferCount=1;s.pCommandBuffers=&f.cmd;
        auto submission=f.r.prepare_submission(h<VkQueue>(300),0,{&s,1},{});
        check(submission && submission->recordings_current && submission->execution_order.size()==1 &&
            submission->execution_order[0].kind==PrivateCameraResources::Submission::Execution::Kind::BufferWrite,
            "buffer mutation participates in the flattened ORIGINAL submission");
        f.r.reset_command(f.cmd);
        check(f.r.healthy(),"reset charges back buffer-write recording budget");
    }
    {
        ImageFixture f;
        f.info.flags=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        f.info.format=VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
        f.r.image(f.images[0],f.info);
        f.r.bind_image_memory(f.images[0],f.memory,0,1024*1024);
        f.vi.image=f.images[0];f.vi.format=VK_FORMAT_R32_UINT;
        f.r.image_view(f.views[0],f.vi);
        f.vi.format=f.info.format;f.r.image_view(f.views[1],f.vi);
        const auto storage=f.r.image_slice(f.views[0]),sampled=f.r.image_slice(f.views[1]);
        const auto barrier=f.r.image_slice(f.images[0],f.vi.subresourceRange);
        check(storage && sampled && barrier && storage->format==VK_FORMAT_R32_UINT &&
            sampled->format==f.info.format && barrier->format==f.info.format &&
            storage->storage_format==f.info.format && sampled->storage_format==f.info.format &&
            barrier->storage_format==f.info.format && storage->image_generation==sampled->image_generation &&
            storage->view_generation!=sampled->view_generation,
            "storage/sampled view encodings differ without changing the underlying image identity");
        f.r.destroy_image_view(f.views[0]);
        check(!f.r.image_slice(f.views[0]) && !!f.r.image_slice(f.views[1]),
            "shared image identity does not erase independent view lifetimes");
    }
}
