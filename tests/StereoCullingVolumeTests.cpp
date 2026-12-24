#include "common/StereoCullingVolume.hpp"
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
using namespace detroitvr::stereo;
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)
Matrix4 save(const glm::mat4& m) { Matrix4 a; std::memcpy(a.data(),glm::value_ptr(m),64); return a; }
int main() {
    StereoCullingVolume c; CHECK(c.visible_sphere({0,0,0},1));
    // Two disjoint boxes: the point must be visible to EITHER eye, not both.
    auto left=glm::translate(glm::mat4{1},glm::vec3{2,0,0});
    auto right=glm::translate(glm::mat4{1},glm::vec3{-2,0,0});
    CHECK(c.prepare({save(left),save(right)}));
    CHECK(c.visible_sphere({-2,0,.5f},0)); CHECK(c.visible_sphere({2,0,.5f},0));
    CHECK(!c.visible_sphere({0,0,.5f},0)); CHECK(!c.visible_sphere({2,0,-.1f},0));
    CHECK(c.visible_aabb({1.9f,-.1f,.1f},{2.1f,.1f,.2f}));
    CHECK(!c.visible_aabb({-.1f,-.1f,.1f},{.1f,.1f,.2f}));
    CHECK(c.visible_sphere({3.1f,0,.5f},.2f)); CHECK(c.visible_sphere({0,0,.5f},-1));
    glm::mat4 p{0}; p[0][0]=1; p[1][1]=-1.2f; p[2][3]=-1; p[3][2]=.1f;
    CHECK(c.prepare({save(p),save(p)})); // infinite reversed Z + inverted Y
    CHECK(c.visible_sphere({0,0,-1000000},0)); CHECK(!c.visible_sphere({0,0,-.05f},0));
    CHECK(!c.visible_sphere({0,0,1},0)); CHECK(!c.visible_sphere({30,0,-1},0));
    CHECK(c.visible_sphere({0,0,-.1f},0));
    // Compare point classification against homogeneous clipping for rotated,
    // off-center eyes. No hand-written left/right sign assumptions.
    p[2][0]=.13f; p[2][1]=-.07f;
    const glm::mat4 vp[2]{p*glm::rotate(glm::mat4{1},.6f,glm::vec3{0,1,0}),
        p*glm::translate(glm::mat4{1},glm::vec3{-.064f,0,0})};
    CHECK(c.prepare({save(vp[0]),save(vp[1])}));
    for(int x=-20;x<20;++x) for(int y=-10;y<10;++y) for(int z=-20;z<0;++z) {
        glm::vec4 point{x*.21f,y*.17f,z*.15f,1}; bool visible=false;
        for(const auto& eye:vp) { const auto q=eye*point;
            visible |= q.x>=-q.w && q.x<=q.w && q.y>=-q.w && q.y<=q.w && q.z>=0 && q.z<=q.w;
        }
        CHECK(c.visible_sphere({point.x,point.y,point.z},0)==visible);
    }
    auto bad=save(p); bad[3]=std::numeric_limits<float>::quiet_NaN();
    CHECK(!c.prepare({bad,save(p)}) && !c.ready()); CHECK(c.visible_sphere({0,0,1},0));
    std::cout << "Stereo culling union tests passed (16000 homogeneous-clip comparisons); not native culling admission\n";
}
