/* Copyright (C) 2026 petalOS; SPDX-License-Identifier: Apache-2.0 */
#include <compositionengine/impl/BlurRequestBudget.h>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

namespace android::compositionengine::impl {
namespace {

struct RegionRequest {
    uint32_t blurRadius = 16;
    int left, top, right, bottom;
    float alpha = 1;
    float refractionStrength = 8;
    float refractionBand = 20;
    float refractionChromatic = .5;
};

std::vector<RegionRequest> iconGrid(size_t count = 21) {
    std::vector<RegionRequest> regions;
    for (size_t i = 0; i < count; i++) {
        int x = static_cast<int>(i % 6) * 160;
        int y = static_cast<int>(i / 6) * 160;
        RegionRequest region{};
        region.left = x;
        region.top = y;
        region.right = x + 96;
        region.bottom = y + 96;
        regions.push_back(region);
    }
    return regions;
}

TEST(BlurRequestBudget, SmallDisjointSameRadiusLensesReuseOneGeneratedBlur) {
    EXPECT_EQ(1, countBlurRegionRequests(iconGrid(), 1080, 2400));
}

TEST(BlurRequestBudget, OrdinaryBlurRetainsLegacyProtection) {
    auto regions = iconGrid();
    for (auto& region : regions) region.refractionStrength = 0;
    EXPECT_EQ(21, countBlurRegionRequests(regions, 1080, 2400));
}

TEST(BlurRequestBudget, MixedRadiiAreNotBatched) {
    auto regions = iconGrid();
    regions[0].blurRadius = 24;
    EXPECT_EQ(21, countBlurRegionRequests(regions, 1080, 2400));
}

TEST(BlurRequestBudget, OverlappingRegionsRetainLegacyProtection) {
    auto regions = iconGrid();
    regions[1] = regions[0];
    EXPECT_EQ(21, countBlurRegionRequests(regions, 1080, 2400));
}

TEST(BlurRequestBudget, LargeRegionsAndInvalidGeometryAreNotBatched) {
    auto regions = iconGrid();
    regions[0].right = 1000;
    regions[0].bottom = 1000;
    EXPECT_EQ(21, countBlurRegionRequests(regions, 1080, 2400));
    regions = iconGrid();
    regions[0].right = regions[0].left;
    EXPECT_EQ(21, countBlurRegionRequests(regions, 1080, 2400));
}

TEST(BlurRequestBudget, BatchSizeAndTotalAreaAreBounded) {
    EXPECT_EQ(65, countBlurRegionRequests(iconGrid(65), 1080, 2400));
    // The 6-column grid extends past a 400px viewport, so containment rejects the batch.
    EXPECT_EQ(21, countBlurRegionRequests(iconGrid(), 400, 400));
    // Below the legacy threshold the count is untouched, batched or not.
    EXPECT_EQ(2, countBlurRegionRequests(iconGrid(2), 400, 400));
}

TEST(BlurRequestBudget, NonFiniteLensDataCannotUseTheBatchException) {
    auto regions = iconGrid();
    regions[0].refractionStrength = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(21, countBlurRegionRequests(regions, 1080, 2400));
}

} // namespace
} // namespace android::compositionengine::impl
