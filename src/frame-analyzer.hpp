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
inline uint8_t luma_at(const uint8_t *const *data, const uint32_t *linesize, PixFmt fmt, uint32_t x, uint32_t y)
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
	/* Tear analysis (motion-compensated, lagged by one frame):
     * compares the PREVIOUS frame against the CURRENT one after aligning
     * the dominant vertical shift. A torn pair shares one render frame
     * (top of N = bottom of N-1), so the aligned row-difference shows two
     * change regions separated by a near-zero band. */
	double process(const uint8_t *const *data, const uint32_t *linesize, PixFmt fmt, uint32_t width,
		       uint32_t height, uint32_t step, uint32_t pixel_threshold, double sensitivity, bool *is_new,
		       double *changed_ratio, double *mean_diff, double *changed_band_frac, double *tear_gap = nullptr,
		       double *tear_changed = nullptr, int *tear_line_row = nullptr, bool field_pairing = false,
		       bool interp_detect = false, double interp_threshold = 0.75)
	{
		interp_threshold_ = interp_threshold;
		*is_new = false;
		*changed_ratio = 0.0;
		*mean_diff = 0.0;
		*changed_band_frac = 0.0;
		if (tear_gap)
			*tear_gap = 0.0;
		if (tear_changed)
			*tear_changed = 0.0;
		if (tear_line_row)
			*tear_line_row = -1;

		if (fmt == PixFmt::Unknown || width == 0 || height == 0 || step == 0)
			return 0.0;

		const uint32_t gw = (width + step - 1) / step;
		const uint32_t gh = (height + step - 1) / step;
		const size_t n = (size_t)gw * gh;

		/* Field pairing (interlaced BOB sources): a 25/50 fps game shown
         * through a bob deinterlacer produces alternating field frames at
         * 60 Hz. Consecutive frames (field A vs field B) differ by combing
         * everywhere, so a plain prev-vs-cur compare reads the field rate
         * (60). Comparing against the frame TWO steps back instead pairs
         * like fields (A vs A) and recovers the real frame rate. */
		if (!have_prev_ || prev_w_ != width || prev_h_ != height || prev_step_ != step) {
			prev_.assign(n, 0);
			prev2_.assign(n, 0);
			prev_w_ = width;
			prev_h_ = height;
			prev_step_ = step;
			have_prev_ = false; /* fresh baseline: first frame reads 0 change */
			have_prev2_ = false;
			have_g0_ = have_g1_ = have_g2_ = false;
			interp_err_ = -1.0;
			interp_frac_ = interp_bad_ = 0.0;
			have_err1_ = have_err2_ = have_err3_ = false;
			interp_peak_ = false;
		}

		uint64_t sum = 0;
		uint64_t changed = 0;
		uint64_t cnt = 0;
		size_t idx = 0;
		uint32_t first_changed_row = 0;
		uint32_t last_changed_row = 0;
		uint32_t rows_changed = 0;
		cur_grid_.assign(n, 0);

		for (uint32_t y = 0; y < height; y += step) {
			bool row_changed = false;
			for (uint32_t x = 0; x < width; x += step) {
				const uint8_t cur = luma_at(data, linesize, fmt, x, y);
				/* Reference frame: the previous one, or - for interlaced
                 * field pairing - the one two steps back (same field
                 * parity). On the very first frame both buffers are empty
                 * and the current sample becomes its own reference. */
				const uint8_t prev =
					have_prev_ ? (field_pairing && have_prev2_ ? prev2_[idx] : prev_[idx]) : cur;
				const uint32_t d = (cur > prev) ? (cur - prev) : (prev - cur);
				sum += d;
				if (d >= pixel_threshold) {
					++changed;
					row_changed = true;
				}
				if (!field_pairing)
					prev_[idx] = cur; /* paired mode shifts after the pass */
				cur_grid_[idx] = cur;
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
		if (field_pairing) {
			/* prev_ still holds frame N-1 (not written in the loop): make it
             * the new prev2_ (frame N-2 reference for the next pass) and
             * store the current frame into prev_. */
			prev2_ = prev_;
			prev_ = cur_grid_;
			have_prev2_ = true;
		}

		/* Interpolation detection: shift the 3-frame ring and evaluate the
         * middle frame (one-frame lag). A motion-adaptive deinterlacer
         * outputs genuine game frames interleaved with blends; the blends
         * sit at the mean of their neighbours, genuine frames do not.
         * A fixed threshold cannot separate them (their fit-error ranges
         * overlap), so a genuine frame is instead detected as a LOCAL
         * MAXIMUM of the fit-error series: at 25 fps on a 60 Hz carrier
         * the genuine frames pop above the interpolated neighbours.
         * Decision lags one more frame (need the NEXT fit error to
         * confirm the peak). */
		if (interp_detect) {
			g0_ = std::move(g1_);
			g1_ = std::move(g2_);
			g2_ = cur_grid_; /* copy: tear roll below still needs it */
			have_g0_ = have_g1_;
			have_g1_ = have_g2_;
			have_g2_ = true;
			if (have_g0_ && have_g1_ && have_g2_) {
				uint64_t acc = 0;
				uint64_t bad = 0; /* samples far from the neighbour mean */
				uint64_t mov = 0; /* samples where the neighbours differ */
				uint64_t bad_mov = 0;
				for (size_t i = 0; i < n; ++i) {
					const int mid = g1_[i];
					const int avg = ((int)g0_[i] + (int)g2_[i] + 1) >> 1;
					const int d = mid > avg ? mid - avg : avg - mid;
					acc += (uint64_t)d;
					if (d > 2) {
						++bad;
						/* neighbour difference: genuine motion region */
						const int dn = g0_[i] > g2_[i] ? g0_[i] - g2_[i] : g2_[i] - g0_[i];
						if (dn > 2)
							++bad_mov;
					}
					if (g0_[i] != g2_[i])
						++mov;
				}
				interp_err_ = n ? (double)acc / (double)n : 0.0;
				/* Fraction of samples that deviate from the neighbour mean
                 * INSIDE motion regions. The plain mean is dominated by the
                 * static background, so a genuine new game frame stands out
                 * only where the neighbours actually differ. */
				interp_frac_ = mov ? (double)bad_mov / (double)mov : 0.0;
				interp_bad_ = n ? (double)bad / (double)n : 0.0;
			}
			/* Peak detection on the motion-region deviation fraction. The
             * value of the frame two steps back is now final (both
             * neighbours known). err3_ = frac[N-2], err2_ = frac[N-1],
             * err1_ = frac[N]. A genuine new game frame deviates from the
             * neighbour mean inside motion regions (high fraction); the
             * interpolated frames sit close to the mean (low fraction). */
			err3_ = err2_;
			err2_ = err1_;
			err1_ = interp_frac_;
			if (have_err2_ && have_err3_) {
				/* Candidate frame = err2_ (frame N-1): peak if strictly
                 * above both neighbours and above the noise floor. */
				interp_peak_ = (err2_ > err3_) && (err2_ >= err1_) && (err2_ > interp_threshold_);
			} else {
				interp_peak_ = false;
			}
			have_err2_ = have_err1_;
			have_err3_ = have_err2_;
			have_err1_ = true;
		}

		const double chg = cnt ? (double)changed / (double)cnt : 0.0;
		const double md = cnt ? (double)sum / (double)cnt : 0.0;
		const double band = rows_changed ? (double)(last_changed_row - first_changed_row + 1) / (double)gh
						 : 0.0;
		*changed_ratio = chg;
		*mean_diff = md;
		*changed_band_frac = band;
		if (interp_detect)
			*is_new = interp_peak_;
		else
			*is_new = chg > sensitivity;

		/* Motion-compensated tear analysis on the PREVIOUS frame (the
         * current frame is its temporal neighbour). The tear LINE is the
         * row of maximum within-frame vertical discontinuity: real tears
         * are moving discontinuities, static UI lines are not.
         * NOTE: the caller passes the tear pointers ONLY when tear
         * detection is enabled, so this expensive pass (full row
         * profiles + line scan, ~4-5 Mops at 4K60) is skipped entirely
         * in the default configuration. */
		if (have_prev_ && tear_gap && tear_changed && tear_line_row)
			analyze_tear(prev_grid_, cur_grid_, gw, gh, *tear_gap, *tear_changed, *tear_line_row);
		prev_grid_ = cur_grid_; /* roll: current becomes previous */
		return chg;
	}

	/* Last interpolation fit error (mean |mid - (left+right)/2|), or -1
     * until three frames have accumulated. Exposed for diagnostics. */
	double interp_err() const { return interp_err_; }
	double interp_frac() const { return interp_frac_; }

	void reset()
	{
		prev_.clear();
		prev2_.clear();
		cur_grid_.clear();
		prev_grid_.clear();
		g0_.clear();
		g1_.clear();
		g2_.clear();
		have_prev_ = false;
		have_prev2_ = false;
		have_g0_ = have_g1_ = have_g2_ = false;
		have_err1_ = have_err2_ = have_err3_ = false;
		interp_peak_ = false;
		interp_frac_ = interp_bad_ = 0.0;
		prev_w_ = prev_h_ = prev_step_ = 0;
	}

private:
	/* Column-averaged row profiles of the sampled grid. */
	static void row_profiles(const std::vector<uint8_t> &g, uint32_t gw, uint32_t gh, std::vector<double> &prof)
	{
		prof.assign(gh, 0.0);
		for (uint32_t y = 0; y < gh; ++y) {
			uint64_t s = 0;
			for (uint32_t x = 0; x < gw; ++x)
				s += g[(size_t)y * gw + x];
			prof[y] = static_cast<double>(s) / static_cast<double>(gw);
		}
	}

	static void analyze_tear(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, uint32_t gw, uint32_t gh,
				 double &gap, double &chg, int &line_row)
	{
		gap = 0.0;
		chg = 0.0;
		line_row = -1;
		if (gw == 0 || gh == 0 || a.size() != b.size())
			return;

		std::vector<double> pa, pb;
		row_profiles(a, gw, gh, pa);
		row_profiles(b, gw, gh, pb);

		/* Best vertical shift dy (grid rows) aligning A onto B. */
		const int D = 12;
		int best_dy = 0;
		double best_cost = 1e30;
		for (int dy = -D; dy <= D; ++dy) {
			double cost = 0.0;
			int n = 0;
			for (int y = 0; y < (int)gh; ++y) {
				const int yy = y + dy;
				if (yy < 0 || yy >= (int)gh)
					continue;
				const double d = pa[y] - pb[yy];
				cost += d < 0 ? -d : d;
				++n;
			}
			if (n && cost / n < best_cost) {
				best_cost = cost / n;
				best_dy = dy;
			}
		}

		/* Per-row aligned difference (mean over sampled columns). */
		std::vector<uint8_t> rowdiff(gh, 0);
		uint32_t changed_rows = 0;
		uint32_t first = 0;
		uint32_t last = 0;
		for (uint32_t y = 0; y < gh; ++y) {
			const int yy = (int)y + best_dy;
			if (yy < 0 || yy >= (int)gh) {
				rowdiff[y] = 255; /* out of range: treat as changed */
				if (changed_rows == 0)
					first = y;
				last = y;
				++changed_rows;
				continue;
			}
			uint64_t s = 0;
			for (uint32_t x = 0; x < gw; ++x) {
				const uint8_t av = a[(size_t)y * gw + x];
				const uint8_t bv = b[(size_t)yy * gw + x];
				const uint32_t d = av > bv ? av - bv : bv - av;
				s += d;
			}
			const uint8_t m = static_cast<uint8_t>(s / static_cast<uint64_t>(gw));
			rowdiff[y] = m;
			if (m >= 8) {
				if (changed_rows == 0)
					first = y;
				last = y;
				++changed_rows;
			}
		}

		const double chg_frac = static_cast<double>(changed_rows) / static_cast<double>(gh);
		chg = chg_frac;
		if (changed_rows < 4 || chg_frac > 0.85)
			return;

		/* Largest interior run of unchanged rows (the shared render
         * frame band) between the first and last changed rows. */
		uint32_t best_run = 0;
		uint32_t best_start = 0;
		uint32_t run = 0;
		uint32_t run_start = 0;
		for (uint32_t y = first; y <= last; ++y) {
			if (rowdiff[y] < 8) {
				if (run == 0)
					run_start = y;
				++run;
				if (run > best_run) {
					best_run = run;
					best_start = run_start;
				}
			} else {
				run = 0;
			}
		}
		gap = static_cast<double>(best_run) / static_cast<double>(gh);

		/* Tear line: row of maximum within-frame vertical discontinuity
         * (mean |row - row+1| over sampled columns). Computed on the
         * CURRENT frame's grid. */
		uint32_t best_sd = 0;
		for (uint32_t y = 0; y + 1 < gh; ++y) {
			uint64_t s = 0;
			for (uint32_t x = 0; x < gw; ++x) {
				const uint8_t v0 = b[(size_t)y * gw + x];
				const uint8_t v1 = b[(size_t)(y + 1) * gw + x];
				const uint32_t d = v0 > v1 ? v0 - v1 : v1 - v0;
				s += d;
			}
			const uint32_t m = static_cast<uint32_t>(s / gw);
			if (m > best_sd) {
				best_sd = m;
				line_row = (int)y;
			}
		}
	}

	std::vector<uint8_t> prev_;
	std::vector<uint8_t> prev2_;     /* two frames back (field pairing)     */
	std::vector<uint8_t> cur_grid_;  /* sampled grid of the current frame  */
	std::vector<uint8_t> prev_grid_; /* sampled grid of the previous frame  */
	/* Interpolation detection (motion-adaptive deinterlacers): a ring of
     * the last three sampled grids. Frame N is a genuine new game frame
     * when it does NOT fit between its neighbours (interp error high);
     * interpolated frames sit almost exactly at the neighbours' mean. */
	std::vector<uint8_t> g0_, g1_, g2_;
	bool have_g0_ = false;
	bool have_g1_ = false;
	bool have_g2_ = false;
	double interp_err_ = -1.0;                    /* fit error of the middle frame  */
	double interp_frac_ = 0.0;                    /* deviation fraction in motion    */
	double interp_bad_ = 0.0;                     /* global deviation fraction      */
	double interp_threshold_ = 0.75;              /* noise floor for peak detection  */
	double err1_ = 0.0, err2_ = 0.0, err3_ = 0.0; /* fit-error series */
	bool have_err1_ = false, have_err2_ = false, have_err3_ = false;
	bool interp_peak_ = false; /* frame N-1 was a genuine peak     */
	uint32_t prev_w_ = 0;
	uint32_t prev_h_ = 0;
	uint32_t prev_step_ = 0;
	bool have_prev_ = false;
	bool have_prev2_ = false;
};

} // namespace fsx
