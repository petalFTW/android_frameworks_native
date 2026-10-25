/*
 * Copyright 2021 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#define ATRACE_TAG ATRACE_TAG_GRAPHICS
#include "BlurFilter.h"
#include <algorithm>
#include <cmath>
#include <SkBlendMode.h>
#include <SkCanvas.h>
#include <SkPaint.h>
#include <SkRRect.h>
#include <SkRuntimeEffect.h>
#include <SkSize.h>
#include <SkString.h>
#include <SkSurface.h>
#include <SkTileMode.h>
#include <common/trace.h>
#include <log/log.h>

#include "RuntimeEffectManager.h"

namespace android {
namespace renderengine {
namespace skia {

const SkString kEffectSource_BlurFilter_MixEffect(R"(
    uniform shader blurredInput;
    uniform shader originalInput;
    uniform float mixFactor;

    half4 main(float2 xy) {
        return half4(mix(originalInput.eval(xy), blurredInput.eval(xy), mixFactor)).rgb1;
    }
)");

// sample the backdrop before this window stomps over it
const SkString kEffectSource_BlurFilter_RefractionEffect(R"(
    uniform shader frostedInput;
    uniform shader originalInput;
    uniform float2 center;
    uniform float2 halfSize;
    uniform float4 radii;
    uniform float strength;
    uniform float bandWidth;
    uniform float chromatic;

    half4 main(float2 xy) {
        float2 p = xy - center;
        float radius = p.y < 0.0 ? (p.x < 0.0 ? radii.x : radii.y)
                                : (p.x < 0.0 ? radii.z : radii.w);
        float2 inner = halfSize - max(radius, bandWidth);
        if (abs(p.x) <= inner.x && abs(p.y) <= inner.y) return frostedInput.eval(xy);
        float2 q = abs(p) - halfSize + radius;
        float2 outside = max(q, 0.0);
        float outsideLength = length(outside);
        float d = outsideLength + min(max(q.x, q.y), 0.0) - radius;
        // same shoulder as the glass lighting
        float u = clamp(1.0 + d / bandWidth, 0.0, 1.0);
        float rim = smoothstep(0.0, 1.0, u);
        if (rim <= 0.001) return frostedInput.eval(xy);

        // don't bend straight edges sideways, looks wonky
        float2 normal = outsideLength > 0.001 ? outside / outsideLength
                : (q.x > q.y ? float2(1.0, 0.0) : float2(0.0, 1.0));
        normal *= sign(p);
        // sidewall pull stays sane at grazing angles
        float bend = 0.6 * u / sqrt(max(1.0 - 0.64 * u * u, 0.36));
        float displacement = bend * strength;
        // chroma has its own knob
        float split = chromatic * rim;
        half4 lens = originalInput.eval(xy + normal * displacement);
        if (chromatic > 0.0) {
            lens.r = originalInput.eval(xy + normal * (displacement + split)).r;
            lens.b = originalInput.eval(xy + normal * max(displacement - split, 0.0)).b;
        }
        // no frost fetch where the rim is entirely clear
        if (rim == 1.0) return lens;
        return mix(frostedInput.eval(xy), lens, half(rim));
    }
)");

static SkMatrix getShaderTransform(const SkCanvas* canvas, const SkRect& blurRect,
                                   const float scale, const float zoomScale) {
    // 1. Apply the blur shader matrix, which scales up the blurred surface to its real size
    auto matrix = SkMatrix::Scale(scale, scale);
    // 2. Since the blurred surface has the size of the layer, we align it with the
    // top left corner of the layer position.
    matrix.postConcat(SkMatrix::Translate(blurRect.fLeft, blurRect.fTop));
    // 3. Apply the "zoom" effect as an extra scale + translate around the center of the blur.
    if (zoomScale != 1.0f) {
        matrix.postScale(zoomScale, zoomScale);
        matrix.postTranslate(
                blurRect.width() * (1 - zoomScale) / 2.0f,
                blurRect.height() * (1 - zoomScale) / 2.0f);
    }
    // 4. Finally, apply the inverse canvas matrix. The snapshot made in the BlurFilter is in the
    // original surface orientation. The inverse matrix has to be applied to align the blur
    // surface with the current orientation/position of the canvas.
    SkMatrix drawInverse;
    if (canvas != nullptr && canvas->getTotalMatrix().invert(&drawInverse)) {
        matrix.postConcat(drawInverse);
    }
    return matrix;
}

BlurFilter::BlurFilter(RuntimeEffectManager& effectManager, const float maxCrossFadeRadius)
      : mMaxCrossFadeRadius(maxCrossFadeRadius),
        mMixEffect(effectManager.mKnownEffects[kBlurFilter_MixEffect]),
        mRefractionEffect(effectManager.mKnownEffects[kBlurFilter_RefractionEffect]) {}

float BlurFilter::getMaxCrossFadeRadius() const {
    return mMaxCrossFadeRadius;
}

void BlurFilter::drawBlurRegion(SkCanvas* canvas, const SkRRect& effectRegion,
                                const uint32_t blurRadius, const float zoomScale,
                                const float blurAlpha,
                                const SkRect& blurRect, sk_sp<SkImage> blurredImage,
                                sk_sp<SkImage> input, float refractionStrength,
                                float refractionBand, float refractionChromatic) {
    SFTRACE_CALL();

    SkPaint paint;
    paint.setAlphaf(blurAlpha);

    auto blurMatrix = getShaderTransform(canvas, blurRect, kInverseInputScale, zoomScale);

    SkSamplingOptions linearSampling(SkFilterMode::kLinear, SkMipmapMode::kNone);
    const auto blurShader = blurredImage
            ? blurredImage->makeShader(SkTileMode::kMirror, SkTileMode::kMirror,
                                       linearSampling, &blurMatrix)
            : nullptr;

    if (blurRadius == 0 || blurRadius < mMaxCrossFadeRadius) {
        LOG_ALWAYS_FATAL_IF(!input);

        // For sampling Skia's API expects the inverse of what logically seems appropriate. In this
        // case you might expect the matrix to simply be the canvas matrix.
        SkMatrix inputMatrix;
        if (!canvas->getTotalMatrix().invert(&inputMatrix)) {
            ALOGE("matrix was unable to be inverted");
        }
        if (zoomScale != 1.0f) {
            inputMatrix.preTranslate(
                    blurRect.width() * (1 - zoomScale) / 2.0f,
                    blurRect.height() * (1 - zoomScale) / 2.0f);
            inputMatrix.preScale(zoomScale, zoomScale);
        }

        SkRuntimeShaderBuilder blurBuilder(mMixEffect);
        blurBuilder.child("blurredInput") = blurShader;
        blurBuilder.child("originalInput") =
                input->makeShader(SkTileMode::kMirror, SkTileMode::kMirror, linearSampling,
                                  inputMatrix);

        blurBuilder.uniform("mixFactor") = blurRadius == 0 ? 0.f : blurRadius / mMaxCrossFadeRadius;

        paint.setShader(blurRadius == 0
                                ? input->makeShader(SkTileMode::kClamp, SkTileMode::kClamp,
                                                    linearSampling, inputMatrix)
                                : blurBuilder.makeShader());
    } else {
        paint.setShader(blurShader);
    }

    if (std::isfinite(refractionStrength) && std::isfinite(refractionBand) &&
        refractionStrength > 0.f && refractionBand > 0.f && input) {
        SkMatrix inputMatrix;
        if (canvas->getTotalMatrix().invert(&inputMatrix)) {
            SkRuntimeShaderBuilder lens(mRefractionEffect);
            lens.child("frostedInput") = paint.refShader();
            lens.child("originalInput") = input->makeShader(SkTileMode::kClamp, SkTileMode::kClamp,
                                                           linearSampling, inputMatrix);
            const auto& rect = effectRegion.rect();
            lens.uniform("center") = SkV2{rect.centerX(), rect.centerY()};
            lens.uniform("halfSize") = SkV2{rect.width() * .5f, rect.height() * .5f};
            lens.uniform("radii") = SkV4{
                    effectRegion.radii(SkRRect::kUpperLeft_Corner).fX,
                    effectRegion.radii(SkRRect::kUpperRight_Corner).fX,
                    effectRegion.radii(SkRRect::kLowerLeft_Corner).fX,
                    effectRegion.radii(SkRRect::kLowerRight_Corner).fX};
            const float halfExtent = std::min(rect.width(), rect.height()) * .5f;
            lens.uniform("strength") = std::min(refractionStrength, halfExtent);
            lens.uniform("bandWidth") = std::max(.001f, std::min(refractionBand, halfExtent));
            lens.uniform("chromatic") = std::max(0.f, refractionChromatic);
            paint.setShader(lens.makeShader());
        }
    }

    if (effectRegion.isRect()) {
        if (blurAlpha == 1.0f) {
            paint.setBlendMode(SkBlendMode::kSrc);
        }
        canvas->drawRect(effectRegion.rect(), paint);
    } else {
        paint.setAntiAlias(true);
        canvas->drawRRect(effectRegion, paint);
    }
}

} // namespace skia
} // namespace renderengine
} // namespace android
