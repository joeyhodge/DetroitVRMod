#include "engine/PrivateCameraSourceFrame.hpp"
#include "engine/PrivateNativeCameraFrame.hpp"
#include "engine/PrivateNativeCameraObserver.hpp"
#include "fixtures/NativeCullingInputFixture.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr;
using namespace detroitvr::stereo;
namespace {
using Bytes = std::vector<std::byte>;
void require(bool condition, const char* message) {
    if (!condition) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}
Matrix4 save(const glm::mat4& m) { Matrix4 a; std::memcpy(a.data(), glm::value_ptr(m), 64); return a; }
void put(Bytes& b, size_t offset, const glm::mat4& m) { std::memcpy(b.data() + offset, glm::value_ptr(m), 64); }
glm::mat4 get(std::span<const std::byte> b, size_t offset) {
    Matrix4 m; std::memcpy(m.data(), b.data() + offset, 64); return glm::make_mat4(m.data());
}
bool matrix_near(const glm::mat4& a, const glm::mat4& b) {
    for (int c{}; c < 4; ++c) for (int r{}; r < 4; ++r)
        if (!std::isfinite(a[c][r]) || !std::isfinite(b[c][r]) || std::abs(a[c][r] - b[c][r]) > .0003f) return false;
    return true;
}
CameraRenderPose pose() {
    CameraRenderPose p;
    p.session_epoch = 1; p.space_epoch = 2; p.sequence = 19; p.display_time = 1000000000;
    p.flags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
    for (unsigned eye{}; eye < 2; ++eye) {
        p.views[eye] = {XR_TYPE_VIEW};
        p.views[eye].pose = {{0, std::sin(.05f), 0, std::cos(.05f)}, {eye ? .032f : -.032f, 0, .1f}};
        p.views[eye].fov = {-.9f, .8f, .85f, -.7f};
        p.relative_poses[eye] = p.views[eye].pose;
    }
    return p;
}
Bytes packet() {
    Bytes b(kQuanticCameraPacketSize);
    const uint32_t frame = 23444; std::memcpy(b.data() + 0x28, &frame, 4);
    const auto v = glm::inverse(glm::translate(glm::mat4{1}, {11.7f, 1.5f, .5f}) *
        glm::rotate(glm::mat4{1}, .4f, glm::vec3{0,1,0}));
    const auto pv = glm::inverse(glm::translate(glm::mat4{1}, {11.6f, 1.5f, .5f}) *
        glm::rotate(glm::mat4{1}, .38f, glm::vec3{0,1,0}));
    glm::mat4 p{0}; p[0][0] = 1.428f; p[1][1] = 2.539f; p[2][3] = -1; p[3][2] = .1f;
    auto jp = p; jp[2][0] = -.0004f; jp[2][1] = -.0007f;
    auto pjp = p; pjp[2][0] = .0002f; pjp[2][1] = -.0003f;
    for (const auto& [offset, m] : std::array<std::pair<size_t, glm::mat4>, 15>{{
        {0x50,p}, {0x110,jp}, {0x190,p}, {0x210,pjp}, {0x290,v}, {0x350,pv},
        {0x3d0,glm::mat4{1}}, {0x410,p*v}, {0x490,p*pv}, {0x510,glm::inverse(v)},
        {0x590,glm::inverse(p*v)}, {0x610,jp*v}, {0x690,glm::inverse(jp*v)}, {0x710,pjp*pv}, {0x2d0,glm::mat4{0}}
    }}) put(b, offset, m);
    return b;
}
Bytes pass(const Bytes& b, bool jittered) {
    Bytes result(4096, std::byte{0xcd});
    const std::pair<size_t,size_t> copies[]{{0,jittered ? 0x610U : 0x410U}, {64,0x410}, {128,0x290},
        {192,0x510}, {256,0x110}, {640,jittered ? 0x710U : 0x490U}, {704,0x490}, {768,0x350},
        {896,0x210}, {1280,jittered ? 0x110U : 0x50U}, {1408,0x50}, {1536,jittered ? 0x690U : 0x590U}};
    for (const auto [to, from] : copies) put(result, to, get(b, from));
    put(result, 832, glm::inverse(get(b, 0x350))); put(result, 448, glm::mat4{0});
    const auto iv = get(b,0x510); auto dir = iv[2]; dir.w = 0;
    std::memcpy(result.data()+1664, glm::value_ptr(dir), 16);
    std::memcpy(result.data()+1696, glm::value_ptr(iv[3]), 16);
    return result;
}
Bytes table(const Bytes& b) {
    Bytes result(15*400, std::byte{0xcd});
    for (unsigned i{}; i < 2; ++i) {
        put(result,i*400,get(b,i ? 0x410 : 0x610)); put(result,i*400+128,get(b,i ? 0x490 : 0x710));
        put(result,i*400+256,get(b,0x290)); put(result,i*400+320,glm::mat4{0});
    }
    return result;
}
Bytes read(const std::filesystem::path& path, size_t limit) {
    const auto size = std::filesystem::file_size(path); require(size && size <= limit, "bounded external source extent");
    std::ifstream file(path,std::ios::binary); Bytes bytes(size);
    require(static_cast<bool>(file.read(reinterpret_cast<char*>(bytes.data()), size)), "complete external snapshot"); return bytes;
}
bool safe_name(const std::string& s) {
    return !s.empty() && s.size() < 80 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string::npos;
}
template<class T> T handle(uintptr_t n) {return reinterpret_cast<T>(n);}
void native_adapter(const Bytes& b, const Bytes& vp, const Bytes& j, const Bytes& u) {
    using R=PrivateNativeCameraFrame::Result;
    const NativeCameraOwnership::Identity id{10,11,12,13,14,23444,15,16};
    auto prep=std::make_shared<NativeCameraPreparation>();prep->source=id;prep->source.selection=0;
    prep->state.display_camera=NativeDisplayCamera{0x51000000,id.frontend,52,53,54,55,56,id.camera,57,id.cpu_frame,58,300};
    auto scheduled_pose=pose();scheduled_pose.schedule=1;
    prep->sequence=17;prep->thread=18;prep->pose=std::make_shared<CameraRenderPose>(scheduled_pose);
    for(size_t n{};n<6;++n) std::memcpy(prep->state.packet_sources[n].data(),b.data()+prep->state.packet_offsets[n],64);
    auto packet=std::make_shared<NativeCameraOwnership::Packet>();packet->identity=id;
    packet->producer=19;packet->lineage=20;packet->preparation=prep;std::copy(b.begin(),b.end(),packet->bytes.begin());
    auto table=std::make_shared<NativeCameraOwnership::Table>();table->frontend=id.frontend;table->allocation=id.allocation;
    table->frame_scope=id.frame_scope;table->backend=id.backend;table->bytes=vp;
    NativeCameraOwnership::Viewports member;member.packet=packet;member.first=0;
    std::copy_n(vp.begin(),800,member.records.begin());table->members.push_back(member);
    auto queued_table=std::make_shared<NativeCameraQueue::QueuedTable>();
    queued_table->command={id.backend,21,22,23,24,25,NativeCameraQueue::viewport_opcode};
    queued_table->copy=26;queued_table->source=table;
    auto native_vp=std::make_shared<NativeCameraViewport>();native_vp->owner=queued_table;native_vp->renderer=27;native_vp->producer=28;
    const auto source=[&](QuanticCameraBufferRole role, Bytes bytes, uint64_t lineage) {
        PrivateCameraResources::CameraSource r;
        r.contract={role,0,role==QuanticCameraBufferRole::ViewportInput ? 40u : 1u,
            role==QuanticCameraBufferRole::ViewportInput ? 400u : 1728u,32};
        r.pipeline=handle<VkPipeline>(30);r.pipeline_generation=31;
        auto& s=r.source;s.generation={32,33,34,35,36};s.layout_generation=37;s.pipeline_layout_generation=41;s.recording_generation=38;
        s.producer=lineage;s.set=handle<VkDescriptorSet>(39);s.layout=handle<VkDescriptorSetLayout>(40);
        s.pipeline_layout=handle<VkPipelineLayout>(41);s.buffer=handle<VkBuffer>(42);s.offset=256;
        s.range=bytes.size();s.buffer_size=s.range+256;s.set_index=r.contract.set;s.binding=r.contract.binding;s.bytes=std::move(bytes);
        return r;
    };
    auto v=source(QuanticCameraBufferRole::ViewportInput,vp,queued_table->copy);v.source.native_viewport=native_vp;
    // Actual 3427B0 publication widens the byte and zeroes the 12-byte tail.
    for(size_t at{};at<v.source.bytes.size();at+=400) std::fill(v.source.bytes.begin()+at+385,v.source.bytes.begin()+at+400,std::byte{0});
    native_vp->upload={QuanticUploadKind::Rotating,43,43,44,42,v.source.buffer_size,256,vp.size(),vp.size(),1,256,999};
    auto queue=std::make_shared<NativeCameraQueue::Queued>();queue->command=queued_table->command;queue->command.generation=47;
    queue->command.opcode=NativeCameraQueue::packet_opcode;
    queue->copy=48;queue->packet=packet;
    auto native_pass=std::make_shared<NativeCameraPass>();native_pass->owner=queue;native_pass->packet=packet->bytes;
    native_pass->projection=QuanticPacketProjection::Jittered;
    auto p=source(QuanticCameraBufferRole::PassCamera,j,queue->copy);p.source.native_pass=native_pass;
    native_pass->upload={QuanticUploadKind::Rotating,49,49,44,42,p.source.buffer_size,256,4096,4096,1,256,1001};
    QuanticPacketSource decoded;require(decode_quantic_packet_source(b,decoded)==QuanticPacketResult::Matched,"fixture camera decode");
    PrivateNativeCameraFrame::Parameters params;params.camera_basis=save(glm::mat4{1});params.world_units_per_meter=1;
    PrivateCameraFamily previous;std::array<Matrix4,2> eyes{save(glm::mat4{1}),save(glm::mat4{1})};
    std::array<FieldOfView,2> fields{{{-.9f,.8f,-.7f,.85f},{-.9f,.8f,-.7f,.85f}}};
    require(prepare_private_camera_family(decoded.previous,eyes,fields,previous),"fixture previous-eye math");
    params.previous_eyes=previous.eyes;
    auto early=std::make_shared<NativeCameraCullingInput>();
    early->source=prep->source;early->preparation=prep->sequence;early->thread=prep->thread;
    prep->state.component=early->component=300;prep->state.settings=early->settings=400;
    early->primary_frustum=prep->source.camera+0x13a0;early->display=*prep->state.display_camera;
    early->environment={0x140000000,early->display.display,1,1.0f,1,{},save(glm::mat4{1})};
    early->culling_return=early->environment.module+0x16b829;
    early->pose=prep->pose;early->renderer_sources=prep->state.packet_sources;
    early->original_aspect=16.0f/9;early->original_vertical_fov=0.75f;
    for(auto at:{0x1c8,0x1ec,0x56c}) {const float one=1;std::memcpy(early->component_bytes.data()+at,&one,4);}
    prep->state.early_culling_input=early;
    packet->visibility=detroitvr::testfixtures::mock_native_visibility(prep,id);
    PrivateNativeCameraFrame frame;PreparedQuanticFrame out;std::array<XrFovf,2> fovs{};
    const auto begin=[&] {return frame.begin(v,prep,params,out,fovs);};
    require(begin()==R::Prepared && frame.open(),"actual native-owned viewport enters private source stream");
    require(frame.source_identity().frame_scope==12 && frame.source_identity().camera==14 &&
        frame.source_identity().backend==15 && out.identity.engine_frame==23444,"all native identities retained, not ring frames");
    require(frame.pass(p,out,fovs)==R::Prepared,"later independent native S_PASS joins the same prepared source");
    for(size_t eye{};eye<2;++eye) {
        require(matrix_near(get(out.eyes[eye].viewport,0),get(out.eyes[eye].passes[0],0)),"native generated and direct routes agree");
        require(std::equal(v.source.bytes.begin()+800,v.source.bytes.end(),out.eyes[eye].viewport.begin()+800),"other cameras untouched");
        require(std::equal(j.begin()+1712,j.end(),out.eyes[eye].passes[0].begin()+1712),"full native S_PASS tail untouched");
    }
    frame.reset();require(begin()==R::Prepared && frame.culling_plan(),"actual native entry inputs reach current culling family");
    require(frame.pass(p,out,fovs)==R::Prepared,"actual GPU preparation agrees with reserved early culling family");
    for(size_t eye{};eye<2;++eye)
        require(matrix_near(get(out.eyes[eye].passes[0],128),glm::make_mat4(frame.culling_plan()->family()->eyes[eye].view.data())),
            "direct GPU view equals the planned CPU eye without a second pose application");
    const auto original=out;const auto original_fovs=fovs;
    const auto reject_begin=[&](R expected) {
        frame.reset();require(begin()==expected && !frame.open(),"invalid native viewport rejected");
        require(out.eyes[0].viewport==original.eyes[0].viewport && out.eyes[1].passes==original.eyes[1].passes &&
            std::memcmp(fovs.data(),original_fovs.data(),sizeof(fovs))==0,"native failure leaves all outputs unchanged");
    };
    auto visibility=packet->visibility;packet->visibility.reset();
    reject_begin(R::MissingNativeVisibility);packet->visibility=visibility;
    auto pending=detroitvr::testfixtures::mock_native_visibility(prep,id,false);
    require(pending && !pending->completed(),"fixture pending visibility is not native completion");
    packet->visibility=pending;reject_begin(R::MissingNativeVisibility);packet->visibility=visibility;
    auto saved_pose=prep->pose;prep->pose.reset();reject_begin(R::MissingEarlyPose);prep->pose=saved_pose;
    prep->state.early_culling_input.reset();reject_begin(R::MissingEarlyCullingInput);prep->state.early_culling_input=early;
    const auto display=prep->state.display_camera;prep->state.display_camera.reset();
    reject_begin(R::WrongDisplayOwner);prep->state.display_camera=display;
    ++prep->state.display_camera->cpu_frame;reject_begin(R::WrongDisplayOwner);prep->state.display_camera=display;
    ++prep->state.display_camera->camera;reject_begin(R::WrongDisplayOwner);prep->state.display_camera=display;
    prep->pose=std::make_shared<CameraRenderPose>(pose());reject_begin(R::MissingEarlyPose);prep->pose=saved_pose;
    ++table->frame_scope;reject_begin(R::WrongNativeOwner);--table->frame_scope;
    ++table->backend;reject_begin(R::WrongNativeOwner);--table->backend;
    queued_table->command.opcode=NativeCameraQueue::packet_opcode;
    reject_begin(R::WrongNativeOwner);queued_table->command.opcode=NativeCameraQueue::viewport_opcode;
    table->members[0].auxiliary_camera=true;
    reject_begin(R::MissingViewportMembership);table->members[0].auxiliary_camera=false;
    ++v.source.producer;reject_begin(R::WrongNativeOwner);--v.source.producer;
    ++native_vp->upload.offset;reject_begin(R::UnverifiedUpload);--native_vp->upload.offset;
    table->members.push_back(member);reject_begin(R::AmbiguousPreparation);table->members.pop_back();
    ++early->preparation;reject_begin(R::EarlyCullingFamilyMismatch);--early->preparation;
    ++early->thread;reject_begin(R::EarlyCullingFamilyMismatch);--early->thread;
    early->renderer_sources[4][12]+=1;reject_begin(R::EarlyCullingFamilyMismatch);early->renderer_sources=prep->state.packet_sources;
    auto duplicate=std::make_shared<NativeCameraPreparation>(*prep);packet->preparation=duplicate;
    reject_begin(R::AmbiguousPreparation);packet->preparation=prep;
    prep->state.native_stereo=1;reject_begin(R::WrongNativeOwner);prep->state.native_stereo=0;
    // An equally valued camera is not an observed member of this table.
    ++prep->source.camera;++prep->state.display_camera->camera;
    reject_begin(R::MissingViewportMembership);--prep->source.camera;prep->state.display_camera=display;
    const auto reject_pass=[&](R expected) {
        frame.reset();require(begin()==R::Prepared,"new owned native frame");
        const auto before=out;
        require(frame.pass(p,out,fovs)==expected && !frame.open() && out.eyes[0].viewport==before.eyes[0].viewport &&
            out.eyes[0].passes.empty(),"bad native pass closes frame without partial output");
    };
    auto wrong_packet=std::make_shared<NativeCameraOwnership::Packet>(*packet);++wrong_packet->identity.frame_scope;
    queue->packet=wrong_packet;reject_pass(R::WrongNativeOwner);queue->packet=packet;
    queue->command.opcode=NativeCameraQueue::viewport_opcode;
    reject_pass(R::WrongNativeOwner);queue->command.opcode=NativeCameraQueue::packet_opcode;
    ++native_pass->upload.offset;reject_pass(R::UnverifiedUpload);--native_pass->upload.offset;
    native_pass->packet[0x290]^=std::byte{1};reject_pass(R::WrongNativeOwner);native_pass->packet=packet->bytes;
    native_pass->projection=QuanticPacketProjection::Unjittered;reject_pass(R::CameraPreparationFailed);
    p.source.bytes=u;frame.reset();require(begin()==R::Prepared && frame.pass(p,out,fovs)==R::Prepared,"native unjittered branch retained");
    auto retained=detroitvr::testfixtures::mock_native_visibility(prep,id);
    packet->visibility=retained;frame.reset();require(begin()==R::Prepared,"native completion retained for later commands");
    retained->reject();
    require(!frame.visibility_current() && frame.pass(p,out,fovs)==R::MissingNativeVisibility && !frame.open(),
        "poisoned queued visibility cannot be bypassed by a later pass");
    packet->visibility=visibility;require(begin()==R::Prepared,"restore separate completed fixture after rejection");
    // Address lookup can retire while queued immutable ownership remains live.
    table.reset();queued_table.reset();packet.reset();queue.reset();prep.reset();
    require(frame.preparation() && frame.preparation()->pose==saved_pose && frame.pass(p,out,fovs)==R::Prepared,
        "queued native ownership and the one early pose survive source scope exit");
    require(out.identity.pose_sequence==19,"native adapter cannot sample a later HMD pose");
    std::cout<<"Native source adapter: owned frame/queue/upload/branches connected; not draw, culling, history or final-image admission\n";
}
PreparedQuanticFrame streamed(const PrivateViewportSource& viewport, std::span<const PrivatePassSource> passes,
    const PreparedQuanticFrame& complete) {
    using Result = PrivateCameraSourceResult;
    PrivateCameraSourceStream stream;
    auto packet_copy = Bytes(viewport.append_packet.begin(), viewport.append_packet.end());
    auto table_copy = Bytes(viewport.uploaded_table.begin(), viewport.uploaded_table.end());
    auto source = viewport; source.append_packet = packet_copy; source.uploaded_table = table_copy;
    auto sample = pose();
    PreparedQuanticFrame output; std::array<XrFovf, 2> fovs{};
    require(stream.begin(source, sample, save(glm::mat4{1}), 1, CameraProjectionPolicy::PreserveAuthored,
        CameraHistoryPolicy::PreserveCaptured, nullptr, output, fovs) == Result::Prepared, "viewport needs no future pass snapshot");
    require(stream.open() && output.eyes[0].passes.empty() && output.eyes[1].passes.empty(), "viewport is partial preparation, not a completed scene");
    auto assembled = output;
    for (size_t eye{}; eye < 2; ++eye) for (const auto record : viewport.records) {
        for (const auto offset : {0, 128, 256}) require(matrix_near(get(output.eyes[eye].viewport, record*400+offset),
            get(complete.eyes[eye].viewport, record*400+offset)), "native packet prepares same viewport without a fabricated S_PASS");
    }
    std::fill(packet_copy.begin(), packet_copy.end(), std::byte{0});
    std::fill(table_copy.begin(), table_copy.end(), std::byte{0});
    ++sample.sequence; sample.flags = 0;
    for (size_t i{}; i < passes.size(); ++i) {
        require(stream.pass(passes[i], output, fovs) == Result::Prepared, "later independent pass uses owned source and latched pose");
        require(output.identity == complete.identity, "stream never resamples HMD or takes native ring parity as eye identity");
        for (size_t eye{}; eye < 2; ++eye) require(output.eyes[eye].passes.size() == 1 &&
            output.eyes[eye].passes[0] == complete.eyes[eye].passes[i], "streamed and complete direct route bytes agree");
        for (size_t eye{}; eye < 2; ++eye) assembled.eyes[eye].passes.push_back(output.eyes[eye].passes[0]);
    }
    const auto saved = output;
    auto changed = passes[0]; ++changed.identity.camera_generation;
    require(stream.pass(changed, output, fovs) == Result::InvalidIdentity && !stream.open(), "late camera epoch change closes stream");
    require(output.eyes[0].passes == saved.eyes[0].passes, "failed stream does not publish partial new bytes");
    require(stream.pass(passes[0], output, fovs) == Result::InvalidIdentity, "failure cannot silently resume the same stream");
    return assembled;
}
void external(const std::filesystem::path& root, const std::filesystem::path& output = {}) {
    if (!output.empty()) {
        require(!std::filesystem::exists(output),"NEW prepared-source output directory required");
        std::filesystem::create_directories(output);
    }
    std::ifstream frames(root/"frames.txt"); require(frames.good(), "external frame index");
    std::string name; unsigned count{};
    while (frames >> name) {
        require(++count <= 16 && safe_name(name), "bounded frame name");
        const auto dir = root/name;
        const auto source = read(dir/"packet.bin",1968), vp = read(dir/"viewport.bin",400*512);
        QuanticPacketSource decoded{};
        require(decode_quantic_packet_source(source,decoded) == QuanticPacketResult::Matched,"external packet source decoded");
        // These generation tokens are fixture-local, NOT live admission IDs.
        PrivateCameraSourceIdentity id{1,1,1,decoded.cpu_frame};
        std::vector<uint32_t> indices; std::vector<QuanticProjectionBranch> branches;
        std::ifstream index(dir/"records.txt"); require(index.good(),"external record index");
        unsigned record{}, branch{};
        std::string line,extra;
        while (std::getline(index,line)) {
            std::istringstream row(line);
            require(static_cast<bool>(row >> record >> branch) && !(row >> extra),"complete viewport branch row");
            require(indices.size() < 256 && branch < 2,"explicit external viewport branch");
            indices.push_back(record); branches.push_back(static_cast<QuanticProjectionBranch>(branch));
        }
        require(index.eof() && !indices.empty(),"complete external viewport index");
        std::ifstream pass_list(dir/"passes.txt"); require(pass_list.good(),"external pass index");
        std::vector<Bytes> packets, snapshots; std::vector<PrivatePassSource> passes;
        std::string pass_name;
        while (std::getline(pass_list,line)) {
            std::istringstream row(line);
            require(static_cast<bool>(row >> pass_name >> branch) && !(row >> extra),"complete pass branch row");
            require(packets.size() < 256 && safe_name(pass_name) && branch < 2,"bounded external pass name/branch");
            packets.push_back(read(dir/(pass_name+".packet.bin"),1968));
            snapshots.push_back(read(dir/(pass_name+".bin"),4096));
            passes.push_back({id,packets.back(),snapshots.back(),static_cast<QuanticProjectionBranch>(branch)});
        }
        require(pass_list.eof() && !passes.empty(),"complete external pass list");
        PreparedQuanticFrame out; std::array<XrFovf,2> fovs{};
        const auto result = prepare_private_camera_source_frame({id,source,vp,indices,branches}, passes,
            pose(),save(glm::mat4{1}),1,CameraProjectionPolicy::PreserveAuthored,
            CameraHistoryPolicy::PreserveCaptured,nullptr,out,fovs);
        if (result != PrivateCameraSourceResult::Prepared) std::cerr << name << " result=" << static_cast<int>(result) << '\n';
        require(result == PrivateCameraSourceResult::Prepared,"real captured native sources prepare both eyes together");
        const auto streamed_out = streamed({id,source,vp,indices,branches}, passes, out);
        require(out.identity.engine_frame == decoded.cpu_frame && out.identity.pose_sequence == pose().sequence,
            "CPU source frame and latched pose survive actual capture preparation");
        for (unsigned eye{}; eye < 2; ++eye) for (size_t i{}; i < passes.size(); ++i) {
            const auto v = get(out.eyes[eye].passes[i],128);
            require(matrix_near(v,get(out.eyes[eye].viewport,indices[0]*400+256)),"all real sources share the private eye view");
            const auto local = glm::translate(glm::mat4{1},{eye ? .032f : -.032f,0,.1f}) *
                glm::rotate(glm::mat4{1},.1f,glm::vec3{0,1,0});
            require(matrix_near(v,glm::inverse(local)*glm::make_mat4(decoded.current.view.data())),
                "recorded camera changes by the requested head pose, not just an image offset");
            require(std::equal(out.eyes[eye].passes[i].begin()+1712,out.eyes[eye].passes[i].end(),snapshots[i].begin()+1712),
                "actual full pass tail retained");
        }
        if (!output.empty()) {
            for (unsigned eye{}; eye < 2; ++eye) {
                const auto target=output/name/(eye ? "right" : "left"); std::filesystem::create_directories(target);
                const auto write=[&](const std::string& name,const Bytes& bytes) {
                    std::ofstream file(target/name,std::ios::binary);
                    require(static_cast<bool>(file.write(reinterpret_cast<const char*>(bytes.data()),bytes.size())),"complete prepared output write");
                };
                write("viewport.bin",streamed_out.eyes[eye].viewport);
                write("pass-000.bin",streamed_out.eyes[eye].passes[0]);
                require(indices.size()==2 && indices[0]==0 && indices[1]==1,"GPU fixture uses explicit observed first record pair");
                std::ofstream branch_file(target/"viewport-branches.txt");
                branch_file << static_cast<int>(branches[0]) << '\n' << static_cast<int>(branches[1]) << '\n';
                require(branch_file.good(),"complete GPU branch metadata");
            }
        }
        std::cout << name << " cpu_frame=" << decoded.cpu_frame << " passes=" << passes.size()
            << " both_routes_prepared=1 streamed_viewport_first=1 live_stereo_proven=0\n";
    }
    require(frames.eof() && count,"complete nonempty external frame index");
}
}

int main(int argc,char** argv) {
    using Result = PrivateCameraSourceResult;
    const auto b = packet(), vp = table(b), j = pass(b,true), u = pass(b,false);
    native_adapter(b,vp,j,u);
    const auto original_b = b, original_vp = vp, original_j = j, original_u = u;
    const PrivateCameraSourceIdentity id{0x1000,3,7,23444};
    const std::array<uint32_t,2> indices{0,1};
    const std::array<QuanticProjectionBranch,2> branches{QuanticProjectionBranch::Jittered,QuanticProjectionBranch::Unjittered};
    auto pass_packet = b; pass_packet[0x20] = std::byte{0xab};
    PrivateViewportSource viewport{id,b,vp,indices,branches};
    std::array<PrivatePassSource,2> passes{{{id,pass_packet,j,branches[0]},{id,pass_packet,u,branches[1]}}};
    PreparedQuanticFrame out; std::array<XrFovf,2> fovs{}; auto sample = pose();
    const auto prepare = [&] { return prepare_private_camera_source_frame(viewport,passes,sample,save(glm::mat4{1}),1,
        CameraProjectionPolicy::PreserveAuthored,CameraHistoryPolicy::PreserveCaptured,nullptr,out,fovs); };
    require(prepare() == Result::Prepared,"native sources connect to private two-eye preparation");
    require(out.identity.engine_frame == id.cpu_frame && out.identity.pose_sequence == sample.sequence,"CPU frame not native upload frame");
    require(!matrix_near(get(out.eyes[0].viewport,0),get(out.eyes[1].viewport,0)),"distinct eye cameras");
    for (const auto& eye : out.eyes) {
        require(matrix_near(get(eye.viewport,0),get(eye.passes[0],0)) && matrix_near(get(eye.viewport,400),get(eye.passes[1],0)),
            "all generated and direct current projections agree");
    }
    const auto saved = out; const auto saved_fovs = fovs;
    streamed(viewport, passes, saved);
    auto reject = [&](Result expected,const char* message) {
        require(prepare() == expected && out.eyes[0].viewport == saved.eyes[0].viewport &&
            out.eyes[1].passes == saved.eyes[1].passes &&
            std::memcmp(fovs.data(),saved_fovs.data(),sizeof(fovs)) == 0,message);
    };
    passes[1].identity.cpu_frame += 2; reject(Result::WrongFrame,"native GPU frame +2 must not select another eye"); passes[1].identity=id;
    passes[1].identity.generation++; reject(Result::InvalidIdentity,"arena generation reuse is not same source"); passes[1].identity=id;
    passes[1].identity.frontend++; reject(Result::InvalidIdentity,"same matrices from another frontend are not ownership"); passes[1].identity=id;
    passes[1].identity.camera_generation++; reject(Result::InvalidIdentity,"camera cut rejects mixed family"); passes[1].identity=id;
    auto bad=b; bad[0x28]=std::byte{0}; passes[1].writer_packet=bad;
    reject(Result::WrongFrame,"packet CPU frame checked independently of metadata"); passes[1].writer_packet=pass_packet;
    bad=b; bad[0x4b]=std::byte{1}; passes[1].writer_packet=bad;
    reject(Result::UnverifiedPass,"source matching never admits a dirty native writer output"); passes[1].writer_packet=pass_packet;
    auto changed=u; put(changed,0,glm::mat4{1}); passes[1].uploaded_pass=changed;
    reject(Result::UnverifiedPass,"one corrupt direct pass rejects entire family"); passes[1].uploaded_pass=u;
    passes[1].branch=branches[0]; reject(Result::UnverifiedPass,"producer branch is checked not guessed"); passes[1].branch=branches[1];
    sample.flags=0; reject(Result::CameraPreparationFailed,"invalid HMD tracking cannot prepare a frame"); sample=pose();
    require(b==original_b && vp==original_vp && j==original_j && u==original_u,"engine sources untouched");
    if (argc==2 || argc==3) external(argv[1],argc==3 ? std::filesystem::path(argv[2]) : std::filesystem::path{});
    else require(argc==1,"usage: SourceFrameTests [EXTERNAL_FIXTURE_DIRECTORY [NEW_PREPARED_OUTPUT]]");
    std::cout << "Private CPU-source frame, branch and pose connection tests passed\n";
}
