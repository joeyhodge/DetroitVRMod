#include "Session.hpp"
#include <iostream>
#include <objbase.h>

namespace detroitvr::session {
namespace {
struct Token {
    size_t start{};
    std::string value;
};
struct Settings {
    std::string text;
    Token hdr,scale;
    std::optional<double> percent;
};

// Only change the two tokens we own. Detroit can write unrelated values
// during the run, so replacing the whole file on exit would lose user edits.
Settings parse_settings(std::string text) {
    Settings s;
    s.text=std::move(text);
    const auto root=json(s.text);
    const auto& video=root["GRAPHIC_OPTIONS"]["VIDEO_OPTIONS"];
    require(video.isObject(),"Missing VIDEO_OPTIONS in GraphicOptions.JSON.");
    const size_t bom=s.text.starts_with("\xef\xbb\xbf") ? 3 : 0;
    auto token=[&](const Json::Value& v) {
        const size_t start=bom+v.getOffsetStart(),end=bom+v.getOffsetLimit();
        require(start<end && end<=s.text.size(),"Invalid graphics value offsets.");
        return Token{start,s.text.substr(start,end-start)};
    };
    // Reject conflicting keys in other objects too, including escaped keys.
    unsigned hdr_count=0,scale_count=0;
    const auto count=[&](auto& self,const Json::Value& node)->void {
        if(node.isObject()) {
            for(auto i=node.begin();i!=node.end();++i) {
                auto key=i.name();
                hdr_count+=!_stricmp(key.c_str(),"HDR");
                scale_count+=!_stricmp(key.c_str(),"RESOLUTION_SCALING");
                self(self,*i);
            }
        } else if(node.isArray()) for(const auto& child:node) self(self,child);
    };
    count(count,root);
    if(hdr_count) {
        const auto& v=video["HDR"];
        require(hdr_count==1 && v.isBool(),"Cannot identify a single boolean VIDEO_OPTIONS.HDR. Save graphics in Detroit first.");
        s.hdr=token(v);
        require(s.hdr.value==(v.asBool() ? "true" : "false"),"Invalid HDR value.");
    }
    const auto& scale=video["RESOLUTION_SCALING"];
    if(scale_count==1 && scale.isNumeric() && scale.asDouble()>=0.7 && scale.asDouble()<=2.0) {
        s.scale=token(scale);
        if(s.scale.value.find_first_not_of("0123456789.")==std::string::npos) s.percent=scale.asDouble();
    }
    return s;
}
Settings read_settings(const Path& path) {
    const auto attr=GetFileAttributesW(path.c_str());
    require(attr!=INVALID_FILE_ATTRIBUTES && !(attr&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)),
            "Expected a local GraphicOptions.JSON, not a link.");
    return parse_settings(read_file(path,65536));
}
void replace(const Path& file,const Settings& original,const std::string& hdr,const std::string& scale) {
    std::vector<std::pair<Token,std::string>> changes;
    if(!hdr.empty()) changes.emplace_back(original.hdr,hdr);
    if(!scale.empty()) changes.emplace_back(original.scale,scale);
    if(changes.empty()) return;
    auto staged=original.text;
    std::sort(changes.begin(),changes.end(),[](const auto& a,const auto& b){return a.first.start>b.first.start;});
    for(const auto& [token,value]:changes) {
        require(!token.value.empty(),"Graphics field no longer present.");
        staged.replace(token.start,token.value.size(),value);
    }
    GUID id{};
    wchar_t suffix[40]{};
    require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id,suffix,40),"Cannot create settings transaction.");
    const Path temp=file.wstring()+L"."+suffix+L".tmp";
    write_new(temp,staged);
    try {
        const auto check=read_settings(temp);
        require(check.text==staged && (hdr.empty() || check.hdr.value==hdr) && (scale.empty() || check.scale.value==scale),
                "Could not verify the staged graphics settings.");
        require(read_settings(file).text==original.text,"Graphics changed during setup. Retry.");
        require(ReplaceFileW(file.c_str(),temp.c_str(),nullptr,0,nullptr,nullptr)!=0,"Could not replace GraphicOptions.JSON.");
    } catch(...) {
        DeleteFileW(temp.c_str());
        throw;
    }
}
} // namespace

GraphicsPlan graphics(const Path& file,const desktop::Options& options) {
    GraphicsPlan plan;
    plan.file=file;
    if(!fs::exists(file)) {
        require(!options.temporary_sdr && !options.scene,"Run Detroit flat and save graphics settings first.");
        return plan;
    }
    auto source=read_settings(file);
    plan.scale=source.percent;
    if(!source.hdr.value.empty()) plan.hdr=source.hdr.value=="true";
    require(!options.temporary_sdr || plan.hdr.has_value(),"Missing HDR setting. Save graphics in Detroit first.");
    if(plan.hdr.value_or(false)) {
        if(!options.temporary_sdr)
            throw Failure("Detroit HDR is on. Turn it off in Detroit or use -TemporarySdr for this launch. No changes made.",
                          desktop::hdr_blocked_exit);
        plan.sdr=true;
    }
    if(options.scene) {
        require(plan.scale.has_value(),"Cannot identify one valid scene scale in GraphicOptions.JSON.");
        const std::string requested=desktop::sceneScales[options.scene];
        if(*plan.scale!=std::stoi(requested)/100.) plan.new_scale=requested.substr(0,1)+"."+requested.substr(1);
    }
    if(plan.edits()) require(!(GetFileAttributesW(file.c_str())&FILE_ATTRIBUTE_READONLY),
                             "Cannot change a read-only GraphicOptions.JSON.");
    plan.original=std::move(source.text);
    return plan;
}

void GraphicsPlan::apply(const Path& run) const {
    if(!original) {
        require(!fs::exists(file),"Graphics settings appeared during setup. Check again.");
        return;
    }
    auto current=read_settings(file);
    require(current.text==*original,"Graphics changed during setup. Check again.");
    if(!edits()) return;
    const auto backup=run/L"GraphicOptions.before.json";
    write_new(backup,*original);
    std::cout<<"Temporary graphics: leave this window open until Detroit exits. Backup: "<<utf8(backup.native())<<std::endl;
    replace(file,current,sdr ? "false" : "",new_scale);
}
void GraphicsPlan::restore() const {
    if(!edits()) return;
    auto current=read_settings(file);
    const auto previous=parse_settings(*original);
    const bool reset_scale=!new_scale.empty() && current.percent==std::stod(new_scale);
    if(!new_scale.empty() && !reset_scale)
        std::cout<<"Scene scale changed during play. Keeping the in-game value.\n";
    const bool reset_hdr=sdr && current.hdr.value=="false";
    replace(file,current,reset_hdr ? previous.hdr.value : "",reset_scale ? previous.scale.value : "");
    require(!sdr || !current.hdr.value.empty(),"HDR field disappeared. Not recreating it.");
    if(reset_hdr || reset_scale) std::cout<<"Restored temporary Detroit graphics settings.\n";
}
} // namespace detroitvr::session
