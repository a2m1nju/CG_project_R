#pragma once

struct EscapeMenuButton {
    float x, y, width, height;

    bool Contains(float px, float py, float padding = 0.0f) const {
        return px >= x - padding && px <= x + width + padding &&
            py >= y - padding && py <= y + height + padding;
    }
};

namespace EscapeMenuLayout {
    constexpr EscapeMenuButton Resume{430.0f, 540.0f, 420.0f, 70.0f};
    constexpr EscapeMenuButton Exit{430.0f, 635.0f, 420.0f, 70.0f};
}
