// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "../Settings.hpp"

namespace adi::mix::gate::detail {
float classicTargetGainDb(const Settings&, float detectorDb, bool previouslyOpen) noexcept;
}
