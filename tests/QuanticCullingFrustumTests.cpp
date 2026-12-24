#include "common/QuanticCullingFrustum.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <glm/gtc/type_ptr.hpp>

using namespace detroitvr::stereo;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)
Matrix4 save(const glm::mat4& m) { Matrix4 a;std::memcpy(a.data(),glm::value_ptr(m),64);return a; }
template<class T> T load(const std::filesystem::path& path) {
    CHECK(std::filesystem::file_size(path)==sizeof(T)); T result;
    std::ifstream file(path,std::ios::binary);CHECK(file.read(reinterpret_cast<char*>(&result),sizeof(result)));
    return result;
}
int main(int argc,char** argv) {
    const auto identity=save(glm::mat4{1});
    glm::mat4 p{0};p[0][0]=1;p[1][1]=-1.2f;p[2][3]=-1;p[3][2]=.1f;p[2][0]=.13f;p[2][1]=-.07f;
    QuanticCullingFrustum f;
    CHECK(prepare_quantic_culling_frustum(save(p),identity,.1f,100,f));
    CHECK(f.values[2]==1 && f.values[3]==.1f && f.values[6]==-1 && f.values[7]==-100);
    const auto good=f.values;
    CHECK(!prepare_quantic_culling_frustum(identity,identity,.1f,100,f) && f.values==good);
    auto bad=identity;bad[0]=2;CHECK(!prepare_quantic_culling_frustum(save(p),bad,.1f,100,f));
    bad=identity;bad[0]=-1;CHECK(!prepare_quantic_culling_frustum(save(p),bad,.1f,100,f));
    CHECK(!prepare_quantic_culling_frustum(save(p),identity,0,100,f));
    CHECK(!prepare_quantic_culling_frustum(save(p),identity,1,1,f));
    CHECK(!prepare_quantic_culling_frustum(save(p),identity,.1f,std::numeric_limits<float>::infinity(),f));
    auto oblique=p;oblique[0][2]=.1f;CHECK(!prepare_quantic_culling_frustum(save(oblique),identity,.1f,100,f));
    const bool snapshot=argc==3 && std::string{argv[1]}=="--snapshot";
    CHECK(argc==1 || argc==2 || snapshot);
    if(argc==2 || snapshot) {
        size_t count{};float maximum{};
        for(const auto& entry:std::filesystem::directory_iterator(argv[snapshot?2:1])) {
            auto name=entry.path().filename().string();
            if(!name.ends_with("-input.bin")) continue;
            const auto input=load<std::array<float,34>>(entry.path());
            Matrix4 projection{},world{};
            std::copy_n(input.begin()+2,16,projection.begin());std::copy_n(input.begin()+18,16,world.begin());
            const auto expected=load<std::array<float,60>>(entry.path().parent_path()/(name.substr(0,name.size()-10)+".bin"));
            CHECK(prepare_quantic_culling_frustum(projection,world,input[0],input[1],f));
            for(size_t i{};i<60;++i) {
                const auto error=std::abs(f.values[i]-expected[i]);maximum=std::max(maximum,error);
                if(!(error<0.00003f+0.000003f*std::abs(expected[i]))) {
                    std::cerr<<name<<" field="<<i<<" cpp="<<f.values[i]<<" native="<<expected[i]<<"\n";
                    CHECK(false);
                }
            }
            ++count;
        }
        CHECK(count==(snapshot?2:16));std::cout<<(snapshot?"Native dump payloads matched: ":"Unchanged native payloads matched: ")
            <<count<<" max_abs_error="<<maximum<<"\n";
    }
    std::cout<<"Quantic native frustum preparation tests passed; no live culling changed\n";
}
