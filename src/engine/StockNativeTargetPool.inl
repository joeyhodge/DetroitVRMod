// Included in PrivateNativeCameraObserver.cpp. Simulator only. All offsets are
// relative to the already verified retail renderer. Do not change the device
// mode: allocating the bank does not establish that the world uses it.
constexpr Region target_pool_code[]{
    {0x35fe20,0x2e,"6f3a9c15aa55fbdaf7971490a3fa48ad91acc546cfcd76663aa0af698f84b451"},
    {0xbc3ec0,0x6c,"9a8b5ffb4286d7a3f99a128bec73cb2adf9eafa31ab0afc62fb15ee60dc38d89"},
    {0xbc5530,0x73,"d2afbbac825084724090205060dd760637c4c1cc6baf827a98b990a1790131c0"},
    {0x2ddec0,0x100,"223f82bd5fe24b473845c0a8b0cc0766507e75a1d0da34eb28d10696dea1a64f"},
    {0x359011,0x7a,"8ba8d64e32a496c72a6c6c87242d52de8febf8c7d499f3d8d524aa80e081e7a0"},
    {0x32cb70,0x61,"31284a581fc71b45f5f232d3e6cf1d48ca0ff6004666c5b8faf0e64c8e9adb96"},
    {0x32c730,0xbf,"dde88581a95da43b7be066d0b96b5391032aadd420964c7a228dc1ddf967c8f7"},
    {0x32c7f0,0xff,"63d3e89151bd864944cb72608cb9dd8f94415f10911cd6f321c316c9f6eb6941"},
    {0x32e6d0,0x356,"1ddcbc024ec58d1190d099e222fcf928a5a11b61d0bc5dbd0ca649bcd88d134e"},
    {0x339710,0x331,"7d2a38c8554f563fa8db93d823f3e46060102ba5c0145e3d3982c38ee4e3f91e"},
    {0x32c5b0,0x17c,"8021f40bd879fd7131d40c58ec442143d308084d2a52db1e0e15e1611b031a47"},
    {0x33bc20,0x2e3,"a141893c7c466871feadce725f50ee0884d6c67cb387de3571bb30f0d0d7c342"},
    {0x640fe0,0x11b,"92848b456aca4ba16271992051a88ec6e45791ca52bfc902576570043606d523"},
    {0x660520,0x116,"512e63a75fefe91dc4f27b89118b18e73d61508f596ba1544426bc7a3bcd7524"},
    {0x668740,0x100,"77f15c5c418de7457e53c2c7748d6996a6b54149b0b06377be6052591a4a4d13"},
    {0x668480,0xe4,"5bb7454419f02ade63bacbf91b56b5e1404134b6e9708b58e991cecea79cef4a"},
    {0x678eb0,0x1aa,"a86433bb36c8b87c0b12dfa6aa61da5530bfbc6e02879be69640417c26fd1609"},
};

struct StockTargetPool {
    using Slots=StockNativeTargets::Slots;
    uint64_t base,address;
    PrivateCameraResources* resources{};
    uint32_t width{},height{},format{};
    uint64_t device{};
    const char* reason{"bank-conflict"};
    unsigned created{};

    template<class T=uint64_t> static T at(uint64_t p) noexcept {
        T value{};
        return read(p,&value,sizeof(value)) ? value : T{};
    }
    bool matches(const Slots& expected) const noexcept {
        StockNativeTargets::Raw actual;
        return read(address+0xc30,&actual,sizeof(actual)) && actual==expected.packed();
    }
    bool replace(const Slots& expected,const Slots& next) const noexcept {
        const auto raw=next.packed();
        return matches(expected) && write_eye_field(address+0xc30,&raw,sizeof(raw));
    }
    bool texture_matches(uint64_t t) const noexcept {
        return t && at(t)==base+0x1dfe960 && at(t+0xf0)==device &&
            at<uint16_t>(t+0x78)==width && at<uint16_t>(t+0x7a)==height &&
            at<uint8_t>(t+0x7f)==2 && at<uint32_t>(t+0x124)==format && at(t+0x128);
    }
    bool inspect() noexcept {
        width=at<uint32_t>(address+0x44);
        height=at<uint32_t>(address+0x48);
        const auto primary=at(address+0xbe0), color=at(address+0xbd0);
        device=at(base+0x2a17300);
        reason="unexpected-pool";
        if(!resources || !primary || !color || !device || at<uint32_t>(base+0x2a17250)!=5 ||
           at(primary)!=base+0x1dfd0f8 || at(primary+0x40)!=device ||
           at(primary+0x50)!=color || at(base+0x1dfd0f8+0x58)!=base+0x668740) return false;
        uint32_t mode=UINT32_MAX;
        reason="device-mode";
        if(!read(device+0x1c,&mode,sizeof(mode)) || mode) return false;
        format=at<uint32_t>(color+0x124);
        reason="primary-color";
        if(!StockNativeTargets::supported(width,height) || !texture_matches(color) ||
           format!=VK_FORMAT_R16G16B16A16_SFLOAT) return false;
        reason="bank-conflict";
        return true;
    }
    bool registered(bool wrapper,uint64_t value) const noexcept {
        const auto list=address+(wrapper ? 0x20 : 0x10);
        const auto first=at(list);
        const auto count=at<uint32_t>(list+8)>>1;
        if(first && count<=8192)
            for(auto i=count;i;--i) if(at(first+8ull*(i-1))==value) return true;
        return false;
    }
    bool remove(bool wrapper,uint64_t& value) const noexcept {
        // The engine erase helpers assume the object exists, even on miss.
        if(!registered(wrapper,value)) return false;
        using Erase=void(*)(uint64_t,uint64_t*);
        reinterpret_cast<Erase>(base+(wrapper ? 0x33bcd0 : 0x33bc20))(address,&value);
        return !value;
    }
    bool allocate(uint64_t& texture,uint64_t& target,StockNativeTargets::Binding& b) noexcept {
        using MakeColor=uint64_t(*)(uint64_t,uint32_t,uint32_t,uint32_t,uint32_t,
            uint64_t,uint64_t,uint64_t,uint64_t,const uint64_t*,uint32_t,uint32_t,uint32_t,uint64_t);
        using InitSampler=void(*)(uint64_t);
        using RegisterColor=void(*)(uint64_t,uint64_t);
        using MakeWrapper=void(*)(uint64_t,uint64_t*);
        using Attach=void(*)(uint64_t,uint32_t,uint64_t,uint32_t);
        // Use the non-aliased color variant. The desktop factory can reuse
        // transient memory which cannot hold two eyes over two renderer ticks.
        uint64_t no_alias[4]{};
        reason="texture-factory";
        texture=reinterpret_cast<MakeColor>(base+0x660520)(0,width,height,2,1,0x40020002,
            base+0x1dc70c8,0,0,no_alias,0,UINT32_MAX,UINT32_MAX,0);
        if(!texture) return false;
        reinterpret_cast<InitSampler>(base+0x640fe0)(texture);
        reinterpret_cast<RegisterColor>(base+0x33bd70)(address,texture);
        reason="texture-registration";
        if(!registered(false,texture) || !texture_matches(texture) || !at(texture+0x2f0)) return false;
        reinterpret_cast<MakeWrapper>(base+0x33be90)(address,&target);
        reason="wrapper-registration";
        if(!target || !registered(true,target) || at(target)!=base+0x1dfd0f8 ||
           at(target+0x40)!=device || at(target+0x50)) return false;
        reinterpret_cast<Attach>(base+0x668740)(target,0,texture,0);
        reason="attachment";
        if(at(target+0x50)!=texture) return false;
        b.image=at(texture+0x128);
        b.view=at(target+0x90);
        if(const auto error=resources->native_eye_storage(b,width,height,format)) {
            reason=error;
            return false;
        }
        ++created;
        reason="bank-conflict";
        return true;
    }
};

// Call only the two pinned, read-only leaf selectors. The mode and table
// belong to a private scratch record, never to Detroit's active settings.
// A successful lookup still needs a real framebuffer and a world store.
void survey_stock_selectors(Observer& o,uint64_t base) {
    const std::unique_lock guard(o.target_mutex,std::try_to_lock);
    if(!guard || !o.native_targets.pool || o.checked_parities==3) return;
    const auto pool=o.native_targets.pool;
    const auto device=StockTargetPool::at(base+0x2a17300);
    uint32_t tick{};
    if(!device || !read(device+8,&tick,sizeof(tick))) return;
    const unsigned parity=tick&1;
    if(o.checked_parities&(1u<<parity)) return;
    const auto desktop=StockTargetPool::at(pool+0xbe0);
    const auto& bank=o.native_targets.slots;
    struct Scratch {
        std::array<uint64_t,0x60c0/8> renderer{};
        std::array<uint32_t,0x120c/4> settings{};
    };
    std::unique_ptr<Scratch> state(new(std::nothrow) Scratch{});
    if(!desktop || !state || !read(pool+0xc30,&state->renderer[0x6060/8],sizeof(StockNativeTargets::Raw))) return;
    state->renderer[0x6010/8]=desktop;
    state->renderer[0x2c8/8]=reinterpret_cast<uint64_t>(state->settings.data());
    using Generic=uint64_t(*)(const uint64_t*);
    using Indexed=uint64_t(*)(const uint64_t*,uint32_t,uint8_t,uint8_t);
    const auto choose=reinterpret_cast<Generic>(base+0x35fe20);
    const auto select=reinterpret_cast<Indexed>(base+0xbc3ec0);
    const auto record=state->renderer.data();
    bool world=true,aux=true,generic=true;
    for(unsigned mode=0;mode<=2;++mode) {
        state->settings[0x1208/4]=mode;
        generic &= choose(record)==(mode>=2 ? bank.targets[parity] : desktop);
        for(unsigned i=0;i<2;++i) {
            world &= select(record,i,0,0)==(mode ? bank.targets[2*i+parity] : desktop);
            aux &= select(record,i,1,static_cast<uint8_t>(i))==(mode>=2 ? bank.targets[4+i] : desktop);
        }
    }
    uint32_t after{};
    if(!read(device+8,&after,sizeof(after)) || tick!=after) return;
    o.checked_parities|=1u<<parity;
    std::ostringstream out;
    out<<"Native selectors: isolated parity="<<parity<<" indexedEyes="<<world
       <<" auxiliary="<<aux<<" genericDesktopDesktopLeft="<<generic;
    log::write(world && aux && generic ? log::Level::Info : log::Level::Warning,out.str());
}

uint64_t create_stock_pool(uint64_t pool) {
    const auto base=reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    const auto caller=reinterpret_cast<uint64_t>(_ReturnAddress())-base;
    auto& o=*active.load(std::memory_order_acquire);
    const auto result=o.target_pool_create.call<uint64_t>(pool);
    if(pool && (caller==0x32c764 || caller==0x32c76b || caller==0x32c88e || caller==0x32c895))
        o.observe([&] {
            const std::lock_guard guard(o.target_mutex);
            StockTargetPool p{base,pool,o.resources};
            const bool ok=p.inspect() && o.native_targets.build(p);
            if(ok) {
                o.checked_parities=0;
                o.resources->survey_native_targets(o.native_targets);
            }
            std::ostringstream out;
            out<<"Native targets: "<<(ok ? "published" : p.reason)<<" verified="<<p.created
               <<" extent="<<p.width<<"x"<<p.height<<" format="<<p.format
               <<" caller="<<std::hex<<caller<<" pool="<<pool<<" display=reference";
            if(ok) for(const auto& b:o.native_targets.storage)
                out<<" [image="<<b.image<<" view="<<b.view<<" memory="<<b.memory
                   <<" offset="<<b.offset<<" bytes="<<b.size<<"]";
            log::write(ok ? log::Level::Info : log::Level::Warning,out.str());
        });
    return result;
}

template<bool destroy> uint64_t retire_stock_pool(uint64_t pool) {
    auto& o=*active.load(std::memory_order_acquire);
    {
        const std::lock_guard guard(o.target_mutex);
        if(pool && o.native_targets.pool==pool) {
            StockTargetPool p{reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr)),pool};
            if(o.native_targets.retire(p)) log::write(log::Level::Info,destroy ?
                "Native targets: retired on destroy" : "Native targets: retired on resize");
            else log::write(log::Level::Warning,"Native targets: ownership changed; skipped foreign objects");
        }
    }
    return (destroy ? o.target_pool_destroy : o.target_pool_resize).call<uint64_t>(pool);
}

bool prepare_target_lab(Observer& o,uint64_t base) {
    for(auto region:target_pool_code) {
        std::vector<std::byte> bytes(region.size);
        Hash digest;
        if(!read(base+region.rva,bytes.data(),bytes.size()) || !digest.add(bytes.data(),region.size) ||
           !digest.matches(region.sha)) return false;
    }
    const auto hook=[&](uint32_t offset,auto fn,auto& dst) {
        auto h=safetyhook::InlineHook::create(reinterpret_cast<void*>(base+offset),
            reinterpret_cast<void*>(fn),safetyhook::InlineHook::StartDisabled);
        if(!h) return false;
        dst=std::move(*h);
        return true;
    };
    o.target_lab=hook(0x339710,retire_stock_pool<false>,o.target_pool_resize) &&
        hook(0x32c5b0,retire_stock_pool<true>,o.target_pool_destroy) &&
        hook(0x32cb70,create_stock_pool,o.target_pool_create);
    return o.target_lab;
}
