#pragma once
#include "LauncherModel.hpp"
#include <windows.h>
#include <json/json.h>
#include <map>
#include <set>
#include <span>
#include <stdexcept>

namespace detroitvr::session {
namespace fs=std::filesystem;
using desktop::Task;
using Path=fs::path;
using Wide=std::wstring;
using View=std::wstring_view;

struct Failure : std::runtime_error {
    unsigned code;
    explicit Failure(const std::string& text,unsigned status=1):std::runtime_error(text),code(status) {}
};
inline void require(bool ok,const std::string& why) { if(!ok) throw Failure(why); }
struct Handle {
    HANDLE value{};
    explicit Handle(HANDLE h=nullptr):value(h) {}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    Handle(Handle&& other) noexcept :value(other.value) { other.value=nullptr; }
    ~Handle() { close(); }
    explicit operator bool() const {return value && value!=INVALID_HANDLE_VALUE;}
    void close() {if(*this) CloseHandle(value);value=nullptr;}
};
std::string utf8(View text);
Wide widen(std::string_view text);
Wide variable(const wchar_t* name);
struct Less {
    bool operator()(View a,View b) const {
        return CompareStringOrdinal(a.data(),int(a.size()),b.data(),int(b.size()),TRUE)==CSTR_LESS_THAN;
    }
};
using Environment=std::map<Wide,Wide,Less>;
struct Request {
    desktop::Options options;
    desktop::Installation install;
    Task task=Task::Launch;
    bool ask=true,audit=false,sample=false,g2=false;
    unsigned seconds{};
    Path simulator_manifest;
    Wide expected;
    bool simulator() const {return options.runtime==3;}
    Wide label() const;
};
Request parse(std::span<const Wide> args);
Environment child_environment(const Request& req,const Path& manifest);
void configure_game(Environment& vars,const Request& req,const Path& root,const Path& run,
                    const Path& manifest,const Wide& profile,int game_scale);
Wide environment_block(const Environment& vars);

inline constexpr wchar_t game_name[]=L"DetroitBecomeHuman.exe";
inline constexpr wchar_t helper_name[]=L"layers\\DetroitVRHeadset.exe";
std::string digest(const Path& file);
std::string read_file(const Path& file,size_t limit);
void write_new(const Path& file,const std::string& text);
Json::Value json(std::string_view source);
Path find_steam(const std::vector<Path>& roots);
Path find_epic(const Path& index,const Path& journal,const Path& manual);
Path game_path(const desktop::Installation& install);
std::string identify(const Path& exe);
void check_game(const Path& exe,bool epic,bool flat);
void check_package(const Path& root);
Path runtime_manifest(const Request& req);
void check_manifest(const Path& file,int runtime);

struct GraphicsPlan {
    Path file;
    std::optional<std::string> original;
    std::optional<double> scale;
    std::optional<bool> hdr;
    std::string new_scale;
    bool sdr=false;
    bool edits() const {return sdr || !new_scale.empty();}
    void apply(const Path& run) const;
    void restore() const;
};
GraphicsPlan graphics(const Path& file,const desktop::Options& options);
class Monitor {
    int runtime,stereo;
    bool simulator_stopped{},selected{},terminal{},accepted{},paced{},taa{},checked{},warned{};
    bool lit{},dark_notice{},menu_open{};
    int menu_paint{},eye_mask{};
    desktop::GameOutput output;
    std::set<std::string_view> notices;
    unsigned long long dark_ms{},offset{};
    std::string partial,framing,size;
public:
    explicit Monitor(const Request& req):runtime(req.options.runtime),stereo(req.options.stereo) {}
    void line(std::string_view entry);
    void drain(const Path& log,bool final);
    bool stopped() const {return simulator_stopped;}
    bool confirmed() const {return selected;}
    bool failed() const {return terminal;}
    bool paired() const {return accepted;}
    void check_exit(DWORD status,const Path& folder,FILETIME start) const;
};
std::string probe(const Path& helper,const Environment& vars,bool steamvr,bool output_only);
void run_session(const Request& req,const Path& exe,const Environment& vars,const GraphicsPlan& plan,const Path& run,
                 Handle verified_image=Handle{});
int execute(const Request& req,const Path& root);
} // namespace detroitvr::session
