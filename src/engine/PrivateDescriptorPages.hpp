#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace detroitvr {

// Descriptor tables are usually dense within a binding, but unwritten slots
// must remain distinguishable from observed writes, including invalid writes.
template<class Element>
class PrivateDescriptorPages {
    static constexpr uint32_t slots = 32;
    struct Page {
        uint32_t written{};
        // Scalar bindings use only lane zero. Don't allocate and zero 31
        // unused descriptors on the render thread for every scalar write.
        Element first{};
        std::vector<Element> tail;
        void reserve_through(uint32_t slot) {
            if(slot && tail.empty()) tail.resize(slots-1);
        }
        Element& at(uint32_t slot) { return slot ? tail[slot-1] : first; }
        const Element& at(uint32_t slot) const { return slot ? tail[slot-1] : first; }
    };
    using Key = std::pair<uint32_t, uint32_t>;
    std::map<Key, Page> m_pages;
    size_t m_size{};

    template<class Visitor>
    static bool visit_page(const Key& page, const Page& data, Visitor& visitor) {
        for (auto bits=data.written; bits; bits&=bits-1) {
            const auto slot=static_cast<uint32_t>(std::countr_zero(bits));
            if (!visitor(Key{page.first,page.second*slots+slot},data.at(slot))) return false;
        }
        return true;
    }

public:
    enum class Put { Updated, NewPage, Full };

    const Element* find(Key key) const {
        const auto page=m_pages.find({key.first,key.second/slots});
        const auto slot=key.second%slots;
        return page!=m_pages.end() && (page->second.written & (uint32_t{1}<<slot))
            ? &page->second.at(slot) : nullptr;
    }
    Put put(Key key,const Element& value,bool allow_page) {
        const Key page_key{key.first,key.second/slots};
        auto page=m_pages.lower_bound(page_key);
        const bool fresh=page==m_pages.end() || page->first!=page_key;
        if (fresh) {
            if (!allow_page) return Put::Full;
            page=m_pages.try_emplace(page,page_key);
        }
        const auto slot=key.second%slots;
        const auto bit=uint32_t{1}<<slot;
        page->second.reserve_through(slot);
        page->second.at(slot)=value;
        if (!(page->second.written&bit)) ++m_size;
        page->second.written|=bit;
        return fresh ? Put::NewPage : Put::Updated;
    }
    size_t size() const { return m_size; }
    static constexpr uint32_t width=slots;
    bool has_binding(uint32_t binding) const {
        const auto p=m_pages.lower_bound({binding,0});
        return p!=m_pages.end() && p->first.first==binding;
    }
    // A Detroit material set can publish thousands of adjacent storage
    // descriptors in one write. Find each page once, preserving holes.
    template<class Make>
    bool put_range(uint32_t binding,uint32_t first,uint32_t count,size_t page_budget,Make make) {
        if(!count || count-1>UINT32_MAX-first) return false;
        auto page=m_pages.lower_bound(Key{binding,first/slots});
        for(uint32_t i=0;i<count;) {
            const auto slot=(first+i)%slots;
            const Key key{binding,(first+i)/slots};
            if(page==m_pages.end() || page->first!=key) {
                if(!page_budget) return false;
                --page_budget;
                page=m_pages.try_emplace(page,key);
            }
            const auto n=std::min(count-i,slots-slot);
            auto& p=page->second;
            const auto mask=(UINT32_MAX>>(slots-n))<<slot;
            p.reserve_through(slot+n-1);
            for(uint32_t j{};j<n;++j) p.at(slot+j)=make(i+j);
            m_size+=std::popcount(mask&~p.written);
            p.written|=mask;
            i+=n;
            ++page;
        }
        return true;
    }
    size_t page_count() const { return m_pages.size(); }
    void clear() { m_pages.clear();m_size=0; }

    template<class Visitor>
    bool visit(Visitor&& visitor) const {
        for (const auto& [key,page]:m_pages) if (!visit_page(key,page,visitor)) return false;
        return true;
    }
    template<class Visitor>
    bool visit_binding(uint32_t binding,Visitor&& visitor) const {
        for (auto page=m_pages.lower_bound({binding,0});page!=m_pages.end() && page->first.first==binding;++page)
            if (!visit_page(page->first,page->second,visitor)) return false;
        return true;
    }
    template<class Visitor>
    bool visit_required_prefix(uint32_t binding,uint32_t count,Visitor&& visitor,uint32_t& missing) const {
        auto page=m_pages.lower_bound({binding,0});
        for(uint32_t offset{},index{};offset<count;++index,++page) {
            if(page==m_pages.end() || page->first!=Key{binding,index}) {
                missing=offset;return false;
            }
            const auto n=count-offset<slots ? count-offset : slots;
            const auto holes=~page->second.written;
            const auto initialized=static_cast<uint32_t>(std::countr_zero(holes));
            const auto prefix=initialized<n ? initialized : n;
            for(uint32_t i{};i<prefix;++i)
                if(!visitor(offset+i,page->second.at(i))) return false;
            if(prefix<n) {
                missing=offset+prefix;return false;
            }
            offset+=n;
        }
        return true;
    }
    template<class Visitor>
    bool visit_dense_prefix(uint32_t binding,uint32_t count,Visitor&& visitor,uint32_t* missing=nullptr) const {
        const auto first=m_pages.lower_bound({binding,0});
        auto page=first;
        // Prove that every required slot was written before resolving any of
        // its resources. Never use one sparse slot as an initialized prefix.
        for(uint32_t offset{},index{};offset<count;++index,++page) {
            const auto n=count-offset<slots ? count-offset : slots;
            const auto mask=n==slots ? UINT32_MAX : (uint32_t{1}<<n)-1;
            const auto holes=page==m_pages.end() || page->first!=Key{binding,index}
                ? mask : mask & ~page->second.written;
            if(holes) {
                if(missing) *missing=offset+std::countr_zero(holes);
                return false;
            }
            offset+=n;
        }
        page=first;
        for(uint32_t offset{};offset<count;++page) {
            const auto n=count-offset<slots ? count-offset : slots;
            for(uint32_t i{};i<n;++i) if(!visitor(offset+i,page->second.at(i))) return false;
            offset+=n;
        }
        return true;
    }
};
}
