/* Copyright (C) 2026 petalOS; SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <limits>

namespace android::compositionengine::impl {

// RenderEngine caches a generated blur by radius within a layer. A bounded set of disjoint,
// small lens regions with that same radius uses one generated blur, not one per icon. Retain
// legacy accounting for all other requests, including ordinary blur, overlap and large regions.
template <typename Regions>
int32_t countBlurRegionRequests(const Regions& regions, int32_t width, int32_t height) {
    const auto legacyCount = static_cast<int32_t>(std::min<std::size_t>(
            regions.size(), static_cast<std::size_t>(std::numeric_limits<int32_t>::max())));
    if (legacyCount <= 10 || regions.size() > 64 || width <= 0 || height <= 0) {
        return legacyCount;
    }
    const int64_t viewportArea = static_cast<int64_t>(width) * height;
    const auto radius = regions[0].blurRadius;
    int64_t totalArea = 0;
    for (std::size_t i = 0; i < regions.size(); i++) {
        const auto& region = regions[i];
        const int64_t w = static_cast<int64_t>(region.right) - region.left;
        const int64_t h = static_cast<int64_t>(region.bottom) - region.top;
        // Lenses must sit fully inside the viewport; off-screen geometry is not a lens batch.
        if (region.left < 0 || region.top < 0 || region.right > width || region.bottom > height
                || w <= 0 || h <= 0 || w > std::max(width, height) || h > std::max(width, height)
                || region.blurRadius != radius || radius > std::min(w, h) / 2
                || !std::isfinite(region.refractionStrength) || region.refractionStrength <= 0
                || !std::isfinite(region.refractionBand) || region.refractionBand <= 0
                || !std::isfinite(region.refractionChromatic)
                || !std::isfinite(region.alpha) || region.alpha <= 0 || region.alpha > 1) {
            return legacyCount;
        }
        const int64_t area = w * h;
        if (area > viewportArea / 16 || area > viewportArea - totalArea) return legacyCount;
        totalArea += area;
        for (std::size_t j = 0; j < i; j++) {
            const auto& previous = regions[j];
            if (region.left < previous.right && region.right > previous.left
                    && region.top < previous.bottom && region.bottom > previous.top) {
                return legacyCount;
            }
        }
    }
    return 1;
}

} // namespace android::compositionengine::impl
