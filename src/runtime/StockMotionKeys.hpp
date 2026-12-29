#pragma once

#include "runtime/LiveControls.hpp"
#include <cmath>

namespace detroitvr {

// Only DetroitVR's controls. Do not synthesize a second gamepad or OS input.
// The render thread supplies levels. LiveControls owns edge detection across
// keyboard, controller and focus changes.
class StockMotionKeys {
    bool neutral{};
    uint32_t held{};
public:
    void reset() noexcept { neutral=false;held=0; }
    uint32_t sample(bool menu, bool center, float x,float y,float select,float back) noexcept {
        using C=LiveControls;
        if(!(std::abs(x)<=1 && std::abs(y)<=1 && select>=0 && select<=1 && back>=0 && back<=1)) {
            reset(); return 0;
        }
        if(!neutral) {
            neutral=!menu && !center && std::abs(x)<.32f && std::abs(y)<.32f && select<.3f && back<.3f;
            return 0;
        }
        uint32_t next{};
        if(menu) next|=C::Menu;
        if(center) next|=C::MotionCenter;
        if(select>((held&C::Select)?.32f:.78f)) next|=C::Select;
        if(back>((held&C::Back)?.32f:.78f)) next|=C::Back;
        // One step per excursion; moving diagonally shouldn't both change
        // rows and edit the new setting.
        constexpr uint32_t directions=C::Left|C::Right|C::Up|C::Down;
        if(std::abs(x)>.32f || std::abs(y)>.32f) {
            if(held&directions) next|=held&directions;
            else if(std::abs(x)>.68f && std::abs(x)>std::abs(y)) next|=x>0 ? C::Right : C::Left;
            else if(std::abs(y)>.68f) next|=y>0 ? C::Up : C::Down;
        }
        held=next;
        return next;
    }
};

} // namespace detroitvr
