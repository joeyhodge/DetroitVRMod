#include "common/UiQuadLayout.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {
using namespace detroitvr::ui;
void require(bool value, const char* why) {
    if (!value) { std::cerr << "FAILED: " << why << '\n'; std::exit(1); }
}
QuadEye eye(float x = 0, float y = 0, float z = -2) {
    return {{{1,0,0,0, 0,1,0,0, 0,0,1,0, x,y,z,1}}, {1,1,1,1}};
}
bool inside(float width, float aspect, float safe, const std::array<QuadEye, 2>& eyes) {
    for (const auto& e : eyes) for (int x : {-1,1}) for (int y : {-1,1}) {
        const auto& m = e.quad_to_eye;
        const double vx = m[12]+.5*width*(x*m[0]+y*m[4]/aspect);
        const double vy = m[13]+.5*width*(x*m[1]+y*m[5]/aspect);
        const double depth = -m[14]-.5*width*(x*m[2]+y*m[6]/aspect);
        if (depth < 1e-4 || vx < -depth*e.bounds.left_tangent*safe ||
            vx > depth*e.bounds.right_tangent*safe || vy < -depth*e.bounds.down_tangent*safe ||
            vy > depth*e.bounds.up_tangent*safe) return false;
    }
    return true;
}
}

int main() {
    std::array<QuadEye,2> eyes{eye(),eye()};
    auto width = fit_stereo_quad_width(10, 16.f/9, .8f, eyes);
    require(std::abs(width-3.2f)<1e-5f && inside(width,16.f/9,.8f,eyes), "symmetric full-corner fit");
    eyes[1].bounds.left_tangent = .2f;
    width = fit_stereo_quad_width(10,16.f/9,.8f,eyes);
    require(std::abs(width-.64f)<1e-5f && inside(width,16.f/9,.8f,eyes), "narrow asymmetric side, not summed FOV");
    eyes={eye(.032f),eye(-.032f)};
    width=fit_stereo_quad_width(10,16.f/9,.8f,eyes);
    require(std::abs(width-3.136f)<1e-5f && inside(width,16.f/9,.8f,eyes), "IPD participates in clipping");
    eyes={eye(0,.6f),eye(0,.6f)};
    width=fit_stereo_quad_width(10,1,.8f,eyes);
    require(std::abs(width-2)<1e-5f && inside(width,1,.8f,eyes), "vertical panel offset participates in clipping");
    for (float angle : {-.6f,-.25f,0.f,.25f,.6f}) {
        eyes={eye(.032f,.15f),eye(-.032f,.15f)};
        for (auto& e:eyes) {
            e.quad_to_eye[0]=e.quad_to_eye[10]=std::cos(angle);
            e.quad_to_eye[2]=-std::sin(angle);e.quad_to_eye[8]=std::sin(angle);
        }
        width=fit_stereo_quad_width(10,16.f/9,.82f,eyes);
        require(width>0 && inside(width,16.f/9,.82f,eyes) && !inside(width*1.001f,16.f/9,.82f,eyes),
            "tilted panels intersect every eye plane with maximal safe width");
    }
    eyes={eye(),eye()};
    width=fit_stereo_quad_width(1,1,.8f,eyes);
    require(width<=1 && width>.999f, "never enlarge beyond requested width");
    for (unsigned bad{};bad<9;++bad) {
        eyes={eye(),eye()};float requested=2,aspect=1,safe=.8f;
        if(bad==0)requested=std::numeric_limits<float>::quiet_NaN();
        if(bad==1)aspect=0;
        if(bad==2)safe=1.1f;
        if(bad==3)eyes[1].bounds.left_tangent=0;
        if(bad==4)eyes[0].quad_to_eye[14]=1;
        if(bad==5)eyes[0].quad_to_eye[12]=4;
        if(bad==6)eyes[0].quad_to_eye[0]=2;
        if(bad==7)eyes[0].quad_to_eye[0]=-1;
        if(bad==8)eyes[0].quad_to_eye[2]=std::numeric_limits<float>::infinity();
        require(fit_stereo_quad_width(requested,aspect,safe,eyes)==0,"invalid/behind/offscreen placement fails closed");
    }
    std::cout << "Stereo quad corner fit checks passed\n";
}
