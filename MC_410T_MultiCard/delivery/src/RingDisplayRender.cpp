#include "RingDisplayRender.h"

#include <QThreadPool>
#include <future>
#include <limits>
#include <memory>
#include <type_traits>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define RING_DISPLAY_SSE2
#endif

namespace ringdisplay {

QImage renderFrame(const float *buf, int dn, double lo, double hi, const RowSpan *maskRows)
{
    if (!buf || dn <= 0) return {};
    QImage img(dn, dn, QImage::Format_Grayscale8);
    if (img.isNull()) return img;
    const double span = hi - lo;
    if (!(span > 0.0)) {
        img.fill(0);
        return img;
    }

#ifdef RING_DISPLAY_SSE2
    const __m128d vlo = _mm_set1_pd(lo);
    const __m128d vspan = _mm_set1_pd(span);
    const __m128d vzero = _mm_setzero_pd();
    const __m128d vone = _mm_set1_pd(1.0);
    const __m128d v255 = _mm_set1_pd(255.0);
    const __m128d absMask = _mm_castsi128_pd(_mm_set1_epi64x(std::numeric_limits<long long>::max()));
    const __m128d infVec = _mm_set1_pd(std::numeric_limits<double>::infinity());
#endif

    // The input is x-major. Tile the transpose to keep input columns
    // and output scanlines in cache.
    constexpr int kBlock = 32;
    auto *const output = img.bits();
    const auto stride = img.bytesPerLine();
    for (int x0 = 0; x0 < dn; x0 += kBlock) {
        const int xEnd = qMin(x0 + kBlock, dn);
        for (int r0 = 0; r0 < dn; r0 += kBlock) {
            const int rEnd = qMin(r0 + kBlock, dn);
            uchar *lines[kBlock];
            for (int r = r0; r < rEnd; ++r)
                lines[r - r0] = output + r * stride;
            bool tileHasMask = false;
            if (maskRows) {
                for (int r = r0; r < rEnd; ++r) {
                    const auto &row = maskRows[r];
                    if (!row.empty() && row.c0 < xEnd && row.c1 >= x0) {
                        tileHasMask = true;
                        break;
                    }
                }
            }
            const auto renderTile = [&](auto masked) {
                for (int x = x0; x < xEnd; ++x) {
                    const float *col = buf + static_cast<size_t>(x) * dn;
                    int r = r0;
#ifdef RING_DISPLAY_SSE2
                    for (; r + 1 < rEnd; r += 2) {
                        const auto twoFloats = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(col + r));
                        __m128d v = _mm_cvtps_pd(_mm_castsi128_ps(twoFloats));
                        if constexpr (decltype(masked)::value) {
                            const auto keep = _mm_set_epi64x(-static_cast<long long>(!maskRows[r + 1].covers(x)),
                                                            -static_cast<long long>(!maskRows[r].covers(x)));
                            v = _mm_and_pd(v, _mm_castsi128_pd(keep));
                        }
                        const __m128d fin = _mm_cmplt_pd(_mm_and_pd(v, absMask), infVec);
                        __m128d t = _mm_div_pd(_mm_sub_pd(v, vlo), vspan);
                        t = _mm_and_pd(t, fin);
                        // The second operand wins for NaN and signed-zero ties.
                        t = _mm_max_pd(t, vzero);
                        t = _mm_min_pd(t, vone);
                        const __m128i pixels = _mm_cvttpd_epi32(_mm_mul_pd(t, v255));
                        lines[r - r0][x] = static_cast<uchar>(_mm_cvtsi128_si32(pixels));
                        lines[r + 1 - r0][x] = static_cast<uchar>(_mm_cvtsi128_si32(_mm_srli_si128(pixels, 4)));
                    }
                    if (r < rEnd) {
                        __m128d v = _mm_set_sd(col[r]);
                        if constexpr (decltype(masked)::value) {
                            const auto keep = _mm_set_epi64x(0, -static_cast<long long>(!maskRows[r].covers(x)));
                            v = _mm_and_pd(v, _mm_castsi128_pd(keep));
                        }
                        const __m128d fin = _mm_cmplt_sd(_mm_and_pd(v, absMask), infVec);
                        __m128d t = _mm_div_sd(_mm_sub_sd(v, vlo), vspan);
                        t = _mm_and_pd(t, fin);
                        t = _mm_max_sd(t, vzero);
                        t = _mm_min_sd(t, vone);
                        lines[r - r0][x] = static_cast<uchar>(_mm_cvttsd_si32(_mm_mul_sd(t, v255)));
                    }
#else
                    for (; r < rEnd; ++r) {
                        double v = col[r];
                        if constexpr (decltype(masked)::value) {
                            if (maskRows[r].covers(x)) v = 0.0;
                        }
                        const double t = std::isfinite(v) ? (v - lo) / span : 0.0;
                        lines[r - r0][x] = static_cast<uchar>(qBound(0.0, t, 1.0) * 255.0);
                    }
#endif
                }
            };
            if (tileHasMask)
                renderTile(std::true_type{});
            else
                renderTile(std::false_type{});
        }
    }
    return img;
}

std::array<QImage, 2> renderPair(const float *dualPlane, int dn,
                                double lo1, double hi1, double lo2, double hi2,
                                const RowSpan *maskRows, QThreadPool *auxPool)
{
    if (!dualPlane || dn <= 0) return {};
    const float *second = dualPlane + static_cast<size_t>(dn) * dn;
    const auto firstPlane = [=] { return renderFrame(dualPlane, dn, lo1, hi1, maskRows); };
    const auto secondPlane = [=] { return renderFrame(second, dn, lo2, hi2, maskRows); };
    if (!auxPool || dn < 256) return {firstPlane(), secondPlane()};

    auto promise = std::make_shared<std::promise<QImage>>();
    auto future = promise->get_future();
    try {
        auxPool->start([promise, secondPlane] {
            try {
                promise->set_value(secondPlane());
            } catch (...) {
                promise->set_exception(std::current_exception());
            }
        });
    } catch (...) {
        return {firstPlane(), secondPlane()};
    }

    try {
        auto first = firstPlane();
        return {std::move(first), future.get()};
    } catch (...) {
        // Keep the borrowed input and mask alive if plane 0 throws first.
        if (future.valid()) future.wait();
        throw;
    }
}

} // namespace ringdisplay
