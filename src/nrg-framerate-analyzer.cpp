/* nrg-framerate-analyzer.cpp — OBS Studio 64-bit video filter plugin.
 * M4: Qt-rendered FPS text overlay drawn in video_render via gs_texture.
 * v0.5.0: base-effect rendering (no more NULL-param effect spam) and
 * any-change detection (migration had a dead check: cfg_version lived in
 * defaults, so it never triggered).
 * v0.5.1: fixed migration via detect_v2 (absent from defaults); detection
 * threshold slider capped at 5% so it can never brick the measurement.
 * v0.5.2: overlay draw reverted to the proven 0.4.x path — unconditional
 * begin_pass/set_texture/draw_sprite (guarding on the begin_pass result
 * silently suppressed the whole overlay); one-shot render diagnostics.
 * v0.5.3: removed the trailing obs_source_process_filter_end() call — it
 * re-blits the unmodified input texture OVER the overlay. In 0.4.x that blit
 * was broken (NULL effect param) and only accidentally left the text visible.
 * v0.5.4: noise-floor tuning — the capture card re-digitizes every frame of
 * the 60 Hz carrier (adding A/D noise), so "any change" counted 30 fps
 * games as 60. Proven defaults for this chain (user-verified: 30 fps game
 * reads 30, 60 fps reads 60): pixel_threshold 1, sensitivity 0.05.
 * v0.6.0 (M5): overlay shows live changed-ratio (chg%) and window FPS next
 * to the stable EMA — field diagnosis without reading the log.
 * v0.7.0 (M6): FPS and frametime line graphs (configurable history length,
 * size and colors) + screen-tear detection (narrow changed-row band).
 * v0.7.1: graph captions, Y-axis value labels and live current-value corner.
 * v0.8.0: the FPS graph and the frametime graph are independently placeable
 * (own position + offset), each with a fixed axis max (FPS e.g. 60, frame
 * time in ms) and grid divisions labeled with the axis values.
 * v0.8.1: uncapped graph width/height (3840/2160); frametime graph in 3
 * divisions with 2-decimal ms labels; axis labels in a dedicated left margin.
 * v0.8.2: show/hide toggles for each graph and the win/chg/new-dup overlay
 * lines; axis labels clamped so the max value is never clipped at the edge.
 * v0.9.0: independent width/height per graph and per-surface background
 * opacity sliders (text / fps graph / frametime graph); bg color is RGB-only.
 * v0.9.1: properties grouped into collapsible sections (Detection, Text
 * overlay, Framerate graph, Frametime graph, Graph history, Tearing).
 * v0.9.2: vertical second gridlines on the framerate graph, every 30 or 60
 * frames (selectable), anchored to the newest sample.
 * v0.9.3: per-graph history length; framerate graph gets 30/60/90/120/240
 * frames (combo in its own section), frametime keeps the 30..600 slider.
 * v0.9.4: defaults updated to the tuned profile (Impact 20, sensitivity
 * 0.0005, 1 s update, 1800x150 fps graph, 900x150 ft graph, ft offset 180,
 * ft axis 100 ms, text bg 0%, fps bg 20%, offset X 10, chg/newdup hidden).
 * v0.9.5: renamed to NRG Framerate Analyzer — plugin id `nrg_framerate_analyzer`,
 * DLL/data folder `nrg-framerate-analyzer`, locale key NRGFramerateAnalyzer.Name.
 * All libobs + graphics symbols verified against OBS Studio 33.0.3 headers. */

#include <obs-module.h>
#include <graphics/graphics.h>
#include <graphics/effect.h>

#include <QImage>
#include <QPainter>
#include <QFont>
#include <QFontMetrics>
#include <QColor>
#include <QPolygonF>

#include <cstdint>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
#include <cstdio>
#include <thread>
#include <atomic>
#include <algorithm>
#include <filesystem>
#include <util/platform.h>

#include "frame-analyzer.hpp"

#define NRG_FA_VERSION "0.9.21"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("nrg-framerate-analyzer", "en-US")

/* Frame handed from the OBS video thread to the analysis worker. Only
 * plane 0 is copied (RGBA pixels or Y plane): that is all the analyzer
 * and tear diagnostics read. Copying is a plain memcpy (~1-2 ms at 4K)
 * so the render thread stays at the full frame rate even when the
 * analysis itself is slow (the PS2 full-sampling preset takes ~30 ms).
 * The worker naturally drops frames when it cannot keep up, which is
 * exactly the every-other-frame cadence that pairs interlaced fields. */
struct nrg_fa_pending_frame {
	std::vector<uint8_t> data;
	uint32_t linesize = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	video_format format = VIDEO_FORMAT_NONE;
	uint64_t timestamp = 0;
};

struct nrg_fa_filter {
	obs_source_t *context = nullptr;

	/* analysis worker (frame analysis + counting + publishing) */
	std::thread analysis_thread;
	std::mutex queue_mutex;
	std::condition_variable queue_cv;
	std::deque<nrg_fa_pending_frame> queue;
	bool analysis_stop = false;

	fsx::FrameAnalyzer analyzer;

	/* analysis settings */
	uint32_t sample_step = 3;
	double sensitivity = 0.0005;  /* fraction of sampled pixels changed */
	uint32_t pixel_threshold = 1; /* luma delta counting as changed */
	uint32_t update_interval = 1;
	bool reliability_check = true;
	bool field_pairing = false; /* interlaced BOB: compare N vs N-2    */
	bool interp_detect = false; /* motion-adaptive: genuine-frame fit  */
	double interp_threshold = 0.75;
	double interp_err_avg = 0.0;  /* last interpolation fit error (log) */
	double interp_frac_avg = 0.0; /* motion-region deviation fraction  */

	/* graph / tear settings */
	uint32_t history_len = 120;     /* frametime graph samples */
	uint32_t fps_history_len = 120; /* framerate graph samples */
	uint32_t fps_graph_w = 1800;
	uint32_t fps_graph_h = 150;
	uint32_t ft_graph_w = 900;
	uint32_t ft_graph_h = 150;
	uint32_t fps_graph_color = 0xFFFFD400; /* 0xAABBGGRR */
	uint32_t ft_graph_color = 0xFF00B4FF;
	int fps_pos = 6;
	int fps_off_x = 8;
	int fps_off_y = 8;
	int ft_pos = 6;
	int ft_off_x = 8;
	int ft_off_y = 180;
	double fps_axis_max = 60.0;
	double ft_axis_max = 100.0;
	int fps_vgrid_step = 60;          /* vertical second lines: 0=off, 30 or 60 frames */
	bool tear_detect = false;         /* BETA: unreliable on capture, opt-in only */
	double tear_threshold = 0.35;     /* legacy band param (kept)           */
	double tear_min_chg = 0.05;       /* min changed-row fraction for tear  */
	double tear_gap_threshold = 0.08; /* min shared-band gap fraction       */
	double tear_gap_drift = 2.0;      /* min tear-line movement (sampled rows) */
	bool prev_tear_pattern = false;   /* pattern existed in previous pair     */
	int prev_tear_line = -1;          /* tear line of previous pair           */
	bool tear_dump = false;           /* debug: dump candidate pairs to PGM */
	int tear_dump_left = 20;          /* capped per session                 */
	double last_tear_log = 0.0;       /* rate limit for pattern logging     */
	int tear_dump_seq = 0;

	/* analysis cost tracking (logged with the per-second fps line) */
	double proc_ms_accum = 0.0;
	unsigned proc_ms_count = 0;

	/* debug: frame-timing histogram (frame pacing diagnosis) */
	bool timing_dump = false;  /* one-shot 5s arrival-time capture  */
	bool timing_armed = false; /* capture in progress               */
	uint64_t timing_last_arrive_ns = 0;
	std::vector<double> timing_ms;           /* inter-arrival gaps (ms)           */
	static const size_t timing_target = 300; /* 5 s at 60 fps               */
	std::vector<uint8_t> prev_full_;         /* full luma of the previous frame    */
	uint32_t prev_full_w_ = 0;
	uint32_t prev_full_h_ = 0;

	/* display toggles */
	bool bypass_render = false; /* debug: pure pass-through (no GPU) */
	bool show_fps_graph = true;
	bool show_ft_graph = true;
	bool show_frametime = true; /* standalone frametime (ms) line     */
	bool show_chg = false;
	bool show_newdup = false; /* new | dup counters line            */
	bool show_tear = false;   /* standalone tear counter line       */

	/* overlay settings */
	std::string font_face = "Impact"; /* FPS stats text                */
	int font_size = 20;
	uint32_t font_flags = 0;     /* OBS_FONT_BOLD | OBS_FONT_ITALIC */
	std::string graph_font_face; /* graph captions (own font)       */
	int graph_font_size = 0;     /* 0 = fixed default 15 (no inherit) */
	uint32_t graph_font_flags = 0;
	uint32_t text_color = 0xFFFFFFFF; /* 0xAABBGGRR */
	uint32_t bg_color = 0xFF000000;   /* RGB only; alpha comes from opacity */
	int text_bg_opacity = 0;          /* 0..100 */
	int fps_bg_opacity = 20;
	int ft_bg_opacity = 50;
	int position = 0;
	int offset_x = 10;
	int offset_y = 8;

	/* video-thread state */
	uint64_t last_new_ts_ns = 0;
	uint64_t last_counted_ts_ns = 0; /* ts of the last fps-counted frame */
	bool static_mode = false;        /* no content change for a while     */
	double hold_win_fps = 0.0;       /* last real fps (held while static)  */
	uint64_t new_total = 0;
	uint64_t dup_total = 0;
	uint64_t tear_total = 0;
	uint64_t window_start_ns = 0;
	uint64_t window_new = 0;
	uint64_t window_dup = 0;
	uint64_t window_counted = 0; /* frames counted toward FPS this window */
	uint64_t window_tears = 0;
	bool first_frame = true;
	uint64_t first_ts_ns = 0;
	double last_frametime_ms = 0.0;
	double last_ft_hist = 0.0;
	double ema_fps = 0.0;
	/* Optional smoothing of the displayed corner FPS: an exponential
     * moving average over the 1 s window rate, with a configurable time
     * constant (1 s = effectively off). The raw window rate jumps by
     * ~1-2 fps between windows (frames land unevenly inside each 1 s
     * bucket), which some users find distracting. */
	double smooth_fps = 0.0;
	uint64_t last_smooth_ns = 0;
	int fps_smooth_s = 1; /* EMA time constant in seconds (1..10)  */
	std::vector<double> fps_hist;
	std::vector<double> ft_hist;
	std::vector<uint8_t> tear_hist;     /* aligned with ft_hist     */
	std::vector<uint8_t> tear_fps_hist; /* aligned with fps_hist    */

	/* metrics published to the graphics thread (guarded by mtx) */
	mutable std::mutex mtx;
	double pub_fps = 0.0;
	double pub_frametime_ms = 0.0;
	uint64_t pub_new_total = 0;
	uint64_t pub_dup_total = 0;
	uint64_t pub_tear_total = 0;
	uint64_t pub_tear_pre_ok = 0;  /* cascade: prefilter+full agree */
	uint64_t pub_tear_pre_rej = 0; /* cascade: prefilter vetoed      */
	bool pub_measured = false;
	double pub_chg = 0.0;
	double pub_win_fps = 0.0;
	std::vector<double> pub_fps_hist;
	std::vector<double> pub_ft_hist;
	std::vector<uint8_t> pub_tear_hist;
	std::vector<uint8_t> pub_tear_fps_hist;

	/* graphics-thread state: one surface per drawable element */
	struct surf_t {
		gs_texture_t *tex = nullptr;
		uint32_t w = 0;
		uint32_t h = 0;
	};
	surf_t surf_text;
	surf_t surf_fps;
	surf_t surf_ft;

	uint32_t width = 1920;
	uint32_t height = 1080;
	uint64_t last_overlay_ns = 0;
	uint64_t last_graph_ns = 0;

	/* background repaint thread: QPainter work happens off the render
     * thread so overlay painting never stalls the video pipeline */
	std::thread repaint_thread;
	std::atomic<bool> repaint_stop{false};
	std::atomic<bool> repaint_dirty{false};
	std::mutex repaint_mtx;
	QImage repaint_text_img;
	QImage repaint_fps_img;
	QImage repaint_ft_img;
	int overlay_fps = 30; /* graph refresh rate (10/30/60)   */
	int stats_fps = 4;   /* stats text refresh rate (1..30)  */
	gs_effect_t *draw_effect = nullptr;
	gs_technique_t *draw_tech = nullptr;
	gs_eparam_t *draw_image = nullptr;
	bool render_diag_done = false;
};

static inline void split_color(uint32_t c, int *r, int *g, int *b, int *a)
{
	*a = (int)((c >> 24) & 0xFF);
	*b = (int)((c >> 16) & 0xFF);
	*g = (int)((c >> 8) & 0xFF);
	*r = (int)(c & 0xFF);
}

static void nrg_fa_load_settings(nrg_fa_filter *f, obs_data_t *s)
{
	/* One-time migration of pre-0.5.1 settings. detect_v2 must NOT exist in
     * get_defaults, otherwise defaults-merge would fake the marker and this
     * would never run. Old extremes (sens>=5.0 == ">500% of samples changed")
     * classify every frame as duplicate and show fps=0.00. */
	if (obs_data_get_int(s, "detect_v2") != 1) {
		blog(LOG_INFO, "[nrg-framerate] migrating settings to v2 (any-change detection)");
		obs_data_set_double(s, "sensitivity", 0.05);
		obs_data_set_int(s, "pixel_threshold", 1);
		obs_data_set_int(s, "sample_step", 3);
		obs_data_set_int(s, "detect_v2", 1);
	}

	/* v3: proven defaults for this capture chain (user-verified: a 30 fps
     * game reads 30, a 60 fps game reads 60). Duplicated frames carry only
     * A/D noise; real content updates touch >= 5% of the samples at >= 1
     * luma delta. */
	if (obs_data_get_int(s, "detect_v3") != 1) {
		blog(LOG_INFO, "[nrg-framerate] tuning to v3 (proven 30/60 fps defaults)");
		obs_data_set_double(s, "sensitivity", 0.05);
		obs_data_set_int(s, "pixel_threshold", 1);
		obs_data_set_int(s, "detect_v3", 1);
	}

	f->sample_step = (uint32_t)obs_data_get_int(s, "sample_step");
	f->sensitivity = obs_data_get_double(s, "sensitivity");
	f->pixel_threshold = (uint32_t)obs_data_get_int(s, "pixel_threshold");
	f->update_interval = (uint32_t)obs_data_get_int(s, "update_interval");
	f->reliability_check = obs_data_get_bool(s, "reliability_check");
	f->field_pairing = obs_data_get_bool(s, "field_pairing");
	f->interp_detect = obs_data_get_bool(s, "interp_detect");
	f->interp_threshold = obs_data_get_double(s, "interp_threshold");
	f->interp_err_avg = 0.0;
	f->interp_frac_avg = 0.0;
	f->text_color = (uint32_t)obs_data_get_int(s, "text_color");
	f->bg_color = (uint32_t)obs_data_get_int(s, "bg_color");
	f->text_bg_opacity = (int)obs_data_get_int(s, "text_bg_opacity");
	f->fps_bg_opacity = (int)obs_data_get_int(s, "fps_bg_opacity");
	f->ft_bg_opacity = (int)obs_data_get_int(s, "ft_bg_opacity");
	f->position = (int)obs_data_get_int(s, "position");
	f->offset_x = (int)obs_data_get_int(s, "offset_x");
	f->offset_y = (int)obs_data_get_int(s, "offset_y");

	f->history_len = (uint32_t)obs_data_get_int(s, "history_len");
	f->fps_history_len = (uint32_t)obs_data_get_int(s, "fps_history_len");
	f->fps_graph_w = (uint32_t)obs_data_get_int(s, "fps_graph_w");
	f->fps_graph_h = (uint32_t)obs_data_get_int(s, "fps_graph_h");
	f->ft_graph_w = (uint32_t)obs_data_get_int(s, "ft_graph_w");
	f->ft_graph_h = (uint32_t)obs_data_get_int(s, "ft_graph_h");
	f->fps_graph_color = (uint32_t)obs_data_get_int(s, "fps_graph_color");
	f->ft_graph_color = (uint32_t)obs_data_get_int(s, "ft_graph_color");
	f->fps_pos = (int)obs_data_get_int(s, "fps_pos");
	f->fps_off_x = (int)obs_data_get_int(s, "fps_off_x");
	f->fps_off_y = (int)obs_data_get_int(s, "fps_off_y");
	f->ft_pos = (int)obs_data_get_int(s, "ft_pos");
	f->ft_off_x = (int)obs_data_get_int(s, "ft_off_x");
	f->ft_off_y = (int)obs_data_get_int(s, "ft_off_y");
	f->fps_axis_max = obs_data_get_double(s, "fps_axis_max");
	f->fps_vgrid_step = (int)obs_data_get_int(s, "fps_vgrid_step");
	f->ft_axis_max = obs_data_get_double(s, "ft_axis_max");
	f->tear_detect = obs_data_get_bool(s, "tear_detect");
	f->tear_threshold = obs_data_get_double(s, "tear_threshold");
	f->tear_min_chg = obs_data_get_double(s, "tear_min_chg");
	f->tear_gap_threshold = obs_data_get_double(s, "tear_gap_threshold");
	f->tear_gap_drift = obs_data_get_double(s, "tear_gap_drift");
	f->tear_dump = obs_data_get_bool(s, "tear_dump");
	f->tear_dump_left = (int)obs_data_get_int(s, "tear_dump_limit");
	f->timing_dump = obs_data_get_bool(s, "timing_dump");
	f->overlay_fps = (int)obs_data_get_int(s, "overlay_fps");
	f->stats_fps = (int)obs_data_get_int(s, "stats_fps");
	f->fps_smooth_s = (int)obs_data_get_int(s, "fps_smooth_s");
	f->bypass_render = obs_data_get_bool(s, "bypass_render");
	f->show_fps_graph = obs_data_get_bool(s, "show_fps_graph");
	f->show_ft_graph = obs_data_get_bool(s, "show_ft_graph");
	/* v0.9.8: 'win fps | frametime' line split - the window rate is
     * identical to the main FPS readout, so the legacy toggle becomes a
     * standalone frametime line with its own option. Carry the old
     * preference over. */
	if (obs_data_has_user_value(s, "show_win") && !obs_data_has_user_value(s, "show_frametime"))
		obs_data_set_bool(s, "show_frametime", obs_data_get_bool(s, "show_win"));
	f->show_frametime = obs_data_get_bool(s, "show_frametime");
	f->show_chg = obs_data_get_bool(s, "show_chg");
	f->show_newdup = obs_data_get_bool(s, "show_newdup");
	f->show_tear = obs_data_get_bool(s, "show_tear");

	obs_data_t *font = obs_data_get_obj(s, "font");
	if (font) {
		f->font_face = obs_data_get_string(font, "face");
		f->font_size = (int)obs_data_get_int(font, "size");
		f->font_flags = (uint32_t)obs_data_get_int(font, "flags");
		obs_data_release(font);
	}
	obs_data_t *gfont = obs_data_get_obj(s, "font_graph");
	if (gfont) {
		f->graph_font_face = obs_data_get_string(gfont, "face");
		f->graph_font_size = (int)obs_data_get_int(gfont, "size");
		f->graph_font_flags = (uint32_t)obs_data_get_int(gfont, "flags");
		obs_data_release(gfont);
	}
	if (f->font_face.empty())
		f->font_face = "Impact";
	if (f->font_size <= 0)
		f->font_size = 20;
	if (f->sample_step < 1)
		f->sample_step = 1;
	if (f->update_interval < 1)
		f->update_interval = 1;
	if (f->overlay_fps != 10 && f->overlay_fps != 30 && f->overlay_fps != 60)
		f->overlay_fps = 30;
	if (f->stats_fps < 1)
		f->stats_fps = 1;
	if (f->stats_fps > 30)
		f->stats_fps = 30;
	if (f->fps_smooth_s < 1)
		f->fps_smooth_s = 1;
	if (f->fps_smooth_s > 10)
		f->fps_smooth_s = 10;
	if (f->pixel_threshold < 1)
		f->pixel_threshold = 1;
	if (f->sensitivity < 0.0)
		f->sensitivity = 0.0005;
	if (f->history_len < 2)
		f->history_len = 120;
	if (f->fps_history_len != 30 && f->fps_history_len != 60 && f->fps_history_len != 90 &&
	    f->fps_history_len != 120 && f->fps_history_len != 240)
		f->fps_history_len = 120;
	if (f->fps_graph_w < 40)
		f->fps_graph_w = 1800;
	if (f->fps_graph_h < 24)
		f->fps_graph_h = 150;
	if (f->ft_graph_w < 40)
		f->ft_graph_w = 900;
	if (f->ft_graph_h < 24)
		f->ft_graph_h = 150;
	/* Graph surfaces are repainted on the OBS render thread; oversized
     * surfaces (e.g. 3500 px wide) stall the whole video pipeline and show
     * up as preview/recording stutter. Clamp to sane bounds: a 120-sample
     * history never needs more than a few px per sample. */
	f->fps_graph_w = std::min(f->fps_graph_w, 1280u);
	f->fps_graph_h = std::min(f->fps_graph_h, 180u);
	f->ft_graph_w = std::min(f->ft_graph_w, 1280u);
	f->ft_graph_h = std::min(f->ft_graph_h, 180u);
	if (f->fps_axis_max < 10.0)
		f->fps_axis_max = 60.0;
	if (f->fps_vgrid_step != 0 && f->fps_vgrid_step != 30 && f->fps_vgrid_step != 60)
		f->fps_vgrid_step = 60;
	if (f->ft_axis_max < 4.0)
		f->ft_axis_max = 100.0;
	if (f->fps_pos < 0 || f->fps_pos > 8)
		f->fps_pos = 6;
	if (f->ft_pos < 0 || f->ft_pos > 8)
		f->ft_pos = 6;
	if (f->tear_threshold < 0.05)
		f->tear_threshold = 0.35;
	if (f->tear_min_chg < 0.0)
		f->tear_min_chg = 0.05;
	if (f->tear_gap_threshold < 0.0)
		f->tear_gap_threshold = 0.08;
	if (f->tear_gap_drift < 0.0)
		f->tear_gap_drift = 2.0;
	if (f->text_bg_opacity < 0 || f->text_bg_opacity > 100)
		f->text_bg_opacity = 0;
	if (f->fps_bg_opacity < 0 || f->fps_bg_opacity > 100)
		f->fps_bg_opacity = 20;
	if (f->ft_bg_opacity < 0 || f->ft_bg_opacity > 100)
		f->ft_bg_opacity = 50;
}

static const char *nrg_fa_get_name(void *data)
{
	(void)data;
	return obs_module_text("NRGFramerateAnalyzer.Name");
}

static void nrg_fa_repaint(nrg_fa_filter *f, bool with_text, bool with_graphs);

/* Background overlay repaint loop: all QPainter work happens here, off
 * the OBS render thread, so large graph surfaces cannot stall the video
 * pipeline (the root cause of the preview/recording stutter). The two
 * surfaces refresh independently: graphs at overlay_fps (10/30/60), the
 * corner stats text at stats_fps (1..30, default 4 - slow enough to be
 * readable). The render thread just uploads the finished QImages. */
static void nrg_fa_repaint_loop(nrg_fa_filter *f)
{
	auto next_graphs = std::chrono::steady_clock::now();
	auto next_text = std::chrono::steady_clock::now();
	for (;;) {
		int hz = f->overlay_fps;
		if (hz != 60 && hz != 30)
			hz = 10;
		int thz = f->stats_fps;
		if (thz < 1)
			thz = 1;
		if (thz > 30)
			thz = 30;

		const auto now = std::chrono::steady_clock::now();
		bool do_graphs = now >= next_graphs;
		bool do_text = now >= next_text;
		if (do_graphs)
			next_graphs = now + std::chrono::milliseconds(1000 / hz);
		if (do_text)
			next_text = now + std::chrono::milliseconds(1000 / thz);

		if (do_graphs || do_text) {
			if (f->repaint_stop.load())
				break;
			{
				std::lock_guard<std::mutex> lk(f->repaint_mtx);
				nrg_fa_repaint(f, do_text, do_graphs);
			}
			f->repaint_dirty.store(true);
		}

		/* Sleep until the nearer of the two next deadlines. */
		const auto wake = std::min(next_graphs, next_text);
		const auto remain = wake - std::chrono::steady_clock::now();
		if (remain > std::chrono::milliseconds(0))
			std::this_thread::sleep_for(remain);
	}
}

/* Analysis worker (defined below filter_video); forward declaration for
 * nrg_fa_create which starts the thread. */
static void nrg_fa_analysis_worker(struct nrg_fa_filter *f);

static void *nrg_fa_create(obs_data_t *settings, obs_source_t *source)
{
	auto *f = new nrg_fa_filter();
	f->context = source;
	nrg_fa_load_settings(f, settings);
	f->repaint_stop.store(false);
	f->repaint_thread = std::thread(nrg_fa_repaint_loop, f);
	f->analysis_stop = false;
	f->analysis_thread = std::thread(nrg_fa_analysis_worker, f);
	blog(LOG_INFO, "[nrg-framerate] filter created on source '%s'", obs_source_get_name(f->context));
	return f;
}

static void nrg_fa_destroy(void *data)
{
	auto *f = (nrg_fa_filter *)data;
	{
		std::lock_guard<std::mutex> lock(f->queue_mutex);
		f->analysis_stop = true;
	}
	f->queue_cv.notify_all();
	if (f->analysis_thread.joinable())
		f->analysis_thread.join();
	f->repaint_stop.store(true);
	if (f->repaint_thread.joinable())
		f->repaint_thread.join();
	obs_enter_graphics();
	if (f->surf_text.tex)
		gs_texture_destroy(f->surf_text.tex);
	if (f->surf_fps.tex)
		gs_texture_destroy(f->surf_fps.tex);
	if (f->surf_ft.tex)
		gs_texture_destroy(f->surf_ft.tex);
	obs_leave_graphics();
	f->surf_text.tex = f->surf_fps.tex = f->surf_ft.tex = nullptr;
	blog(LOG_INFO, "[nrg-framerate] filter destroyed");
	delete f;
}

static void nrg_fa_update(void *data, obs_data_t *settings)
{
	auto *f = (nrg_fa_filter *)data;

	const uint32_t old_step = f->sample_step;
	const uint32_t old_pix = f->pixel_threshold;
	const uint32_t old_len = f->history_len;
	const uint32_t old_fps_len = f->fps_history_len;
	nrg_fa_load_settings(f, settings);
	if (old_step != f->sample_step || old_pix != f->pixel_threshold)
		f->analyzer.reset();
	if (old_len != f->history_len || old_fps_len != f->fps_history_len) {
		std::lock_guard<std::mutex> lk(f->mtx);
		if (old_fps_len != f->fps_history_len) {
			f->fps_hist.clear();
			f->pub_fps_hist.clear();
		}
		if (old_len != f->history_len) {
			f->ft_hist.clear();
			f->pub_ft_hist.clear();
		}
	}
}

static void nrg_fa_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "sensitivity", (double)0.0005f);
	obs_data_set_default_int(s, "sample_step", 3);
	obs_data_set_default_int(s, "pixel_threshold", 1);
	obs_data_set_default_int(s, "update_interval", 1);
	obs_data_set_default_bool(s, "reliability_check", true);
	obs_data_set_default_bool(s, "field_pairing", false);
	obs_data_set_default_bool(s, "interp_detect", false);
	obs_data_set_default_double(s, "interp_threshold", 0.75);
	obs_data_set_default_int(s, "text_color", 0xFFFFFFFF);
	obs_data_set_default_int(s, "bg_color", 0xFF000000);
	obs_data_set_default_int(s, "text_bg_opacity", 0);
	obs_data_set_default_int(s, "fps_bg_opacity", 20);
	obs_data_set_default_int(s, "ft_bg_opacity", 50);
	obs_data_set_default_int(s, "position", 0);
	obs_data_set_default_int(s, "offset_x", 10);
	obs_data_set_default_int(s, "offset_y", 8);
	/* note: intentionally no detect_v2 default — see load_settings */
	obs_data_set_default_int(s, "history_len", 120);
	obs_data_set_default_int(s, "fps_history_len", 120);
	obs_data_set_default_int(s, "fps_graph_w", 1800);
	obs_data_set_default_int(s, "fps_graph_h", 150);
	obs_data_set_default_int(s, "ft_graph_w", 900);
	obs_data_set_default_int(s, "ft_graph_h", 150);
	obs_data_set_default_int(s, "fps_graph_color", 0xFFFFD400);
	obs_data_set_default_int(s, "ft_graph_color", 0xFF00B4FF);
	obs_data_set_default_int(s, "fps_pos", 6);
	obs_data_set_default_int(s, "fps_off_x", 8);
	obs_data_set_default_int(s, "fps_off_y", 8);
	obs_data_set_default_int(s, "ft_pos", 6);
	obs_data_set_default_int(s, "ft_off_x", 8);
	obs_data_set_default_int(s, "ft_off_y", 180);
	obs_data_set_default_double(s, "fps_axis_max", 60.0);
	obs_data_set_default_int(s, "fps_vgrid_step", 60);
	obs_data_set_default_double(s, "ft_axis_max", 100.0);
	obs_data_set_default_bool(s, "tear_detect", false);
	obs_data_set_default_double(s, "tear_threshold", 0.35);
	obs_data_set_default_double(s, "tear_min_chg", 0.05);
	obs_data_set_default_double(s, "tear_gap_threshold", 0.08);
	obs_data_set_default_double(s, "tear_gap_drift", 2.0);
	obs_data_set_default_bool(s, "tear_dump", false);
	obs_data_set_default_int(s, "tear_dump_limit", 20);
	obs_data_set_default_bool(s, "timing_dump", false);
	obs_data_set_default_int(s, "overlay_fps", 30);
	obs_data_set_default_int(s, "stats_fps", 4);
	obs_data_set_default_int(s, "fps_smooth_s", 1);
	obs_data_set_default_bool(s, "bypass_render", false);
	obs_data_set_default_bool(s, "show_fps_graph", true);
	obs_data_set_default_bool(s, "show_ft_graph", true);
	obs_data_set_default_bool(s, "show_frametime", true);
	obs_data_set_default_bool(s, "show_chg", false);
	obs_data_set_default_bool(s, "show_newdup", false);
	obs_data_set_default_bool(s, "show_tear", false);

	/* Font default: the tuned look is Impact 20. Stored as an OBS font
     * object so the font picker shows it on a fresh instance. The graph
     * caption font gets its own independent default (Impact 15) so the
     * two never share a size. */
	obs_data_t *font = obs_data_create();
	obs_data_set_string(font, "face", "Impact");
	obs_data_set_string(font, "style", "Regular");
	obs_data_set_int(font, "size", 20);
	obs_data_set_int(font, "flags", 0);
	obs_data_set_default_obj(s, "font", font);
	obs_data_release(font);
	obs_data_t *gfont = obs_data_create();
	obs_data_set_string(gfont, "face", "Impact");
	obs_data_set_string(gfont, "style", "Regular");
	obs_data_set_int(gfont, "size", 15);
	obs_data_set_int(gfont, "flags", 0);
	obs_data_set_default_obj(s, "font_graph", gfont);
	obs_data_release(gfont);
}

/* Signal presets: apply tuned detection values for a signal family. */
enum signal_preset_e {
	SIG_PRESET_CUSTOM = 0,     /* no-op: keep the individual sliders */
	SIG_PRESET_MODERN = 1,     /* PS5-class: clean progressive HDMI   */
	SIG_PRESET_RETRO = 2,      /* PS3-class: interlaced legacy signal */
	SIG_PRESET_RETRO_DARK = 3, /* PS3-class: very dark scenes        */
	SIG_PRESET_PS2 = 4,        /* PS2-class: full sampling, max sens  */
	SIG_PRESET_XBOX = 5,       /* OG Xbox 480p: noisy analog capture  */
	SIG_PRESET_DREAMCAST = 6,  /* Dreamcast VGA: analog RGB, 31 kHz    */
	SIG_PRESET_PS1 = 7,        /* PS1: 240p composite, soft signal    */
};

/* User-verified per family (Akari ground truth on PS3):
 * - modern/progressive: sensitivity 0.0005, pixel_threshold 4, sample_step 8
 * - retro/interlaced:   sensitivity 0.02, pixel_threshold 4, sample_step 8
 *   (PS3 preset now ships the Dreamcast profile; the old 0.0002/40/3
 *   values remain available as Retro / dark scenes)
 * NOTE: do NOT call obs_properties_apply_settings here — it re-triggers the
 * property view refresh and this callback, growing the stack until OBS
 * crashes. Just write the values into the settings object; they are saved
 * on OK (and sliders show them the next time the dialog opens). */
static bool nrg_fa_preset_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	(void)props;
	(void)p;
	const int preset = (int)obs_data_get_int(settings, "signal_preset");
	if (preset == SIG_PRESET_MODERN) {
		/* Write the exact float the combo item holds: OBS matches combo
         * values with == on doubles, so a plain 0.0005 literal would
         * never find the 0.0005f item and the refresh would re-fire the
         * detect callbacks, resetting the preset to Custom. */
		obs_data_set_double(settings, "sensitivity", (double)0.0005f);
		obs_data_set_int(settings, "pixel_threshold", 4);
		obs_data_set_int(settings, "sample_step", 8);
		obs_data_set_bool(settings, "field_pairing", false);
	} else if (preset == SIG_PRESET_RETRO) {
		/* PS3 now ships the Dreamcast profile values (user-verified):
         * 0.02 sits safely above the A/D noise of the analog chain
         * while real motion passes, and 4/8 sampling keeps the 4K pass
         * light. The old 0.0002/40/3 values are kept in RETRO_DARK. */
		obs_data_set_double(settings, "sensitivity", (double)0.02f);
		obs_data_set_int(settings, "pixel_threshold", 4);
		obs_data_set_int(settings, "sample_step", 8);
		obs_data_set_bool(settings, "field_pairing", false);
		obs_data_set_bool(settings, "interp_detect", false);
	} else if (preset == SIG_PRESET_RETRO_DARK) {
		obs_data_set_double(settings, "sensitivity", (double)0.0002f);
		/* Dark scenes compress luma near zero, so a 40 threshold rejects
         * all real motion (reads ~1 fps while the console draws 19);
         * carrier noise is also small in dark areas, so 12 works. */
		obs_data_set_int(settings, "pixel_threshold", 12);
		obs_data_set_int(settings, "sample_step", 3);
		obs_data_set_bool(settings, "field_pairing", true);
	} else if (preset == SIG_PRESET_PS2) {
		/* User-verified on PS2 (RetroTink chain): the same detection
         * values as the Modern preset read Tekken 60, DMC1 PAL 50 and
         * Genji PAL 60 correctly with the OBS preview at a stable 60/60.
         * Kept as a separate labelled option so PS2 users have an
         * obvious starting point. */
		obs_data_set_double(settings, "sensitivity", (double)0.0005f);
		obs_data_set_int(settings, "pixel_threshold", 4);
		obs_data_set_int(settings, "sample_step", 8);
		obs_data_set_bool(settings, "field_pairing", false);
		obs_data_set_bool(settings, "interp_detect", false);
	} else if (preset == SIG_PRESET_XBOX) {
		/* OG Xbox 480p through a capture card: the analog chain adds
         * A/D noise that the Modern threshold (0.0005) counts as motion.
         * 0.01 is far above the noise floor yet below real motion, and
         * the 4/8 sampling keeps the 4K pass light (~0.5 ms/frame). */
		obs_data_set_double(settings, "sensitivity", (double)0.01f);
		obs_data_set_int(settings, "pixel_threshold", 4);
		obs_data_set_int(settings, "sample_step", 8);
		obs_data_set_bool(settings, "field_pairing", false);
		obs_data_set_bool(settings, "interp_detect", false);
	} else if (preset == SIG_PRESET_DREAMCAST) {
		/* Dreamcast VGA (480p RGB over the VGA box, 31 kHz): clean RGB
         * but still an analog chain, so the noise floor sits between the
         * Xbox preset (0.01) and Modern (0.0005); 0.02 is safely above
         * the A/D noise while real motion passes. */
		obs_data_set_double(settings, "sensitivity", (double)0.02f);
		obs_data_set_int(settings, "pixel_threshold", 4);
		obs_data_set_int(settings, "sample_step", 8);
		obs_data_set_bool(settings, "field_pairing", false);
		obs_data_set_bool(settings, "interp_detect", false);
	} else if (preset == SIG_PRESET_PS1) {
		/* PS1 (240p composite/SCART): the soft composite signal has a
         * lower noise floor than the 31 kHz analog chains, so 0.005 sits
         * between Xbox (0.01) and Modern (0.0005); 4/8 sampling keeps
         * the pass light. Field pairing off: PS1 240p is progressive. */
		obs_data_set_double(settings, "sensitivity", (double)0.005f);
		obs_data_set_int(settings, "pixel_threshold", 4);
		obs_data_set_int(settings, "sample_step", 8);
		obs_data_set_bool(settings, "field_pairing", false);
		obs_data_set_bool(settings, "interp_detect", false);
	}
	return true;
}

/* Return the preset whose detection values the settings currently match,
 * or Custom. Called from the detect callbacks: OBS refreshes the
 * property view AFTER the preset callback returns (deferred), re-firing
 * these callbacks — a plain "always reset to Custom" there would undo
 * the preset selection immediately. Matching the values instead is
 * deterministic: the preset survives the refresh, and any real manual
 * edit that no longer matches any preset flips the combo to Custom. */
static int nrg_fa_match_preset(obs_data_t *settings)
{
	const double sens = obs_data_get_double(settings, "sensitivity");
	const int pix = (int)obs_data_get_int(settings, "pixel_threshold");
	const int step = (int)obs_data_get_int(settings, "sample_step");
	const double e = 1e-6;
	/* Modern and PS2 share the same detection values, so the combo can
     * only be told apart by what the user last picked: keep PS2 sticky
     * while its values still match, otherwise Modern. */
	if (std::abs(sens - 0.0005) < e && pix == 4 && step == 8) {
		const int cur = (int)obs_data_get_int(settings, "signal_preset");
		return cur == SIG_PRESET_PS2 ? SIG_PRESET_PS2 : SIG_PRESET_MODERN;
	}
	if (std::abs(sens - 0.0002) < e && pix == 40 && step == 3)
		return SIG_PRESET_RETRO;
	if (std::abs(sens - 0.0002) < e && pix == 12 && step == 3)
		return SIG_PRESET_RETRO_DARK;
	if (std::abs(sens - 0.01) < e && pix == 4 && step == 8)
		return SIG_PRESET_XBOX;
	if (std::abs(sens - 0.005) < e && pix == 4 && step == 8)
		return SIG_PRESET_PS1;
	/* Dreamcast and PS3 share the same detection values (the PS3 preset
     * now ships the Dreamcast profile), so the combo can only be told
     * apart by what the user last picked: keep it sticky. */
	if (std::abs(sens - 0.02) < e && pix == 4 && step == 8) {
		const int cur = (int)obs_data_get_int(settings, "signal_preset");
		return cur == SIG_PRESET_DREAMCAST ? SIG_PRESET_DREAMCAST : SIG_PRESET_RETRO;
	}
	return SIG_PRESET_CUSTOM;
}

static bool nrg_fa_detect_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	(void)props;
	(void)p;
	obs_data_set_int(settings, "signal_preset", nrg_fa_match_preset(settings));
	return true;
}

/* "Apply preset" button: re-applies the preset selected in the combo
 * without closing the dialog. The combo applies on change too, but a
 * manual edit of any slider flips the combo back to Custom — the button
 * makes re-applying the chosen preset explicit. get_properties receives
 * the filter's private data (context.data), so the button's priv is the
 * nrg_fa_filter; the live settings come from f->context. */
static bool nrg_fa_apply_preset_clicked(obs_properties_t *props, obs_property_t *property, void *data)
{
	nrg_fa_filter *f = (nrg_fa_filter *)data;
	if (!f || !f->context)
		return false;
	obs_data_t *settings = obs_source_get_settings(f->context);
	if (!settings)
		return false;
	const bool changed = nrg_fa_preset_modified(props, property, settings);
	obs_data_release(settings);
	return changed;
}

static obs_properties_t *nrg_fa_properties(void *data)
{
	obs_properties_t *p = obs_properties_create();

	/* --- Detection --- */
	obs_properties_t *g_det = obs_properties_create();
	obs_property_t *preset = obs_properties_add_list(g_det, "signal_preset", "Signal preset", OBS_COMBO_TYPE_LIST,
							 OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(preset, "Custom (sliders below)", SIG_PRESET_CUSTOM);
	obs_property_list_add_int(preset, "Modern / PS5 (0.0005 / px 4 / step 8)", SIG_PRESET_MODERN);
	obs_property_list_add_int(preset, "Retro / PS3 (0.02 / px 4 / step 8)", SIG_PRESET_RETRO);
	obs_property_list_add_int(preset, "Retro / dark scenes (0.0002 / px 12 / step 3)", SIG_PRESET_RETRO_DARK);
	obs_property_list_add_int(preset, "Retro / PS2 RetroTink (0.0005 / px 4 / step 8)", SIG_PRESET_PS2);
	obs_property_list_add_int(preset, "OG Xbox 480p (0.01 / px 4 / step 8)", SIG_PRESET_XBOX);
	obs_property_list_add_int(preset, "Dreamcast VGA (0.02 / px 4 / step 8)", SIG_PRESET_DREAMCAST);
	obs_property_list_add_int(preset, "PS1 (0.005 / px 4 / step 8)", SIG_PRESET_PS1);
	obs_property_set_modified_callback(preset, nrg_fa_preset_modified);
	obs_property_set_long_description(
		preset, "One-click tuned detection values for a signal family. Choosing a preset "
			"applies its values to the options below; manually editing any option "
			"switches back to Custom.\n"
			"- Modern / PS5: clean progressive HDMI (0.0005 / px 4 / step 8).\n"
			"- Retro / PS3: now ships the Dreamcast profile values (0.02 / px 4 / step 8);\n"
			"  verified to read the PS3 correctly (old 0.0002 / px 40 / step 3 lives in Retro / dark scenes).\n"
			"- Retro / dark scenes: as Retro with a lower pixel threshold (12) for dark titles.\n"
			"- Retro / PS2 RetroTink: verified on PS2 through a RetroTink 4K chain "
			"(0.0005 / px 4 / step 8).\n"
			"- OG Xbox 480p: analog capture chain with A/D noise (0.01 / px 4 / step 8).\n"
			"- Dreamcast VGA: 480p RGB over the VGA box, 31 kHz analog chain "
			"(0.02 / px 4 / step 8).\n"
			"- PS1: 240p composite/SCART, soft signal (0.005 / px 4 / step 8).");
	obs_properties_add_button2(g_det, "preset_apply", "Apply preset", nrg_fa_apply_preset_clicked, data);
	/* Sensitivity was a 0..0.05 slider: too fine to drag (0.00025 per px,
     * looks dead). A combo with the useful fractions (preset values and
     * user-tested ones included) is clickable and unambiguous. Values at
     * or above 5% would classify almost everything as a duplicate. */
	obs_property_t *sens = obs_properties_add_list(g_det, "sensitivity",
						       "Detection threshold (fraction of changed samples)",
						       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_FLOAT);
	obs_property_list_add_float(sens, "0.0001", 0.0001f);
	obs_property_list_add_float(sens, "0.0002 (retro presets)", 0.0002f);
	obs_property_list_add_float(sens, "0.0005 (modern preset)", 0.0005f);
	obs_property_list_add_float(sens, "0.001", 0.001f);
	obs_property_list_add_float(sens, "0.002", 0.002f);
	obs_property_list_add_float(sens, "0.0045", 0.0045f);
	obs_property_list_add_float(sens, "0.005", 0.005f);
	obs_property_list_add_float(sens, "0.01", 0.01f);
	obs_property_list_add_float(sens, "0.02", 0.02f);
	obs_property_list_add_float(sens, "0.05", 0.05f);
	/* Int sliders only step by one drag on some Windows scaling setups,
     * which makes a 1..64 range unusable by mouse — combos instead. */
	obs_property_t *pix = obs_properties_add_list(g_det, "pixel_threshold", "Pixel threshold (luma)",
						      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	const int pix_vals[] = {1, 2, 4, 5, 8, 12, 16, 24, 32, 40, 48, 64};
	for (int v : pix_vals)
		obs_property_list_add_int(pix, std::to_string(v).c_str(), v);
	obs_property_t *step = obs_properties_add_list(g_det, "sample_step", "Sampling step (px)", OBS_COMBO_TYPE_LIST,
						       OBS_COMBO_FORMAT_INT);
	const int step_vals[] = {1, 2, 3, 4, 8, 16, 32};
	for (int v : step_vals)
		obs_property_list_add_int(step, std::to_string(v).c_str(), v);
	obs_property_set_long_description(sens,
					  "Fraction of sampled pixels whose luma must change between frames for the "
					  "frame to count as NEW. Lower = more sensitive (detects small motion, but "
					  "capture-card noise can be read as motion); higher = stricter (may miss "
					  "real motion on very dark scenes). Retro presets use 0.0002, "
					  "Modern/PS2 use 0.0005.");
	obs_property_set_long_description(pix,
					  "Minimum luma difference (0-255) for a sampled pixel to count as changed. "
					  "Higher values ignore faint noise but can reject real motion in dark "
					  "scenes, where luma is compressed near zero (Retro Dark uses 12, "
					  "bright-scene Retro uses 40).");
	obs_property_set_long_description(step,
					  "Distance between sampled pixels on both axes. 1 = full sampling "
					  "(~30+ ms/frame on 4K; use only for hard cases). 8 = light "
					  "(~0.5 ms/frame; reads 20/30/50/60 fps correctly on the tested chains).");
	obs_property_set_modified_callback(sens, nrg_fa_detect_modified);
	obs_property_set_modified_callback(pix, nrg_fa_detect_modified);
	obs_property_set_modified_callback(step, nrg_fa_detect_modified);
	obs_property_t *upd = obs_properties_add_int(g_det, "update_interval", "Update interval (s)", 1, 10, 1);
	obs_property_set_long_description(upd, "How often the overlay readout and the log line are refreshed. "
					       "1 s is the liveliest; higher values smooth the displayed rate.");
	obs_property_t *rel = obs_properties_add_bool(g_det, "reliability_check", "Reliability check");
	obs_property_set_long_description(rel, "Reserved for future use: intended to compare the measured rate against "
					       "the OBS status bar (a valid measurement needs the preview at a stable "
					       "60/60). Currently has no effect on analysis.");
	obs_property_t *fp = obs_properties_add_bool(g_det, "field_pairing",
						     "Field pairing (interlaced BOB: compare every 2nd frame)");
	obs_property_set_long_description(fp, "Compare frame N with frame N-2 (same field parity) instead of N-1. "
					      "Use for interlaced sources deinterlaced with BOB: alternating fields "
					      "otherwise look like the 50/60 Hz pole rate instead of the real 25 fps. "
					      "Auto-enabled by the Retro/PS3 presets.");
	obs_property_t *idp = obs_properties_add_bool(g_det, "interp_detect",
						      "Interpolation detection (motion-adaptive deinterlacer)");
	obs_property_set_long_description(idp, "Detect motion-adaptive interpolation as produced by a RetroTink 4K "
					       "upscaler with motion adaptive enabled. An interpolated frame sits "
					       "almost exactly between its neighbours (low fit error); a genuine frame "
					       "pops above that mean. Only genuine frames are counted. Without this, "
					       "the interpolator emits 60 unique frames and any classic frame-diff "
					       "counter reads a flat 60 regardless of the real game rate.");
	obs_property_t *itp = obs_properties_add_float_slider(g_det, "interp_threshold",
							      "Interpolation threshold (luma)", 0.1, 4.0, 0.05);
	obs_property_set_long_description(itp, "Luma fit-error noise floor for interpolation peak detection "
					       "(0.1-4.0, default 0.75). Raise if genuine frames are missed; lower "
					       "if interpolated frames are counted as new.");
	obs_properties_add_group(p, "grp_detection", "Detection", OBS_GROUP_NORMAL, g_det);

	/* --- Text overlay --- */
	obs_properties_t *g_txt = obs_properties_create();
	obs_properties_add_font(g_txt, "font", "Stats font (FPS text)");
	obs_properties_add_font(g_txt, "font_graph", "Graph caption font");
	obs_properties_add_color(g_txt, "text_color", "Text color");
	obs_properties_add_color(g_txt, "bg_color", "Background color");
	obs_properties_add_int_slider(g_txt, "text_bg_opacity", "Background opacity (%)", 0, 100, 1);
	obs_property_t *pos =
		obs_properties_add_list(g_txt, "position", "Position", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(pos, "Top Left", 0);
	obs_property_list_add_int(pos, "Top Center", 1);
	obs_property_list_add_int(pos, "Top Right", 2);
	obs_property_list_add_int(pos, "Middle Left", 3);
	obs_property_list_add_int(pos, "Center", 4);
	obs_property_list_add_int(pos, "Middle Right", 5);
	obs_property_list_add_int(pos, "Bottom Left", 6);
	obs_property_list_add_int(pos, "Bottom Center", 7);
	obs_property_list_add_int(pos, "Bottom Right", 8);
	obs_properties_add_int(g_txt, "offset_x", "Offset X (px)", 0, 200, 1);
	obs_properties_add_int(g_txt, "offset_y", "Offset Y (px)", 0, 200, 1);
	obs_properties_add_bool(g_txt, "show_frametime", "Show frametime (ms) line");
	obs_properties_add_bool(g_txt, "show_chg", "Show 'chg %' (changed-pixel ratio) line");
	obs_properties_add_bool(g_txt, "show_newdup", "Show 'new frames / duplicate frames' line");
	obs_properties_add_bool(g_txt, "show_tear", "Show tearing counter line");
	obs_properties_add_group(p, "grp_text", "Text overlay", OBS_GROUP_NORMAL, g_txt);

	/* --- Framerate (FPS) graph --- */
	obs_properties_t *g_fps = obs_properties_create();
	obs_properties_add_bool(g_fps, "show_fps_graph", "Show framerate (FPS) graph");
	obs_property_t *fhl = obs_properties_add_list(g_fps, "fps_history_len", "History length (frames)",
						      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(fhl, "30 frames (0.5 s at 60 fps)", 30);
	obs_property_list_add_int(fhl, "60 frames (1 s at 60 fps)", 60);
	obs_property_list_add_int(fhl, "90 frames (1.5 s at 60 fps)", 90);
	obs_property_list_add_int(fhl, "120 frames (2 s at 60 fps)", 120);
	obs_property_list_add_int(fhl, "240 frames (4 s at 60 fps)", 240);
	obs_properties_add_int(g_fps, "fps_graph_w", "Width (px)", 100, 3840, 10);
	obs_properties_add_int(g_fps, "fps_graph_h", "Height (px)", 40, 2160, 10);
	obs_properties_add_color(g_fps, "fps_graph_color", "Line color");
	obs_properties_add_int_slider(g_fps, "fps_bg_opacity", "Background opacity (%)", 0, 100, 1);
	obs_property_t *fpos =
		obs_properties_add_list(g_fps, "fps_pos", "Position", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(fpos, "Top Left", 0);
	obs_property_list_add_int(fpos, "Top Center", 1);
	obs_property_list_add_int(fpos, "Top Right", 2);
	obs_property_list_add_int(fpos, "Middle Left", 3);
	obs_property_list_add_int(fpos, "Center", 4);
	obs_property_list_add_int(fpos, "Middle Right", 5);
	obs_property_list_add_int(fpos, "Bottom Left", 6);
	obs_property_list_add_int(fpos, "Bottom Center", 7);
	obs_property_list_add_int(fpos, "Bottom Right", 8);
	obs_properties_add_int(g_fps, "fps_off_x", "Offset X (px)", 0, 400, 1);
	obs_properties_add_int(g_fps, "fps_off_y", "Offset Y (px)", 0, 400, 1);
	obs_property_t *fax = obs_properties_add_list(g_fps, "fps_axis_max", "Axis max (fps)", OBS_COMBO_TYPE_LIST,
						      OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(fax, "30", 30);
	obs_property_list_add_int(fax, "60", 60);
	obs_property_list_add_int(fax, "120", 120);
	obs_property_list_add_int(fax, "240", 240);
	obs_property_t *vg = obs_properties_add_list(g_fps, "fps_vgrid_step", "Second gridlines (vertical)",
						     OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(vg, "Off", 0);
	obs_property_list_add_int(vg, "Every 30 frames (1 s at 30 fps)", 30);
	obs_property_list_add_int(vg, "Every 60 frames (1 s at 60 fps)", 60);
	obs_properties_add_group(p, "grp_fps", "Framerate (FPS) graph", OBS_GROUP_NORMAL, g_fps);

	/* --- Frametime graph --- */
	obs_properties_t *g_ft = obs_properties_create();
	obs_properties_add_bool(g_ft, "show_ft_graph", "Show frametime graph");
	obs_properties_add_int(g_ft, "ft_graph_w", "Width (px)", 100, 3840, 10);
	obs_properties_add_int(g_ft, "ft_graph_h", "Height (px)", 40, 2160, 10);
	obs_properties_add_color(g_ft, "ft_graph_color", "Line color");
	obs_properties_add_int_slider(g_ft, "ft_bg_opacity", "Background opacity (%)", 0, 100, 1);
	obs_property_t *tpos =
		obs_properties_add_list(g_ft, "ft_pos", "Position", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(tpos, "Top Left", 0);
	obs_property_list_add_int(tpos, "Top Center", 1);
	obs_property_list_add_int(tpos, "Top Right", 2);
	obs_property_list_add_int(tpos, "Middle Left", 3);
	obs_property_list_add_int(tpos, "Center", 4);
	obs_property_list_add_int(tpos, "Middle Right", 5);
	obs_property_list_add_int(tpos, "Bottom Left", 6);
	obs_property_list_add_int(tpos, "Bottom Center", 7);
	obs_property_list_add_int(tpos, "Bottom Right", 8);
	obs_properties_add_int(g_ft, "ft_off_x", "Offset X (px)", 0, 400, 1);
	obs_properties_add_int(g_ft, "ft_off_y", "Offset Y (px)", 0, 400, 1);
	obs_properties_add_float_slider(g_ft, "ft_axis_max", "Axis max (ms)", 8.0, 240.0, 0.5);
	obs_properties_add_int(g_ft, "history_len", "History length (frames)", 30, 600, 30);
	obs_properties_add_group(p, "grp_ft", "Frametime graph", OBS_GROUP_NORMAL, g_ft);

	/* --- Tearing --- */
	obs_properties_t *g_tear = obs_properties_create();
	obs_properties_add_bool(g_tear, "tear_detect",
				"Tearing detection (BETA, unreliable on "
				"capture)");
	obs_properties_add_float_slider(g_tear, "tear_threshold", "Tear band threshold (fraction of height)", 0.1, 0.9,
					0.05);
	obs_properties_add_float_slider(g_tear, "tear_min_chg", "Tear min change (fraction of rows)", 0.02, 0.5, 0.01);
	obs_properties_add_float_slider(g_tear, "tear_gap_threshold", "Tear shared-band gap (fraction)", 0.02, 0.4,
					0.01);
	obs_properties_add_int(g_tear, "tear_gap_drift", "Tear drift (sampled rows)", 1, 20, 1);
	obs_properties_add_bool(g_tear, "tear_dump", "Debug: dump tear candidates (BETA)");
	obs_properties_add_int(g_tear, "tear_dump_limit", "Tear dump limit per session (0=off)", 0, 100, 5);
	obs_properties_add_group(p, "grp_tear", "Tearing (BETA)", OBS_GROUP_NORMAL, g_tear);

	/* debug: frame-timing histogram for frame-pacing diagnosis */
	obs_properties_t *g_timing = obs_properties_create();
	obs_properties_add_bool(g_timing, "bypass_render",
				"Debug: bypass overlay render (pure "
				"pass-through, no GPU work per frame)");
	obs_properties_add_bool(g_timing, "timing_dump",
				"Debug: frame timing histogram (one-shot, "
				"~5 s of arrivals, log line with gap buckets)");
	obs_properties_add_group(p, "grp_timing", "Frame timing (debug)", OBS_GROUP_NORMAL, g_timing);

	obs_properties_add_int(p, "overlay_fps", "Graph refresh rate (fps)", 10, 60, 10);
	obs_property_t *sfps = obs_properties_add_int(p, "stats_fps", "Stats text refresh rate (fps)", 1, 30, 1);
	obs_property_set_long_description(
		sfps, "How often the FPS / ms text in the corner is repainted. "
		      "The graphs keep their own rate (Graph refresh rate above); "
		      "lower this if the numbers flicker too fast to read.");
	obs_property_t *smth = obs_properties_add_int_slider(p, "fps_smooth_s", "FPS counter smoothing (s)", 1, 10, 1);
	obs_property_set_long_description(
		smth, "Averages the corner FPS over this many seconds. At 1 s the "
		      "readout jumps by 1-2 fps between windows (frames land "
		      "unevenly in each 1 s bucket); higher values smooth those "
		      "jumps into a stable number at the cost of slower response "
		      "to real rate changes. 1 = off (raw window rate).");

	return p;
}

static fsx::PixFmt map_format(enum video_format fmt)
{
	switch (fmt) {
	case VIDEO_FORMAT_I420:
		return fsx::PixFmt::I420;
	case VIDEO_FORMAT_NV12:
		return fsx::PixFmt::NV12;
	case VIDEO_FORMAT_YVYU:
		return fsx::PixFmt::YVYU;
	case VIDEO_FORMAT_YUY2:
		return fsx::PixFmt::YUY2;
	case VIDEO_FORMAT_UYVY:
		return fsx::PixFmt::UYVY;
	case VIDEO_FORMAT_RGBA:
		return fsx::PixFmt::RGBA;
	case VIDEO_FORMAT_BGRA:
		return fsx::PixFmt::BGRA;
	case VIDEO_FORMAT_BGRX:
		return fsx::PixFmt::BGRX;
	case VIDEO_FORMAT_Y800:
		return fsx::PixFmt::Y800;
	case VIDEO_FORMAT_I444:
		return fsx::PixFmt::I444;
	case VIDEO_FORMAT_I422:
		return fsx::PixFmt::I422;
	default:
		return fsx::PixFmt::Unknown;
	}
}

/* Debug helper: write an 8-bit luma plane as PGM (P5). */
static void nrg_fa_write_pgm(const std::string &path, const uint8_t *y, uint32_t w, uint32_t h, uint32_t stride)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (!f)
		return;
	std::fprintf(f, "P5\n%u %u\n255\n", w, h);
	for (uint32_t r = 0; r < h; ++r)
		std::fwrite(y + (size_t)r * stride, 1, w, f);
	std::fclose(f);
}

/* Analysis worker: takes frames off the queue and runs the full
 * detection + counting + publishing pipeline on its own thread, so a slow
 * analysis (the PS2 full-sampling preset takes ~30 ms at 4K) never blocks
 * the OBS render thread. When the worker falls behind, queue entries are
 * dropped - which is the desired every-other-frame cadence that pairs
 * interlaced fields on 25 fps PAL sources. */
static void nrg_fa_analysis_worker(struct nrg_fa_filter *f)
{
	for (;;) {
		nrg_fa_pending_frame p;
		{
			std::unique_lock<std::mutex> lock(f->queue_mutex);
			f->queue_cv.wait(lock, [f] { return f->analysis_stop || !f->queue.empty(); });
			if (f->analysis_stop && f->queue.empty())
				break;
			p = std::move(f->queue.front());
			f->queue.pop_front();
		}

		const uint8_t *plane = p.data.data();
		const uint32_t linesize = p.linesize;
		const uint32_t width = p.width;
		const uint32_t height = p.height;
		const uint64_t ts = p.timestamp;

		f->width = width;
		f->height = height;

		const fsx::PixFmt fmt = map_format(p.format);
		if (fmt == fsx::PixFmt::Unknown) {
			if (f->first_frame)
				blog(LOG_WARNING, "[nrg-framerate] unsupported video format %d: FPS not measured",
				     (int)p.format);
			continue;
		}

		bool is_new = false;
		double changed_ratio = 0.0;
		double mean_diff = 0.0;
		double band_frac = 0.0;
		double tear_gap = 0.0;
		double tear_chg = 0.0;
		int tear_line = -1;
		const uint64_t t0 = (uint64_t)os_gettime_ns();
		f->analyzer.process(&plane, &linesize, fmt, width, height, f->sample_step, f->pixel_threshold,
				    f->sensitivity, &is_new, &changed_ratio, &mean_diff, &band_frac,
				    f->tear_detect ? &tear_gap : nullptr, f->tear_detect ? &tear_chg : nullptr,
				    f->tear_detect ? &tear_line : nullptr, f->field_pairing, f->interp_detect,
				    f->interp_threshold);
		f->interp_err_avg = f->analyzer.interp_err();
		f->interp_frac_avg = f->analyzer.interp_frac();
		const double proc_ms = (double)((uint64_t)os_gettime_ns() - t0) / 1000000.0;
		f->proc_ms_accum += proc_ms;
		f->proc_ms_count++;

		/* Debug frame-timing (see original filter_video notes). */
		if (f->timing_dump && !f->timing_armed) {
			f->timing_armed = true;
			f->timing_last_arrive_ns = 0;
			f->timing_ms.clear();
			blog(LOG_INFO, "[nrg-framerate] timing capture armed (5 s)");
		}
		if (f->timing_armed) {
			const uint64_t now_ns = (uint64_t)os_gettime_ns();
			if (f->timing_last_arrive_ns != 0) {
				const double gap_ms = (double)(now_ns - f->timing_last_arrive_ns) / 1000000.0;
				f->timing_ms.push_back(gap_ms);
			}
			f->timing_last_arrive_ns = now_ns;
			if (f->timing_ms.size() >= f->timing_target) {
				unsigned hist[41] = {0};
				unsigned overflow = 0;
				double sum = 0.0, mn = 1e9, mx = 0.0;
				for (double g : f->timing_ms) {
					sum += g;
					if (g < mn)
						mn = g;
					if (g > mx)
						mx = g;
					int b = (int)(g + 0.5);
					if (b < 0)
						b = 0;
					if (b >= 40) {
						overflow++;
						b = 40;
					}
					hist[b]++;
				}
				const double mean = sum / (double)f->timing_ms.size();
				std::string h;
				for (int i = 0; i <= 38; i += 2) {
					if (hist[i] || hist[i + 1])
						h += std::to_string(i) + "-" + std::to_string(i + 1) +
						     "ms:" + std::to_string(hist[i] + hist[i + 1]) + " ";
				}
				if (hist[40])
					h += "40+ms:" + std::to_string(hist[40]) + " ";
				blog(LOG_INFO,
				     "[nrg-framerate] timing n=%zu mean=%.2fms min=%.2f "
				     "max=%.2f ovf=%u | %s",
				     f->timing_ms.size(), mean, mn, mx, overflow, h.c_str());
				f->timing_armed = false;
				f->timing_dump = false;
			}
		}

		if (f->first_frame) {
			f->first_frame = false;
			f->window_start_ns = ts;
			f->last_new_ts_ns = ts;
			f->last_counted_ts_ns = ts;
			f->first_ts_ns = ts;
			blog(LOG_INFO, "[nrg-framerate] frame #1: %ux%u format=%d (step=%u sens=%.5f pix=%u)", width,
			     height, (int)p.format, f->sample_step, f->sensitivity, f->pixel_threshold);
			continue;
		}

		/* tear pattern (motion-compensated, lagged, temporally gated) */
		const bool tear_pattern = f->tear_detect && changed_ratio >= 0.02 &&
					  tear_gap >= f->tear_gap_threshold && tear_chg >= f->tear_min_chg &&
					  tear_chg <= 0.85;
		const bool tear_like = tear_pattern && f->prev_tear_pattern && tear_line >= 0 &&
				       std::abs(tear_line - f->prev_tear_line) >= f->tear_gap_drift;
		f->prev_tear_pattern = tear_pattern;
		f->prev_tear_line = tear_line;

		if (tear_pattern && f->tear_dump) {
			const double now_s = (double)ts / 1000000000.0;
			if (now_s - f->last_tear_log >= 1.0) {
				f->last_tear_log = now_s;
				blog(LOG_INFO, "[nrg-framerate] tear pattern: gap=%.3f chg=%.3f line=%d prev_line=%d",
				     tear_gap, tear_chg, tear_line, f->prev_tear_line);
			}
		}

		if (f->tear_dump) {
			const uint8_t *yplane = nullptr;
			uint32_t ystride = 0;
			switch (fmt) {
			case fsx::PixFmt::NV12:
			case fsx::PixFmt::I420:
			case fsx::PixFmt::I422:
			case fsx::PixFmt::I444:
			case fsx::PixFmt::Y800:
				yplane = plane;
				ystride = linesize;
				break;
			default:
				break;
			}
			if (yplane) {
				const uint32_t sw = std::max<uint32_t>(1, width / 4);
				const uint32_t sh = std::max<uint32_t>(1, height / 4);
				if (f->prev_full_w_ != sw || f->prev_full_h_ != sh) {
					f->prev_full_.assign((size_t)sw * sh, 0);
					f->prev_full_w_ = sw;
					f->prev_full_h_ = sh;
				}
				if (tear_pattern && f->tear_dump_left > 0) {
					f->tear_dump_left--;
					f->tear_dump_seq++;
					std::error_code ec;
					std::filesystem::path dir =
						std::filesystem::temp_directory_path(ec) / "nrgfa-tear-dumps";
					std::filesystem::create_directories(dir, ec);
					const int s = f->tear_dump_seq;
					nrg_fa_write_pgm((dir / ("pair_" + std::to_string(s) + "_prev.pgm")).string(),
							 f->prev_full_.data(), sw, sh, sw);
					std::vector<uint8_t> cur_small((size_t)sw * sh);
					for (uint32_t y = 0; y < sh; ++y)
						for (uint32_t x = 0; x < sw; ++x)
							cur_small[(size_t)y * sw + x] =
								yplane[(size_t)(y * 4) * ystride + (x * 4)];
					nrg_fa_write_pgm((dir / ("pair_" + std::to_string(s) + "_cur.pgm")).string(),
							 cur_small.data(), sw, sh, sw);
					blog(LOG_INFO, "[nrg-framerate] tear dump %d -> %s", s, dir.string().c_str());
				}
				for (uint32_t y = 0; y < sh; ++y)
					for (uint32_t x = 0; x < sw; ++x)
						f->prev_full_[(size_t)y * sw + x] =
							yplane[(size_t)(y * 4) * ystride + (x * 4)];
			}
		}
		if (tear_like) {
			f->tear_total++;
			f->window_tears++;
		}

		bool counted = false;
		if (is_new || tear_like) {
			f->static_mode = false;
			counted = true;
			if (f->last_counted_ts_ns != 0 && ts > f->last_counted_ts_ns) {
				f->last_frametime_ms = (double)(ts - f->last_counted_ts_ns) / 1000000.0;
				const double inst = f->last_frametime_ms > 0.0 ? 1000.0 / f->last_frametime_ms : 0.0;
				f->ema_fps = f->ema_fps > 0.0 ? f->ema_fps * 0.7 + inst * 0.3 : inst;
				f->last_ft_hist = f->last_frametime_ms;
			}
			f->last_counted_ts_ns = ts;
		}

		if (counted)
			f->window_counted++;

		if (is_new || tear_like) {
			f->new_total++;
			f->window_new++;
		} else {
			f->dup_total++;
			f->window_dup++;
		}

		{
			std::lock_guard<std::mutex> lk(f->mtx);
			f->pub_fps = f->ema_fps;
			f->pub_frametime_ms = f->last_frametime_ms;
			f->pub_new_total = f->new_total;
			f->pub_dup_total = f->dup_total;
			f->pub_tear_total = f->tear_total;
			f->pub_tear_pre_ok = f->analyzer.tear_pre_ok();
			f->pub_tear_pre_rej = f->analyzer.tear_pre_rej();
			f->pub_measured = true;
			f->pub_chg = changed_ratio;
			const double elapsed_s =
				ts > f->window_start_ns ? (double)(ts - f->window_start_ns) / 1000000000.0 : 0.0;
			if (f->window_counted > 0 && elapsed_s > 0.0)
				f->hold_win_fps = (double)f->window_counted / elapsed_s;
			f->pub_win_fps = f->hold_win_fps;

			/* Optional display smoothing (EMA over the window rate).
             * The raw 1 s window rate jumps ~1-2 fps between windows;
             * averaging over fps_smooth_s seconds keeps the corner
             * number stable while still tracking real rate changes. */
			if (f->fps_smooth_s > 1) {
				const double dt_s = f->last_smooth_ns
						    ? (double)(ts - f->last_smooth_ns) / 1000000000.0
						    : 0.0;
				f->last_smooth_ns = ts;
				const double alpha = dt_s / (double)f->fps_smooth_s;
				if (f->smooth_fps <= 0.0) {
					f->smooth_fps = f->hold_win_fps;
				} else if (alpha > 0.0) {
					f->smooth_fps += (f->hold_win_fps - f->smooth_fps) *
							 std::min(1.0, alpha);
				}
				f->pub_win_fps = f->smooth_fps;
			} else {
				f->smooth_fps = 0.0;
				f->last_smooth_ns = 0;
			}

			f->fps_hist.push_back(f->ema_fps);
			f->ft_hist.push_back(f->last_ft_hist);
			f->tear_hist.push_back(tear_like ? 1 : 0);
			f->tear_fps_hist.push_back(tear_like ? 1 : 0);
			if (f->fps_hist.size() > f->fps_history_len)
				f->fps_hist.erase(f->fps_hist.begin());
			if (f->ft_hist.size() > f->history_len)
				f->ft_hist.erase(f->ft_hist.begin());
			if (f->tear_hist.size() > f->history_len)
				f->tear_hist.erase(f->tear_hist.begin());
			if (f->tear_fps_hist.size() > f->fps_history_len)
				f->tear_fps_hist.erase(f->tear_fps_hist.begin());
			f->pub_fps_hist = f->fps_hist;
			f->pub_ft_hist = f->ft_hist;
			f->pub_tear_hist = f->tear_hist;
			f->pub_tear_fps_hist = f->tear_fps_hist;
		}

		const uint64_t interval_ns = (uint64_t)f->update_interval * 1000000000ull;
		if (ts - f->window_start_ns >= interval_ns) {
			const double win_fps = f->hold_win_fps;
			const double proc_avg_ms = f->proc_ms_count ? f->proc_ms_accum / (double)f->proc_ms_count : 0.0;
			blog(LOG_INFO,
			     "[nrg-framerate] fps=%.2f (win new=%llu dup=%llu tear=%llu) | "
			     "ft=%.2fms | session new=%llu dup=%llu tear=%llu | chg=%.3f%% "
			     "band=%.3f gap=%.3f | proc=%.3fms | ema=%.2f | ierr=%.3f ifrac=%.3f"
			     " | tear cascade pre_ok=%llu pre_rej=%llu full=%llu",
			     win_fps, (unsigned long long)f->window_new, (unsigned long long)f->window_dup,
			     (unsigned long long)f->window_tears, f->last_frametime_ms,
			     (unsigned long long)f->new_total, (unsigned long long)f->dup_total,
			     (unsigned long long)f->tear_total, changed_ratio * 100.0, band_frac, tear_gap, proc_avg_ms,
			     f->ema_fps, f->interp_err_avg, f->interp_frac_avg,
			     (unsigned long long)f->analyzer.tear_pre_ok(),
			     (unsigned long long)f->analyzer.tear_pre_rej(),
			     (unsigned long long)f->analyzer.tear_full_hits());
			f->window_start_ns = ts;
			f->window_new = 0;
			f->window_dup = 0;
			f->window_tears = 0;
			f->window_counted = 0;
			f->proc_ms_accum = 0.0;
			f->proc_ms_count = 0;
		}
	}
}

static struct obs_source_frame *nrg_fa_filter_video(void *data, struct obs_source_frame *frame)
{
	auto *f = (struct nrg_fa_filter *)data;

	f->width = frame->width;
	f->height = frame->height;

	/* Fast path: copy plane 0 (RGBA pixels or Y plane) and hand the frame
     * to the analysis worker. The copy is a plain memcpy so the render
     * thread keeps the full frame rate; the worker does the heavy analysis
     * and drops frames when it falls behind (the desired field-pairing
     * cadence for interlaced sources). */
	nrg_fa_pending_frame p;
	p.width = frame->width;
	p.height = frame->height;
	p.linesize = (uint32_t)frame->linesize[0];
	p.format = frame->format;
	p.timestamp = frame->timestamp;
	const size_t plane_bytes = (size_t)p.linesize * p.height;
	p.data.assign(frame->data[0], frame->data[0] + plane_bytes);

	{
		std::lock_guard<std::mutex> lock(f->queue_mutex);
		f->queue.push_back(std::move(p));
	}
	f->queue_cv.notify_one();

	return frame;
}

/* ---- overlay rendering (graphics thread only) ---- */

static void nrg_fa_anchor(int W, int H, int ow, int oh, int position, int off_x, int off_y, int *x, int *y)
{
	switch (position) {
	case 1:
		*x = (W - ow) / 2;
		*y = off_y;
		break; /* TC */
	case 2:
		*x = W - ow - off_x;
		*y = off_y;
		break; /* TR */
	case 3:
		*x = off_x;
		*y = (H - oh) / 2;
		break; /* ML */
	case 4:
		*x = (W - ow) / 2;
		*y = (H - oh) / 2;
		break; /* C  */
	case 5:
		*x = W - ow - off_x;
		*y = (H - oh) / 2;
		break; /* MR */
	case 6:
		*x = off_x;
		*y = H - oh - off_y;
		break; /* BL */
	case 7:
		*x = (W - ow) / 2;
		*y = H - oh - off_y;
		break; /* BC */
	case 8:
		*x = W - ow - off_x;
		*y = H - oh - off_y;
		break; /* BR */
	default:
		*x = off_x;
		*y = off_y;
		break; /* TL */
	}
}

/* Draw one line graph (fps or frametime) into the overlay image.
 * Fixed axis_max; grid divisions labeled with the axis values, a caption
 * top-left and the current value top-right. */
static void overlay_draw_graph(QPainter &p, const std::vector<double> &vals, const std::vector<uint8_t> &tear, int x,
			       int y, int w, int h, uint32_t line_color, uint32_t grid_color, double axis_max,
			       int divisions, const char *caption, const QFont &label_font, uint32_t label_color,
			       int decimals, int vgrid_step)
{
	if (w < 40 || h < 24)
		return;

	QFontMetrics lfm(label_font);

	/* left margin sized to the widest axis label so every value label
     * (including the top/bottom gridlines) stays fully visible */
	char wbuf[16];
	std::snprintf(wbuf, sizeof(wbuf), "%.*f", decimals, axis_max);
	const int lm = lfm.horizontalAdvance(QString::fromLatin1(wbuf)) + 6;
	const int px = x + lm;
	const int pw = w - lm;
	if (pw < 8)
		return;

	int gr, gg, gb, ga;
	split_color(grid_color, &gr, &gg, &gb, &ga);
	int kr, kg, kb, ka;
	split_color(label_color, &kr, &kg, &kb, &ka);

	for (int i = 0; i <= divisions; i++) {
		double lvl = axis_max * (double)i / (double)divisions;
		int gy = y + h - 1 - (int)((double)(h - 1) * (lvl / axis_max));
		p.setPen(QPen(QColor(gr, gg, gb, 90), 1));
		p.drawLine(px, gy, x + w - 1, gy);
		char buf[16];
		std::snprintf(buf, sizeof(buf), "%.*f", decimals, lvl);
		p.setFont(label_font);
		p.setPen(QColor(kr, kg, kb, 200));
		QString lbl = QString::fromLatin1(buf);
		int lby = gy + lfm.ascent() / 2 - 1;
		if (lby < y + lfm.ascent())
			lby = y + lfm.ascent();
		if (lby > y + h - 1 - lfm.descent())
			lby = y + h - 1 - lfm.descent();
		p.drawText(px - 4 - lfm.horizontalAdvance(lbl), lby, lbl);
	}

	/* vertical time gridlines: one sample = one frame, so a line every
     * vgrid_step samples marks one second at that frame rate */
	if (vgrid_step > 0 && vals.size() > 1) {
		const int vn = (int)vals.size();
		p.setPen(QPen(QColor(gr, gg, gb, 90), 1));
		for (int i = vn - 1 - vgrid_step; i > 0; i -= vgrid_step) {
			int gx = px + (int)((double)i * (double)(pw - 1) / (double)(vn - 1));
			p.drawLine(gx, y, gx, y + h - 1);
		}
	}

	int lr, lg, lb, la;
	split_color(line_color, &lr, &lg, &lb, &la);
	p.setPen(QPen(QColor(lr, lg, lb, la), 1));

	QPolygonF poly;
	const size_t n = vals.size();
	for (size_t i = 0; i < n; i++) {
		double v = vals[i];
		if (v > axis_max)
			v = axis_max;
		double sx = (double)px + (double)i * (double)(pw - 1) / (double)(n - 1);
		double sy = (double)y + (double)h - 1.0 - (double)(h - 1) * (v / axis_max);
		poly << QPointF(sx, sy);
	}
	p.drawPolyline(poly);

	/* tear markers: vertical red lines at samples flagged as tears */
	if (!tear.empty()) {
		const size_t tn = tear.size();
		p.setPen(QPen(QColor(255, 60, 60, 230), 1));
		for (size_t i = 0; i < tn; i++) {
			if (!tear[i])
				continue;
			const double sx = (double)px + (double)i * (double)(pw - 1) / (double)(tn > 1 ? tn - 1 : 1);
			p.drawLine((int)sx, y, (int)sx, y + h - 1);
		}
	}

	/* caption centered at the top, current value top-right */
	p.setFont(label_font);
	p.setPen(QColor(kr, kg, kb, 230));
	QString cap = QString::fromUtf8(caption);
	p.drawText(px + (pw - lfm.horizontalAdvance(cap)) / 2, y + lfm.ascent() + 1, cap);
	if (n > 0) {
		char buf[16];
		std::snprintf(buf, sizeof(buf), "%.*f", decimals, vals[n - 1]);
		QString cur = QString::fromLatin1(buf);
		p.drawText(x + w - 2 - lfm.horizontalAdvance(cur), y + lfm.ascent() + 1, cur);
	}
}

/* (Re)create or update the gs_texture backing one overlay surface. */
static void surface_upload(nrg_fa_filter::surf_t *sf, const QImage &img)
{
	if (!sf->tex || sf->w != (uint32_t)img.width() || sf->h != (uint32_t)img.height()) {
		if (sf->tex)
			gs_texture_destroy(sf->tex);
		sf->tex = gs_texture_create((uint32_t)img.width(), (uint32_t)img.height(), GS_RGBA, 1, nullptr,
					    GS_DYNAMIC);
		sf->w = (uint32_t)img.width();
		sf->h = (uint32_t)img.height();
	}
	if (sf->tex)
		gs_texture_set_image(sf->tex, img.bits(), img.bytesPerLine(), false);
}

/* Repaint the overlay surfaces. `with_graphs` selects whether the heavy
 * graph surfaces are repainted too; the text surface is always repainted.
 * Graph repaint is throttled separately (much slower) because QPainter on
 * the render thread stalls the whole video pipeline. */
static void nrg_fa_repaint(nrg_fa_filter *f, bool with_text, bool with_graphs)
{
	double fps;
	double ft;
	uint64_t nt;
	uint64_t dt;
	uint64_t tt;
	double chg;
	double wfps;
	bool measured;
	std::vector<double> fps_hist;
	std::vector<double> ft_hist;
	std::vector<uint8_t> tear_hist;
	std::vector<uint8_t> tear_fps_hist;
	{
		std::lock_guard<std::mutex> lk(f->mtx);
		fps = f->pub_fps;
		ft = f->pub_frametime_ms;
		nt = f->pub_new_total;
		dt = f->pub_dup_total;
		tt = f->pub_tear_total;
		chg = f->pub_chg;
		wfps = f->pub_win_fps;
		measured = f->pub_measured;
		fps_hist = f->pub_fps_hist;
		ft_hist = f->pub_ft_hist;
		tear_hist = f->pub_tear_hist;
		tear_fps_hist = f->pub_tear_fps_hist;
	}

	const int pad = 6;
	QFont font(QString::fromStdString(f->font_face), f->font_size);
	font.setBold((f->font_flags & OBS_FONT_BOLD) != 0);
	font.setItalic((f->font_flags & OBS_FONT_ITALIC) != 0);
	QFontMetrics fm(font);
	/* Graph captions use their own font, always independent of the FPS
     * stats font: empty face / zero size fall back to fixed defaults
     * (Impact 15), never to a scaled copy of the stats font. Changing
     * the stats font must not resize the graphs and vice versa. */
	const std::string &gface = f->graph_font_face.empty() ? "Impact" : f->graph_font_face;
	const int gsize = f->graph_font_size > 0 ? f->graph_font_size : 15;
	const uint32_t gflags = f->graph_font_size > 0 ? f->graph_font_flags : 0;
	QFont sfont(QString::fromStdString(gface), gsize);
	sfont.setBold((gflags & OBS_FONT_BOLD) != 0);
	sfont.setItalic((gflags & OBS_FONT_ITALIC) != 0);

	/* ---- text surface (corner stats: FPS / ms / chg / counts) ----
     * Repainted at its own rate (stats_fps), independent of the graphs. */
	if (with_text) {
		char l1[64], l2[64], l3[64], l4[96], l5[64];
		if (measured) {
			/* The main FPS readout shows the 1 s window rate (win_fps),
			 * NOT the EMA: the EMA converges too slowly for consoles with
			 * wildly varying framerates (PS3 12-30 fps with pauses) and
			 * kept showing inflated values (e.g. 49 while the window read
			 * 30). win_fps is the same value the log line reports. */
			std::snprintf(l1, sizeof(l1), "FPS %.2f", wfps > 0.0 ? wfps : fps);
			std::snprintf(l2, sizeof(l2), "%.2f ms", ft);
			std::snprintf(l3, sizeof(l3), "chg %.2f%%", chg * 100.0);
			std::snprintf(l4, sizeof(l4), "new %llu | dup %llu",
				      (unsigned long long)nt, (unsigned long long)dt);
			std::snprintf(l5, sizeof(l5), "tear %llu", (unsigned long long)tt);
		} else {
			std::snprintf(l1, sizeof(l1), "FPS --");
			std::snprintf(l2, sizeof(l2), "--");
			std::snprintf(l3, sizeof(l3), "chg --");
			std::snprintf(l4, sizeof(l4), "measuring...");
			std::snprintf(l5, sizeof(l5), "tear --");
		}

		/* assemble the visible lines (l1/FPS is always shown) */
		std::vector<const char *> lines;
		lines.push_back(l1);
		if (f->show_frametime)
			lines.push_back(l2);
		if (f->show_chg)
			lines.push_back(l3);
		if (f->show_newdup)
			lines.push_back(l4);
		if (f->show_tear)
			lines.push_back(l5);
		const int nlines = (int)lines.size();

		const int line_h = fm.height();
		int text_w = 0;
		for (int i = 0; i < nlines; i++)
			text_w = std::max(text_w, fm.horizontalAdvance(QString::fromLatin1(lines[i])));

		const int w = text_w + pad * 2;
		const int h = line_h * nlines + pad * 2;
		/* Round the surface width up to a 256 px grid: the counter lines
         * (new/dup/tear totals) keep growing, so the width changes
         * whenever a counter gains a digit. Without rounding,
         * surface_upload would destroy+recreate the GPU texture on the
         * render thread dozens of times per second and stall the 4K
         * pipeline (preview 60 -> 30 fps). The texture is a bit wider
         * than the text; the extra pixels are transparent and
         * invisible, and the TL anchor (position 0) draws from the
         * left edge so the layout is unchanged. */
		const int w_tex = ((std::max(w, 1) + 255) / 256) * 256;
		const int h_tex = std::max(h, 1);

		QImage img(w_tex, h_tex, QImage::Format_RGBA8888);
		img.fill(Qt::transparent);

		QPainter painter(&img);
		int br, bg, bb, ba;
		split_color(f->bg_color, &br, &bg, &bb, &ba);
		const int alpha = f->text_bg_opacity * 255 / 100;
		if (alpha > 0) {
			painter.setBrush(QColor(br, bg, bb, alpha));
			painter.setPen(Qt::NoPen);
			painter.drawRoundedRect(0, 0, img.width(), img.height(), 4, 4);
		}
		int tr, tg, tb, ta;
		split_color(f->text_color, &tr, &tg, &tb, &ta);
		painter.setFont(font);
		painter.setPen(QColor(tr, tg, tb, ta));
		int yy = fm.ascent() + pad;
		for (int i = 0; i < nlines; i++) {
			painter.drawText(pad, yy, QString::fromLatin1(lines[i]));
			yy += line_h;
		}
		painter.end();

		f->repaint_text_img = std::move(img);
	}

	/* ---- graph surfaces (fps and frametime are separate) ---- */
	if (with_graphs) {
		if (f->show_fps_graph) {
			const int gw = (int)f->fps_graph_w;
			const int gh = (int)f->fps_graph_h;

			QImage img(gw, gh, QImage::Format_RGBA8888);
			img.fill(Qt::transparent);
			QPainter painter(&img);
			int br, bg, bb, ba;
			split_color(f->bg_color, &br, &bg, &bb, &ba);
			const int alpha = f->fps_bg_opacity * 255 / 100;
			if (alpha > 0) {
				painter.setBrush(QColor(br, bg, bb, alpha));
				painter.setPen(Qt::NoPen);
				painter.drawRoundedRect(0, 0, img.width(), img.height(), 4, 4);
			}
			overlay_draw_graph(painter, fps_hist, tear_fps_hist, 0, 0, gw, gh, f->fps_graph_color,
					   f->bg_color, f->fps_axis_max, 3, "FPS", sfont, f->text_color, 0,
					   f->fps_vgrid_step);
			painter.end();
			f->repaint_fps_img = std::move(img);
		}

		if (f->show_ft_graph) {
			const int gw = (int)f->ft_graph_w;
			const int gh = (int)f->ft_graph_h;

			QImage img2(gw, gh, QImage::Format_RGBA8888);
			img2.fill(Qt::transparent);
			QPainter painter2(&img2);
			int br2, bg2, bb2, ba2;
			split_color(f->bg_color, &br2, &bg2, &bb2, &ba2);
			const int alpha2 = f->ft_bg_opacity * 255 / 100;
			if (alpha2 > 0) {
				painter2.setBrush(QColor(br2, bg2, bb2, alpha2));
				painter2.setPen(Qt::NoPen);
				painter2.drawRoundedRect(0, 0, img2.width(), img2.height(), 4, 4);
			}
			overlay_draw_graph(painter2, ft_hist, tear_hist, 0, 0, gw, gh, f->ft_graph_color, f->bg_color,
					   f->ft_axis_max, 3, "Frame time (ms)", sfont, f->text_color, 2, 0);
			painter2.end();
			f->repaint_ft_img = std::move(img2);
		}
	}
}

/* Draw one prepared surface at its configured anchor. */
static void draw_surface(nrg_fa_filter *f, nrg_fa_filter::surf_t *sf, int position, int off_x, int off_y)
{
	if (!sf->tex || !f->draw_tech)
		return;

	int x = 0, y = 0;
	nrg_fa_anchor((int)f->width, (int)f->height, (int)sf->w, (int)sf->h, position, off_x, off_y, &x, &y);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
	gs_technique_begin(f->draw_tech);
	gs_technique_begin_pass(f->draw_tech, 0);
	if (f->draw_image)
		gs_effect_set_texture(f->draw_image, sf->tex);
	gs_matrix_push();
	gs_matrix_translate3f((float)x, (float)y, 0.0f);
	gs_draw_sprite(sf->tex, 0, sf->w, sf->h);
	gs_matrix_pop();
	gs_technique_end_pass(f->draw_tech);
	gs_technique_end(f->draw_tech);
	gs_blend_state_pop();
}

/* Draw the frame into the filter texrender and composite the overlays on top.
 * Always renders with the OBS base effect (which has the "image" param), the
 * same pattern used by mask-filter.c — this eliminates the per-frame
 * "effect_setval_inline: invalid param" log spam caused by NULL effect params. */
static void nrg_fa_video_render(void *data, gs_effect_t *effect)
{
	auto *f = (nrg_fa_filter *)data;
	(void)effect;

	if (f->bypass_render) {
		/* Debug: pure pass-through. The full 4K texrender+blit pass per
         * frame is the heaviest GPU work this filter does; skipping it
         * isolates CPU analysis cost (filter_video) from GPU render cost. */
		obs_source_skip_video_filter(f->context);
		return;
	}
	/* ALLOW direct rendering: this filter only composites an overlay on
     * top of the source, it does not modify the image, so the source can
     * be drawn straight into the current render target. OBS falls back to
     * an intermediate texrender automatically when the pipeline requires
     * it (e.g. async sources). This removes a full 4K texture pass per
     * frame that was causing preview/recording stutter.
     *
     * NOTE: do NOT call obs_source_skip_video_filter() on the normal
     * path. skip_video_filter renders the source directly into the
     * current target; calling it and then process_filter_begin/tech_end
     * (which renders the source again via render_filter_bypass) draws
     * every 4K frame TWICE and halves the preview fps (60 -> 30). */
	if (!obs_source_process_filter_begin(f->context, GS_RGBA, OBS_ALLOW_DIRECT_RENDERING)) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	gs_effect_t *def = f->draw_effect;
	if (!def) {
		def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		f->draw_effect = def;
		f->draw_tech = gs_effect_get_technique(def, "Draw");
		f->draw_image = gs_effect_get_param_by_name(def, "image");
	}
	if (!f->render_diag_done) {
		f->render_diag_done = true;
		blog(LOG_INFO,
		     "[nrg-framerate] render init: effect=%p tech=%p image=%p (text "
		     "%ux%u)",
		     (void *)def, (void *)f->draw_tech, (void *)f->draw_image, f->surf_text.w, f->surf_text.h);
	}

	obs_source_process_filter_tech_end(f->context, def, f->width, f->height, "Draw");

	/* Upload any freshly painted surfaces produced by the background
     * repaint thread (QPainter never runs on the render thread, so the
     * overlay cannot stall the video pipeline). */
	if (f->repaint_dirty.exchange(false)) {
		std::lock_guard<std::mutex> lk(f->repaint_mtx);
		if (!f->repaint_text_img.isNull())
			surface_upload(&f->surf_text, f->repaint_text_img);
		if (!f->repaint_fps_img.isNull())
			surface_upload(&f->surf_fps, f->repaint_fps_img);
		if (!f->repaint_ft_img.isNull())
			surface_upload(&f->surf_ft, f->repaint_ft_img);
	}

	draw_surface(f, &f->surf_text, f->position, f->offset_x, f->offset_y);
	if (f->show_fps_graph)
		draw_surface(f, &f->surf_fps, f->fps_pos, f->fps_off_x, f->fps_off_y);
	if (f->show_ft_graph)
		draw_surface(f, &f->surf_ft, f->ft_pos, f->ft_off_x, f->ft_off_y);

	/* Do NOT call obs_source_process_filter_end here: it re-blits the
     * unmodified input texture over the overlay (a second render_filter_tex
     * pass). The frame is already complete: tech_end blitted the input and
     * the overlay sprite was drawn on top. */
}

bool obs_module_load(void)
{
	struct obs_source_info info = {0};
	info.id = "nrg_framerate_analyzer";
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = nrg_fa_get_name;
	info.create = nrg_fa_create;
	info.destroy = nrg_fa_destroy;
	info.update = nrg_fa_update;
	info.get_defaults = nrg_fa_defaults;
	info.get_properties = nrg_fa_properties;
	info.filter_video = nrg_fa_filter_video;
	info.video_render = nrg_fa_video_render;

	obs_register_source(&info);

	blog(LOG_INFO, "[nrg-framerate] plugin loaded (version %s)", NRG_FA_VERSION);
	return true;
}
