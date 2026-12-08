/*
 * frame-analyzer.hpp — pure C++ frame-difference analysis core.
 * No libobs dependency; unit-testable with synthetic frames.
 *
 * A frame is NEW when the fraction of sampled pixels whose luma changed by at
 * least `pixel_threshold` exceeds `sensitivity` (a fraction, e.g. 0.05).
 * "Fraction of changed pixels" is far more robust than a raw mean difference:
 * sparse motion (a moving HUD on a mostly-static scene) still counts as a new
 * frame, while capture noise stays below the pixel threshold and never
 * registers.
 *
 * Additionally reports the vertical BAND of changed rows (changed_band_frac):
 * a new frame whose changes are confined to a narrow horizontal strip is the
 * classic signature of screen tearing / partial updates.
 */

#pragma once

#include <cstdint>
#include <vector>

namespace fsx {

enum class PixFmt {
    I420,
    NV12,
    YVYU,
    YUY2,
    UYVY,
    RGBA,
    BGRA,
    BGRX,
    Y800,
    I444,
    I422,
    Unknown,
};

/* Luma value of one pixel. RGB uses Rec.601 luma coefficients. */
inline uint8_t luma_at(const uint8_t *const *data, const uint32_t *linesize,
                       PixFmt fmt, uint32_t x, uint32_t y)
{
    switch (fmt) {
    case PixFmt::NV12:
    case PixFmt::I420:
    case PixFmt::I422:
    case PixFmt::I444:
    case PixFmt::Y800:
        return data[0][y * linesize[0] + x];
    case PixFmt::YUY2: /* Y0 U Y1 V */
    case PixFmt::YVYU: /* Y0 V Y1 U */
        return data[0][y * linesize[0] + x * 2];
    case PixFmt::UYVY: /* U Y0 V Y1 */
        return data[0][y * linesize[0] + x * 2 + 1];
    case PixFmt::BGRA:
    case PixFmt::BGRX: {
        const uint8_t *p = data[0] + y * linesize[0] + x * 4;
        return (uint8_t)((p[2] * 299u + p[1] * 587u + p[0] * 114u) / 1000u);
    }
    case PixFmt::RGBA: {
        const uint8_t *p = data[0] + y * linesize[0] + x * 4;
        return (uint8_t)((p[0] * 299u + p[1] * 587u + p[2] * 114u) / 1000u);
    }
    case PixFmt::Unknown:
    default:
        return 0;
    }
}

class FrameAnalyzer {
public:
    double process(const uint8_t *const *data, const uint32_t *linesize,
                   PixFmt fmt, uint32_t width, uint32_t height, uint32_t step,
                   uint32_t pixel_threshold, double sensitivity,
                   bool *is_new, double *changed_ratio, double *mean_diff,
                   double *changed_band_frac)
    {
        *is_new = false;
        *changed_ratio = 0.0;
        *mean_diff = 0.0;
        *changed_band_frac = 0.0;

        if (fmt == PixFmt::Unknown || width == 0 || height == 0 || step == 0)
            return 0.0;

        const uint32_t gw = (width + step - 1) / step;
        const uint32_t gh = (height + step - 1) / step;
        const size_t n = (size_t)gw * gh;

        if (!have_prev_ || prev_w_ != width || prev_h_ != height ||
            prev_step_ != step) {
            prev_.assign(n, 0);
            prev_w_ = width;
            prev_h_ = height;
            prev_step_ = step;
            have_prev_ = false; /* fresh baseline: first frame reads 0 change */
        }

        uint64_t sum = 0;
        uint64_t changed = 0;
        uint64_t cnt = 0;
        size_t idx = 0;
        uint32_t first_changed_row = 0;
        uint32_t last_changed_row = 0;
        uint32_t rows_changed = 0;

        for (uint32_t y = 0; y < height; y += step) {
            bool row_changed = false;
            for (uint32_t x = 0; x < width; x += step) {
                const uint8_t cur = luma_at(data, linesize, fmt, x, y);
                const uint8_t prev = have_prev_ ? prev_[idx] : cur;
                const uint32_t d = (cur > prev) ? (cur - prev) : (prev - cur);
                sum += d;
                if (d >= pixel_threshold) {
                    ++changed;
                    row_changed = true;
                }
                prev_[idx] = cur;
                ++cnt;
                ++idx;
            }
            if (row_changed) {
                if (rows_changed == 0)
                    first_changed_row = y / step;
                last_changed_row = y / step;
                ++rows_changed;
            }
        }

        have_prev_ = true;

        const double chg = cnt ? (double)changed / (double)cnt : 0.0;
        const double md = cnt ? (double)sum / (double)cnt : 0.0;
        const double band = rows_changed
                                ? (double)(last_changed_row -
                                           first_changed_row + 1) /
                                      (double)gh
                                : 0.0;
        *changed_ratio = chg;
        *mean_diff = md;
        *changed_band_frac = band;
        *is_new = chg > sensitivity;
        return chg;
    }

    void reset()
    {
        prev_.clear();
        have_prev_ = false;
        prev_w_ = prev_h_ = prev_step_ = 0;
    }

private:
    std::vector<uint8_t> prev_;
    uint32_t prev_w_ = 0;
    uint32_t prev_h_ = 0;
    uint32_t prev_step_ = 0;
    bool have_prev_ = false;
};

} // namespace fsx
