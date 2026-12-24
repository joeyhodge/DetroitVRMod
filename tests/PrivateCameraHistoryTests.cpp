#include "engine/PrivateCameraHistory.hpp"
#include <cstdlib>
#include <iostream>
#include <cstring>
using H=detroitvr::PrivateCameraHistory;
using L=detroitvr::PrivateCameraImageLineage;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)
H::Request request(uint32_t eye,uint64_t eye_sequence,uint64_t frame) {
    return {{1,2,3,4,5,6,1920,1080,44},eye,eye_sequence,frame,frame+100,50,1};
}
H::Completed completed(const H::Request& r,uint64_t base) {
    H::Completed c; c.context=r.context;c.eye_sequence=r.eye_sequence;
    c.output.camera={base,2,r.pose,r.engine_frame,r.eye,r.context.camera_lifetime,r.eye_state()};
    c.output.target={4,5,base,base+50,0,12};
    c.output.resource={base+50,1,0,0,0,0,L::Kind::Image,1920,1080,44,4,12,0};
    c.output.operation={1,base,4,5,6,7};c.output.version=base;c.output.visibility_dependency=base;
    for(int i=0;i<5;++i)c.resources.push_back({static_cast<H::Role>(i),base+i,1,base+i,1,0,256,base,r.eye,std::make_shared<int>(42)});
    detroitvr::stereo::Matrix4 identity{};identity[0]=identity[5]=identity[10]=identity[15]=1;
    c.matrices.view=c.matrices.inverse_view=c.matrices.projection=c.matrices.unjittered_projection=c.matrices.view_projection=c.matrices.unjittered_view_projection=identity;
    return c;
}
int main() {
    H h;auto l=request(0,1,100),r=request(1,1,101);
    auto missing_cull=l;missing_cull.culling_proof=0;CHECK(h.inspect(missing_cull).selection==H::Selection::Unavailable);
    CHECK(h.inspect(l).selection==H::Selection::ResetRequired);
    CHECK(!h.commit(l,completed(l,100),false,true));CHECK(!h.commit(l,completed(l,100),true,false));
    CHECK(h.commit(l,completed(l,100),true,true));CHECK(h.commit(r,completed(r,200),true,true));
    l=request(0,2,102);r=request(1,2,103);
    auto left=h.inspect(l);CHECK(left.selection==H::Selection::ResetRequired && left.previous->output.camera.eye==0 && !left.previous_previous);
    CHECK(left.previous->output.camera.frame==100);CHECK(h.inspect(r).previous->output.camera.frame==101);
    CHECK(!h.commit(l,completed(l,100),true,true)); // own previous allocations
    CHECK(!h.commit(l,completed(l,200),true,true)); // opposite-eye allocations
    auto incomplete=completed(l,300);incomplete.resources.pop_back();CHECK(!h.commit(l,incomplete,true,true));
    auto invisible=completed(l,300);invisible.output.visibility_dependency=0;CHECK(!h.commit(l,invisible,true,true));
    auto other_lifetime=completed(l,300);++other_lifetime.output.camera.source_generation;
    CHECK(!h.commit(l,other_lifetime,true,true));
    for(unsigned mismatch{};mismatch<6;++mismatch) {
        auto wrong=completed(l,300);auto& e=wrong.output.camera.eye_state;
        uint64_t* fields[]{&e.session,&e.space,&e.cut,&e.applied_culling,&e.history_epoch,&e.eye_sequence};
        ++*fields[mismatch];CHECK(!h.commit(l,wrong,true,true));
    }
    auto wrong_swapchain=completed(l,300);++wrong_swapchain.output.resource.swapchain_generation;
    CHECK(!h.commit(l,wrong_swapchain,true,true));
    auto unexecuted=completed(l,300);unexecuted.output.operation.execution=0;
    CHECK(!h.commit(l,unexecuted,true,true));
    auto wrong_eye=completed(l,300);wrong_eye.resources.back().eye=1;
    CHECK(!h.commit(l,wrong_eye,true,true));
    auto alias=completed(l,300);alias.resources[0].allocation=200;CHECK(!h.commit(l,alias,true,true));
    auto bad_inverse=completed(l,300);bad_inverse.matrices.inverse_view[12]=1;
    CHECK(!h.commit(l,bad_inverse,true,true));
    auto bad_product=completed(l,300);bad_product.matrices.view_projection[0]=2;
    CHECK(!h.commit(l,bad_product,true,true));
    auto singular=completed(l,300);singular.matrices.projection={};singular.matrices.view_projection={};
    CHECK(!h.commit(l,singular,true,true));
    auto bad_unjittered=completed(l,300);bad_unjittered.matrices.unjittered_projection[0]=2;
    CHECK(!h.commit(l,bad_unjittered,true,true));
    CHECK(!h.commit(l,completed(l,300),true,false)); // second same-eye matrix not initialized yet
    CHECK(h.commit(l,completed(l,300),true,true));
    const auto third=h.inspect(request(0,3,104));
    CHECK(third.selection==H::Selection::Reuse && third.previous && third.previous_previous);
    CHECK(third.previous->output.camera.frame==102 && third.previous_previous->engine_frame==100);
    CHECK(third.previous_previous->pose==200 && third.previous_previous->eye_sequence==1);
    CHECK(h.inspect(request(1,2,103)).selection==H::Selection::ResetRequired); // left never fills right's older matrices
    CHECK(h.inspect(l).selection==H::Selection::Unavailable); // duplicate completion/frame
    l=request(0,3,104);l.context.cut=7;CHECK(h.inspect(l).selection==H::Selection::ResetRequired);
    CHECK(!h.commit(l,completed(l,400),true,false));CHECK(h.commit(l,completed(l,400),true,true));
    CHECK(h.inspect(r).selection==H::Selection::Unavailable); // stale completion cannot revert a newer cut
    r=request(1,2,105);r.context.cut=7;
    CHECK(h.inspect(r).selection==H::Selection::ResetRequired); // opposite eye invalidated by cut
    l=request(0,5,108);l.context.cut=7;CHECK(h.inspect(l).selection==H::Selection::ResetRequired); // skipped eye frame
    h.invalidate();CHECK(h.inspect(l).selection==H::Selection::Unavailable);
    CHECK(!h.commit(l,completed(l,500),true,true)); // completion recorded before invalidation
    l.history_epoch=h.epoch();CHECK(h.inspect(l).selection==H::Selection::ResetRequired);
    auto unknown=l;unknown.context.camera_lifetime=0;CHECK(h.inspect(unknown).selection==H::Selection::Unavailable);
    {
        H history;
        for(uint64_t seq=1;seq<=3;++seq) for(uint32_t eye=0;eye<2;++eye) {
            auto next=request(eye,seq,100+2*(seq-1)+eye);
            const auto choice=history.inspect(next);
            CHECK(choice.selection==(seq<=2 ? H::Selection::ResetRequired : H::Selection::Reuse));
            if(seq==3) {
                CHECK(choice.previous->output.camera.frame==102+eye);
                CHECK(choice.previous_previous->engine_frame==100+eye);
            }
            auto frame=completed(next,1000+seq*100+eye*10);
            const auto translation=static_cast<float>(next.engine_frame);
            frame.matrices.view[12]=frame.matrices.view_projection[12]=frame.matrices.unjittered_view_projection[12]=translation;
            frame.matrices.inverse_view[12]=-translation;
            CHECK(history.commit(next,std::move(frame),true,seq<=2));
        }
        const auto pending=history.inspect(request(0,4,106));
        CHECK(pending.selection==H::Selection::Reuse);
        CHECK(pending.previous->matrices.view[12]==104 && pending.previous_previous->matrices.view[12]==102);
        CHECK(pending.previous_previous->matrices.inverse_view[12]==-102);
        {
            std::vector<std::byte> native(496,std::byte{0xa5}),out;
            auto crop=completed(request(0,4,106),3000).matrices.projection;
            crop[0]=crop[5]=crop[12]=crop[13]=.5f;
            auto current=pending.previous->matrices;
            current.view[12]=current.unjittered_view_projection[12]=106;
            // A wildly different jittered matrix must NOT leak into TAA's
            // unjittered space conversion (jitter has separate constants).
            current.view_projection[12]=999;
            CHECK(history.prepare_taa(request(0,4,106),current,crop,native,out));
            float previous_x{},earlier_x{};
            std::memcpy(&previous_x,out.data()+48,4);std::memcpy(&earlier_x,out.data()+112,4);
            CHECK(previous_x==-.5f && earlier_x==-1.5f);
            const auto left=out;
            CHECK(history.prepare_taa(request(1,4,107),current,crop,native,out));
            std::memcpy(&previous_x,out.data()+48,4);std::memcpy(&earlier_x,out.data()+112,4);
            CHECK(previous_x==0 && earlier_x==-1);
            CHECK(out!=left && std::equal(native.begin()+128,native.end(),out.begin()+128));
            const auto good=out;
            auto cut=request(0,4,106);++cut.context.cut;
            CHECK(!history.prepare_taa(cut,current,crop,native,out) && out==good);
            auto stale=request(0,4,106);stale.history_epoch=0;
            CHECK(!history.prepare_taa(stale,current,crop,native,out) && out==good);
            current.unjittered_view_projection[0]=2;
            CHECK(!history.prepare_taa(request(0,4,106),current,crop,native,out) && out==good);
        }
        auto skipped=request(0,5,108);
        CHECK(history.inspect(skipped).selection==H::Selection::ResetRequired);
        CHECK(history.commit(skipped,completed(skipped,2000),true,true));
        CHECK(history.inspect(request(0,6,110)).selection==H::Selection::ResetRequired);
        CHECK(!history.inspect(request(0,6,110)).previous_previous); // no transform across dropped same-eye frame
        auto cut=request(0,6,110);++cut.context.cut;
        CHECK(history.commit(cut,completed(cut,2100),true,true));
        auto other=request(1,4,111);other.context.cut=cut.context.cut;
        CHECK(!history.inspect(other).previous_previous);
    }
    {
        H cinematic;
        auto l=request(0,1,200),r=request(1,1,200);
        CHECK(cinematic.commit(l,completed(l,500),true,true));
        auto split_shot=r;++split_shot.context.cut;
        CHECK(cinematic.inspect(split_shot).selection==H::Selection::Unavailable);
        CHECK(!cinematic.commit(split_shot,completed(split_shot,600),true,true));
        CHECK(cinematic.commit(r,completed(r,600),true,true));
        auto cut=request(0,2,201);++cut.context.cut;
        CHECK(cinematic.commit(cut,completed(cut,700),true,true));
        auto cut_right=cut;cut_right.eye=1;
        const auto reset=cinematic.inspect(cut_right);
        CHECK(reset.selection==H::Selection::ResetRequired && !reset.previous && !reset.previous_previous);
        CHECK(!cinematic.commit(cut_right,completed(cut_right,800),true,false));
        CHECK(cinematic.commit(cut_right,completed(cut_right,800),true,true));
    }
    std::cout<<"Per-eye history ownership tests passed; native temporal bindings are not implied\n";
}
