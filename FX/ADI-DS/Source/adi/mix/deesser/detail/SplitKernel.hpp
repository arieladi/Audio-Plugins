// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <span>
namespace adi::mix::deesser::detail {
int kernelSize(float) noexcept;
void makeKernel(float rate, float highPassLog2, std::span<float> output) noexcept;
}
