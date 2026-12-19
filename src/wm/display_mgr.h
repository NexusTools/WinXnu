// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "wm/wm_protocol.h"

#include <vector>

namespace winxnu::wm {

class DisplayMgr {
public:
    DisplayMgr() = default;

    bool refresh();

    [[nodiscard]] const std::vector<DisplayInfo>& displays() const noexcept;
    [[nodiscard]] DisplayInfo primary_display() const;
    [[nodiscard]] DisplayInfo display_for_point(float x, float y) const;

private:
    std::vector<DisplayInfo> displays_;
};

} // namespace winxnu::wm
