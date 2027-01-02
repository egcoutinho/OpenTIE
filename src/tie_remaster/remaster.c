#include "tie_remaster/remaster.h"
#include <stdio.h>
#include <string.h>

#include "aeron/compat/host.h"
#include "aeron/scene/blend_ramp.h"
#include "aeron/scene/present.h"
#include "aeron/vfs.h"
#include "tie_remaster/briefing_map.h"
#include "tie_remaster/flight/cockpit/renderer.h"
#include "tie_remaster/flight/inflight_map.h"
#include "tie_remaster/flight/map_art.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/renderer.h"
#include "tie_remaster/integration/snapshot_adapter.h"
#include "tie_remaster/scene2d/cursor.h"
#include "tie_remaster/scene2d/cutscene.h"
#include "tie_remaster/scene2d/map.h"
#include "tie_remaster/scene2d/snapshot_merge.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_remaster/scene2d/text.h"
#include "tie_remaster/scene2d/viewport.h"
#include "tie_runtime/audio/config.h"
#include "tie_runtime/diagnostics/diagnostics.h"
#include "tie_runtime/display/classic_display.h"
#include "tie_runtime/display/classic_framebuffer.h"
#include "tie_runtime/flight_assets/assets.h"
#include "tie_runtime/flight_assets/model_types.h"
#include "tie_runtime/flight_assets/source.h"
#include "tie_runtime/hooks/hyperspace_jump.h"
#include "tie_runtime/input/input.h"
#include "tie_runtime/presentation/presentation.h"
#include "tie_runtime/runtime/exports.h"
#include "tie_runtime/runtime/profile.h"
#include "tie_runtime/snapshot/snapshot.h"
#include "tie_runtime/storage/storage.h"

#define TIE_REMASTER_2D_RT_FORMAT AERON_TEXTURE_FORMAT_RGBA8_SRGB

/* With alpha, which the cockpit's screens need while they are drawn apart from the scene, in the hyperspace jump. */
#define TIE_FLIGHT_RT_FORMAT AERON_TEXTURE_FORMAT_RGBA16_FLOAT
#define TIE_FLIGHT_PRESENT_RT_FORMAT AERON_TEXTURE_FORMAT_RGBA16_FLOAT

/* Large enough for the scaled 32-pixel Landru cursor and hotspot headroom. */
#define CURSOR_RT_DIM 512

typedef enum TieRemasterViewMode {
	TIE_REMASTER_VIEW_CLASSIC = 0,
	TIE_REMASTER_VIEW_SPLIT,
	TIE_REMASTER_VIEW_HD,
} TieRemasterViewMode;

/* Split view is a debug-only comparison aid; production toggles the two full-screen modes. */
static TieRemasterViewMode TieRemaster_NextViewMode(TieRemasterViewMode selected) {
#if !defined(NDEBUG)
	return (TieRemasterViewMode)((selected + 1) % 3);
#else
	return selected == TIE_REMASTER_VIEW_CLASSIC ? TIE_REMASTER_VIEW_HD : TIE_REMASTER_VIEW_CLASSIC;
#endif
}

static bool TieRemaster_KeyActiveThisFrame(const AeronInputSnapshot* input, AeronKey key) {
	return input->key_down[key] || input->key_pressed[key] || input->key_released[key];
}

static bool TieRemaster_ModifierActiveThisFrame(const AeronInputSnapshot* input) {
	static const AeronKey modifiers[] = {
		AERON_KEY_LSHIFT, AERON_KEY_RSHIFT, AERON_KEY_LCTRL, AERON_KEY_RCTRL,
		AERON_KEY_LALT,   AERON_KEY_RALT,   AERON_KEY_LGUI,  AERON_KEY_RGUI,
	};
	for (size_t i = 0; i < sizeof modifiers / sizeof modifiers[0]; ++i) {
		if (TieRemaster_KeyActiveThisFrame(input, modifiers[i]))
			return true;
	}
	return false;
}

/* What the game drew last on a screen, without the inside of the briefing's map, which is drawn from the snapshot's
 * brief_map. It is kept because the map moves in between the game's draws, and the screen is drawn again with it. */
typedef struct TieRemasterDraws {
	TieScene2dActorView views[TIE_MAX_DRAWS_2D];
	TieUIText ui_texts[TIE_MAX_UI_TEXTS];
	TiePaintCmd paint_cmds[TIE_MAX_PAINT_CMDS];
	int view_count, ui_text_count, paint_cmd_count;
	int cel;
	bool has_film; /* the snapshot names the film that they belong to */
	bool has_map;
	int map_z;			/* what was drawn before it has a lower number */
	float map_progress; /* the brief_map's when the screen was drawn */
} TieRemasterDraws;

typedef struct TieRemaster2D {
	TieScene2dCutscene* cutscene;
	TieScene2dTextRenderer* text;
	TieScene2dMapRenderer* map;
	AeronRenderTarget* target;
	AeronRenderTarget* retired_target;
	AeronDrawList2D* draw_list;
	int target_width;
	int target_height;
	uint32_t render_generation;

	/* The screens that the Remastered importer restored. They take the place of `cutscene` when there is no
	 * remaster_dir, with a text renderer of their own, so that the flight's keeps its fonts. */
	AeronVfs* screens_vfs; /* NULL while they aren't in use */
	TieScene2dTextRenderer* screens_text;
	bool screens_tried; /* they were looked for since the mode's last change, screens_generation */
	unsigned screens_generation;
	char picture_tag[64]; /* the scene that `target` shows; empty when it has no restored screen */
	bool picture_shown;
	bool picture_fading; /* it was shown, and it is fading out */
	TieRemasterDraws draws;
} TieRemaster2D;

typedef struct TiePresentationCursor {
	TieScene2dCursorRenderer* renderer;
	AeronRenderTarget* target;
	AeronDrawList2D* draw_list;
	uint32_t palette[256];
	float scale_x;
	float scale_y;
	int16_t hot_x;
	int16_t hot_y;
	int16_t width;
	int16_t height;
	uint8_t kind;
	bool rendered;
} TiePresentationCursor;

typedef struct TieRemasterFlight {
	TieFlightRenderer* renderer;
	TieCockpitRenderer* cockpit;
	AeronRenderTarget* present_target;
	int target_width;
	int target_height;
	uint32_t render_generation;
	uint32_t last_flight_frame;
	uint32_t last_mission_generation;
	int32_t last_training_score;
	int32_t last_training_bonus;
	uint8_t last_camera_valid;
	uint8_t last_training_bonus_active;
	uint8_t last_training_timer_min;
	uint8_t last_training_timer_sec;
	uint8_t last_flight_screen;
	uint8_t last_replay_mode;
	uint64_t last_replay_pod_hash;
	uint64_t last_message_hash;
	unsigned last_mode_generation;
	bool rendered;
	bool force_render;
	bool render_suspended;
	bool shown; /* in the last frame, it or its map */

	/* The in-flight map has a picture of its own, so that the flight's is still there when the map closes. */
	TieInflightMap* map; /* NULL if it couldn't be made: the original map shows then */
	AeronRenderTarget* map_target; /* NULL until the map opens */
	uint32_t map_render_generation;
	uint32_t map_revision;
	unsigned map_mode_generation;
	bool after_map; /* the flight hasn't been drawn since the map was open */
	uint32_t map_flight_frame; /* the flight's frame when it was */
} TieRemasterFlight;

typedef struct TieRemasterState {
	bool initialized;
	uint64_t host_elapsed_us;
	bool aspect_correct_legacy_scenes;
	TieRemasterViewMode view_mode;
	TieRemasterViewMode pending_view_mode;
	uint64_t pending_classic_frame_serial;
	bool pending_view_mode_valid;
	unsigned view_generation; /* TieRemasteredMode_Generation when the view was last checked */
	bool had_focus;
	uint64_t focus_us; /* when the window last got the focus */
	AeronBlendRamp blend;
	bool overlay_was_frozen;
	char last_scene_tag[64];
	TieVideoOptions video_options;
	bool video_options_pending;
	TieRemasterConfig config;
	const TieFlightAssetSource* assets;
	bool flight_rebuild_pending;
	uint32_t loading_generation_seen;
	uint32_t loading_generation_prepared;
	TieMapArt* map_art; /* for the in-flight map and the briefing's; NULL if it couldn't be made */
	TieRemaster2D scene2d;
	TieRemasterFlight flight;
	TiePresentationCursor cursor;
} TieRemasterState;

static TieRemasterState g_remaster;
/* Kept apart from g_remaster, which starting the renderer clears. */
static bool g_hd_opening = true;

static void TieRemaster_SnapshotLandruSource(const TieSnapshot* snapshot, int* source_w, int* source_h,
											 uint8_t* source_pixel_aspect) {
	*source_w = snapshot && snapshot->landru_coord_w ? snapshot->landru_coord_w : CLASSIC_FB_W;
	*source_h = snapshot && snapshot->landru_coord_h ? snapshot->landru_coord_h : CLASSIC_FB_H;
	*source_pixel_aspect =
		snapshot ? snapshot->landru_pixel_aspect : TIE_SCENE2D_VIEWPORT_PIXEL_ASPECT_VGA_4_3;
}

static TieScene2dTextSpace TieRemaster_LandruTextSpace(int source_w, int source_h) {
	return (TieScene2dTextSpace) {
		.classic_w = source_w,
		.classic_h = source_h,
		.atlas_scale_x = 2880.0f / (float)source_w,
		.atlas_scale_y = 2160.0f / (float)source_h,
		.space_between_classic = 1.0f,
		.fit = TIE_SCENE2D_TEXT_FIT_LETTERBOX_4_3,
	};
}

#if !defined(__APPLE__)
static float TieRemaster_SdrContentGammaDecode(TieSdrContentGamma gamma) {
	switch (gamma) {
		case TIE_SDR_CONTENT_GAMMA_2_2:
			return 2.2f;
		case TIE_SDR_CONTENT_GAMMA_2_4:
			return 2.4f;
		case TIE_SDR_CONTENT_GAMMA_SRGB:
			return 0.0f;
	}
	return 0.0f;
}
#endif

static bool TieRemaster_ApplyPendingVideoOptions(void) {
	if (!g_remaster.video_options_pending)
		return true;

	g_remaster.video_options_pending = false;
	const TieVideoOptions* options = &g_remaster.video_options;
	if (!Aeron_SetOutputHdr(options->hdr ? 1 : 0)) {
		Aeron_RequestFatalRendererError("HDR output configuration");
		return false;
	}
#if !defined(__APPLE__)
	Aeron_SetOutputSdrContentGamma(TieRemaster_SdrContentGammaDecode(options->sdr_content_gamma));
	Aeron_SetOutputPaperWhiteNits(options->paper_white_auto ? 0.0f : options->paper_white_nits);
#endif
	if (g_remaster.flight.renderer &&
		!TieFlightRenderer_ApplyQuality(
			g_remaster.flight.renderer, options->ssao_quality, options->shadows_enabled,
			options->shadow_atlas_size, options->fsr_mode, options->fsr_sharpness,
			options->motion_blur_quality, options->motion_blur_shutter, options->msaa_samples))
		return false;
	TieFlightRenderer_SetStarfieldStyle(g_remaster.flight.renderer, options->starfield_style);
	return true;
}

static bool TieRemaster_LoadSharedText(AeronCommandBuffer* cmd, const char* remaster_dir) {
	char atlas_path[1024];
	snprintf(atlas_path, sizeof atlas_path, "%s/assets/fonts/subtitle/font8", remaster_dir);
	g_remaster.scene2d.text = TieScene2dTextRenderer_Init(cmd, TIE_REMASTER_2D_RT_FORMAT, atlas_path);
	if (!g_remaster.scene2d.text) {
		if (!Aeron_FatalErrorRequested())
			Aeron_LogWarn("tie.assets", "subtitle atlas unavailable at %s", atlas_path);
		return !Aeron_FatalErrorRequested();
	}
	static const struct {
		int slot;
		const char* subpath;
		const char* fail_hint;
	} optional_fonts[] = {
		{ 1, "subtitle/font6", "small UI text will render at font8 size" },
		{ 2, "subtitle/font18", "Landru font18 will render at font8 size" },
		{ 3, "subtitle/font12", "Landru font12 will render at font8 size" },
		{ 4, "title/helv20", "title crawl will render at font8 size" },
		{ TIE_SCENE2D_TEXT_RENDERER_FONT_SLOT_COCKPIT_MICRO, "cockpit/micro64",
		  "HUD digits will render in subtitle font" },
		{ TIE_SCENE2D_TEXT_RENDERER_FONT_SLOT_COCKPIT_TINY, "cockpit/tiny64",
		  "HUD text will render in subtitle font" },
	};

	for (size_t i = 0; i < sizeof optional_fonts / sizeof optional_fonts[0]; ++i) {
		char path[1024];
		snprintf(path, sizeof path, "%s/assets/fonts/%s", remaster_dir, optional_fonts[i].subpath);
		if (!TieScene2dTextRenderer_LoadFont(g_remaster.scene2d.text, cmd, (uint8_t)optional_fonts[i].slot,
											 path)) {
			Aeron_LogWarn("tie.assets", "font atlas unavailable at %s; %s", path,
						  optional_fonts[i].fail_hint);
		}
	}
	return !Aeron_FatalErrorRequested();
}

static bool TieRemaster_CreateScene2dTarget(AeronCommandBuffer* cmd, int target_width, int target_height,
											uint32_t render_generation) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	scene->target = Aeron_CreateRenderTarget(&(AeronRenderTargetDesc) {
		.width = target_width,
		.height = target_height,
		.format = TIE_REMASTER_2D_RT_FORMAT,
		.sample_count = AERON_SAMPLE_COUNT_1,
	});
	if (!scene->target) {
		Aeron_RequestFatalRendererError("remaster 2D target creation");
		return false;
	}
	scene->target_width = target_width;
	scene->target_height = target_height;
	scene->render_generation = render_generation;
	/* The opening SNAP_ON fade can preserve this target before its first
	 * scene draw. Seed transparent contents so that preservation never
	 * samples a newly allocated texture with undefined contents. */
	AeronRenderPass* initial_clear = Aeron_BeginRenderPass(&(AeronRenderPassDesc) {
		.color_target = scene->target,
		.clear_color = 1,
		.clear_color_rgba = { 0.0f, 0.0f, 0.0f, 0.0f },
		.command_buffer = cmd,
	});
	if (!initial_clear) {
		Aeron_RequestFatalRendererError("remaster 2D target initialization");
		return false;
	}
	Aeron_EndRenderPass(initial_clear);
	return true;
}

static AeronDrawList2D* TieRemaster_CreateScene2dDrawList(void) {
	return AeronDrawList_Create(3 * TIE_MAX_UI_TEXTS * TIE_UI_TEXT_MAX_CHARS + 9 * TIE_MAX_PAINT_CMDS +
								2 * TIE_MAX_DRAWS_2D + TIE_MAX_TITLE_CRAWL_LINES);
}

static bool TieRemaster_InitScene2d(AeronCommandBuffer* cmd, const char* remaster_dir,
									const char* frontend_profile_id, int target_width, int target_height,
									uint32_t render_generation) {
	TieRemaster2D* scene = &g_remaster.scene2d;

	if (!TieRemaster_CreateScene2dTarget(cmd, target_width, target_height, render_generation))
		return false;
	if (!TieRemaster_LoadSharedText(cmd, remaster_dir))
		return false;

	scene->cutscene = TieScene2dCutscene_Init(remaster_dir, frontend_profile_id);
	if (!scene->cutscene) {
		if (Aeron_FatalErrorRequested())
			return false;
		Aeron_LogWarn("tie.cutscene", "authored cutscene content unavailable");
	}

	scene->map = TieScene2dMap_Init(cmd, TIE_REMASTER_2D_RT_FORMAT, scene->cutscene, scene->text);
	scene->draw_list = TieRemaster_CreateScene2dDrawList();
	if (!scene->map || !scene->draw_list) {
		if (!Aeron_FatalErrorRequested())
			Aeron_RequestFatalRendererError("remaster 2D resource creation");
		return false;
	}
	return true;
}

static bool TieRemaster_InitPresentationCursor(void) {
	TiePresentationCursor* cursor = &g_remaster.cursor;
	cursor->renderer = TieScene2dCursor_Init();
	cursor->draw_list = AeronDrawList_Create(8);
	cursor->target = Aeron_CreateRenderTarget(&(AeronRenderTargetDesc) {
		.width = CURSOR_RT_DIM,
		.height = CURSOR_RT_DIM,
		.format = TIE_REMASTER_2D_RT_FORMAT,
		.sample_count = AERON_SAMPLE_COUNT_1,
	});
	if (!cursor->renderer || !cursor->draw_list || !cursor->target) {
		if (!Aeron_FatalErrorRequested())
			Aeron_RequestFatalRendererError("cursor presentation resource creation");
		return false;
	}
	return true;
}

static bool TieRemaster_InitFlight(AeronCommandBuffer* cmd, const char* remaster_dir,
								   const TieRemasterConfig* config) {
	TieRemasterFlight* flight = &g_remaster.flight;
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation)
		return false;
	if (!g_remaster.scene2d.text) {
		g_remaster.scene2d.text = TieScene2dTextRenderer_Init(cmd, TIE_REMASTER_2D_RT_FORMAT, NULL);
		if (!g_remaster.scene2d.text) {
			Aeron_RequestFatalRendererError("flight text renderer initialization");
			return false;
		}
	}
	if (TieFlightAssetSource_IsRemastered(g_remaster.assets)) {
		const TieFlightAssetBundle* catalog = g_remaster.assets->catalog;
		AeronVfs* vfs = g_remaster.assets->vfs;
		const char* prefix = TieFlightAssets_ContentPrefix(catalog);
		const char* micro = TieFlightAssets_CockpitFont(catalog, false);
		const char* tiny = TieFlightAssets_CockpitFont(catalog, true);
		char path[TIE_FLIGHT_ASSET_PATH_MAX + 32];
		if (!micro || !tiny || snprintf(path, sizeof path, "%s/%s", prefix, micro) >= (int)sizeof path ||
			!TieScene2dTextRenderer_LoadFontVfs(g_remaster.scene2d.text, cmd,
												TIE_SCENE2D_TEXT_RENDERER_FONT_SLOT_COCKPIT_MICRO, vfs,
												AERON_VFS_ROOT_ASSET, path, 64u * 1024u * 1024u)) {
			Aeron_RequestFatalError("Flight Asset Error", "required GLB cockpit micro font failed to load");
			return false;
		}
		if (snprintf(path, sizeof path, "%s/%s", prefix, tiny) >= (int)sizeof path ||
			!TieScene2dTextRenderer_LoadFontVfs(g_remaster.scene2d.text, cmd,
												TIE_SCENE2D_TEXT_RENDERER_FONT_SLOT_COCKPIT_TINY, vfs,
												AERON_VFS_ROOT_ASSET, path, 64u * 1024u * 1024u)) {
			Aeron_RequestFatalError("Flight Asset Error", "required GLB cockpit tiny font failed to load");
			return false;
		}
	} else if (g_remaster.flight_rebuild_pending && remaster_dir) {
		static const struct {
			uint8_t slot;
			const char* path;
		} fonts[] = {
			{ TIE_SCENE2D_TEXT_RENDERER_FONT_SLOT_COCKPIT_MICRO, "tie_formats/fonts/cockpit/micro64" },
			{ TIE_SCENE2D_TEXT_RENDERER_FONT_SLOT_COCKPIT_TINY, "tie_formats/fonts/cockpit/tiny64" },
		};
		for (size_t index = 0; index < sizeof fonts / sizeof fonts[0]; ++index) {
			char path[1024];
			snprintf(path, sizeof path, "%s/%s", remaster_dir, fonts[index].path);
			if (!TieScene2dTextRenderer_LoadFont(g_remaster.scene2d.text, cmd, fonts[index].slot, path))
				Aeron_LogWarn("tie.assets", "cockpit font atlas unavailable at %s", path);
		}
	}
	flight->renderer =
		TieFlightRenderer_Init(presentation->render_width, presentation->render_height, TIE_FLIGHT_RT_FORMAT,
							   TIE_FLIGHT_PRESENT_RT_FORMAT, remaster_dir, g_remaster.assets, &config->render,
							   &config->pbr, &config->point_lights);
	if (!flight->renderer) {
		if (!Aeron_FatalErrorRequested())
			Aeron_RequestFatalRendererError("flight renderer initialization");
		return false;
	}

	int target_width = 0;
	int target_height = 0;
	TieFlightRenderer_GetRtDims(flight->renderer, &target_width, &target_height);
	flight->present_target = Aeron_CreateRenderTarget(&(AeronRenderTargetDesc) {
		.width = target_width,
		.height = target_height,
		.format = TIE_FLIGHT_PRESENT_RT_FORMAT,
		.sample_count = AERON_SAMPLE_COUNT_1,
	});
	if (!flight->present_target) {
		Aeron_RequestFatalRendererError("flight presentation target creation");
		return false;
	}
	flight->target_width = target_width;
	flight->target_height = target_height;
	flight->render_generation = presentation->render_generation;

	flight->cockpit = TieCockpitRenderer_Init(cmd, g_remaster.assets, (uint32_t)TIE_FLIGHT_RT_FORMAT,
											  g_remaster.scene2d.text);
	if (!flight->cockpit) {
		if (!Aeron_FatalErrorRequested())
			Aeron_RequestFatalRendererError("cockpit renderer initialization");
		return false;
	}

	TieCockpitRenderer_SetFlightRenderer(flight->cockpit, flight->renderer);
	TieFlightRenderer_SetCockpit(flight->renderer, flight->cockpit);
	if (!g_remaster.map_art)
		g_remaster.map_art = TieMapArt_Create();
	flight->map = TieInflightMap_Create(g_remaster.map_art);
	return true;
}

static void TieRemaster_ShutdownFlight(void) {
	TieRemasterFlight* flight = &g_remaster.flight;
	if (flight->cockpit)
		TieCockpitRenderer_Shutdown(flight->cockpit);
	if (flight->renderer)
		TieFlightRenderer_Shutdown(flight->renderer);
	if (flight->present_target)
		Aeron_DestroyRenderTarget(flight->present_target);
	TieInflightMap_Destroy(flight->map);
	if (flight->map_target)
		Aeron_DestroyRenderTarget(flight->map_target);
	memset(flight, 0, sizeof *flight);
}

static bool TieRemaster_RebuildFlight(AeronCommandBuffer* cmd) {
	TieRemaster_ShutdownFlight();
	if (!TieRemaster_InitFlight(cmd, g_remaster.config.remaster_dir, &g_remaster.config))
		return false;
	g_remaster.flight_rebuild_pending = false;
	return true;
}

static bool TieRemaster_Scene2dActive(void) {
	const TieRemaster2D* scene = &g_remaster.scene2d;
	if (scene->screens_vfs)
		return scene->picture_shown;
	return scene->target && scene->cutscene && TieRemasterSnapshot_HasScene2dBundle(scene->cutscene);
}

static bool TieRemaster_FlightActive(const TieSnapshot* snapshot) {
	return g_remaster.flight.renderer && g_remaster.flight.present_target && snapshot &&
		   snapshot->scene_kind == TIE_SCENE_FLIGHT;
}

static bool TieRemaster_PrepareLoadingFlightAssets(const TieSnapshot* snapshot) {
	if (!snapshot || snapshot->scene_kind != TIE_SCENE_FLIGHT_LOADING ||
		snapshot->mission_load_generation == 0) {
		return true;
	}

	const uint32_t generation = snapshot->mission_load_generation;
	if (g_remaster.loading_generation_seen != generation) {
		/* Let the first snapshot reach Present before doing potentially costly
		 * conversion and upload work on the following loading frame. */
		g_remaster.loading_generation_seen = generation;
		return true;
	}
	if (g_remaster.loading_generation_prepared == generation)
		return true;

	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd) {
		Aeron_RequestFatalRendererError("flight loading command-buffer acquisition");
		return false;
	}
	Aeron_GpuDebugPush(cmd, "TIE HD mission asset preparation");
	const bool renderer_ready = !g_remaster.flight_rebuild_pending || TieRemaster_RebuildFlight(cmd);
	const bool prepared = renderer_ready && g_remaster.flight.renderer &&
						  TieFlightRenderer_PrepareMissionAssets(g_remaster.flight.renderer, cmd, snapshot);
	Aeron_GpuDebugPop(cmd);
	if (!prepared || Aeron_FatalErrorRequested()) {
		Aeron_CancelCommandBuffer(cmd);
		if (!Aeron_FatalErrorRequested())
			Aeron_RequestFatalRendererError("flight loading asset preparation");
		return false;
	}
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_RequestFatalRendererError("flight loading asset submission");
		return false;
	}
	g_remaster.loading_generation_prepared = generation;
	return true;
}

static bool TieRemaster_PreparePendingFlightRenderer(const TieSnapshot* snapshot) {
	if (!g_remaster.flight_rebuild_pending || !snapshot || snapshot->scene_kind == TIE_SCENE_FLIGHT_LOADING)
		return true;
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd) {
		Aeron_RequestFatalRendererError("flight renderer rebuild command-buffer acquisition");
		return false;
	}
	Aeron_GpuDebugPush(cmd, "TIE HD flight renderer rebuild");
	const bool rebuilt = TieRemaster_RebuildFlight(cmd);
	Aeron_GpuDebugPop(cmd);
	if (!rebuilt || Aeron_FatalErrorRequested()) {
		Aeron_CancelCommandBuffer(cmd);
		if (!Aeron_FatalErrorRequested())
			Aeron_RequestFatalRendererError("flight renderer rebuild");
		return false;
	}
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_RequestFatalRendererError("flight renderer rebuild submission");
		return false;
	}
	return true;
}

static bool TieRemaster_FlightScreenImplemented(TieFlightScreen screen) {
	switch (screen) {
		case TIE_FLIGHT_SCREEN_NORMAL:
		case TIE_FLIGHT_SCREEN_REPLAY_VIEWER: /* in-game replay: HD world + replay pod, see replay_pod */
			return true;
		default:
			return false;
	}
}

static bool TieRemaster_FlightRequiresClassicScreen(const TieSnapshot* snapshot) {
	if (!snapshot)
		return false;
	/* The stand-alone film viewer (FILM panel) has no HD pod: it stays a classic screen. */
	if (snapshot->flight_screen == TIE_FLIGHT_SCREEN_REPLAY_VIEWER && !snapshot->replay_pod.active)
		return true;
	if (snapshot->flight_screen == TIE_FLIGHT_SCREEN_MAP)
		return !TieInflightMap_Available(g_remaster.flight.map);
	return !TieRemaster_FlightScreenImplemented((TieFlightScreen)snapshot->flight_screen);
}

typedef struct TieRemasterMapQuadContext {
	TieScene2dMapRenderer* map;
	const TieSnapshot* snapshot;
} TieRemasterMapQuadContext;

static void TieRemaster_EmitMapQuad(void* userdata, AeronDrawList2D* list, int viewport_width,
									int viewport_height) {
	TieRemasterMapQuadContext* context = (TieRemasterMapQuadContext*)userdata;
	TieScene2dMap_RecordOverlay(context->map, list, viewport_width, viewport_height, context->snapshot);
}

static bool TieRemaster_ResizeScene2dTarget(TieRemaster2D* scene, AeronCommandBuffer* cmd) {
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation || presentation->render_width <= 0 || presentation->render_height <= 0) {
		return false;
	}
	if (scene->render_generation == presentation->render_generation)
		return true;
	if (scene->target_width == presentation->render_width &&
		scene->target_height == presentation->render_height) {
		scene->render_generation = presentation->render_generation;
		return true;
	}

	AeronRenderTarget* new_target = Aeron_CreateRenderTarget(&(AeronRenderTargetDesc) {
		.width = presentation->render_width,
		.height = presentation->render_height,
		.format = TIE_REMASTER_2D_RT_FORMAT,
		.sample_count = AERON_SAMPLE_COUNT_1,
	});
	if (!new_target) {
		Aeron_RequestFatalRendererError("remaster 2D target resize");
		return false;
	}

	const float transparent[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	AeronDrawList_Begin(scene->draw_list, new_target, presentation->render_width, presentation->render_height,
						AERON_DRAWLIST2D_CLEAR, transparent);
	AeronDrawList_AddSprite(scene->draw_list, &(AeronDrawList2DSprite) {
												  .texture = Aeron_RenderTargetGetTexture(scene->target),
												  .src_u0 = 0.0f,
												  .src_v0 = 0.0f,
												  .src_u1 = 1.0f,
												  .src_v1 = 1.0f,
												  .dst_w = (float)presentation->render_width,
												  .dst_h = (float)presentation->render_height,
												  .tint = { 1.0f, 1.0f, 1.0f, 1.0f },
												  .blend = AERON_BLIT2D_BLEND_NONE,
												  .filter = AERON_BLIT2D_FILTER_LINEAR,
											  });
	if (!AeronDrawList_Prepare(scene->draw_list, cmd)) {
		Aeron_DestroyRenderTarget(new_target);
		Aeron_RequestFatalRendererError("remaster 2D resize preparation");
		return false;
	}
	AeronDrawList_Render(scene->draw_list, cmd);

	scene->retired_target = scene->target;
	scene->target = new_target;
	scene->target_width = presentation->render_width;
	scene->target_height = presentation->render_height;
	scene->render_generation = presentation->render_generation;
	return true;
}

static bool TieRemaster_ReconcileScene2dSizeOnly(void) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation || scene->render_generation == presentation->render_generation) {
		return presentation != NULL;
	}
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd) {
		Aeron_RequestFatalRendererError("remaster 2D resize command-buffer acquisition");
		return false;
	}
	if (scene->retired_target) {
		Aeron_DestroyRenderTarget(scene->retired_target);
		scene->retired_target = NULL;
	}
	if (!TieRemaster_ResizeScene2dTarget(scene, cmd)) {
		Aeron_CancelCommandBuffer(cmd);
		return false;
	}
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_RequestFatalRendererError("remaster 2D resize command-buffer submission");
		return false;
	}
	return true;
}

/* Whether a record is part of the briefing's map, which has a drawing of its own. */
static bool TieRemaster_IsInMap(const TieRemasterDraws* draws, const TieSnapshot* snapshot, int z) {
	return draws->has_map && z >= snapshot->brief_map.first_z && z < snapshot->brief_map.end_z;
}

/* Keeps what the game drew in this tick. */
static void TieRemaster_KeepDraws(const TieSnapshot* snapshot) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	TieRemasterDraws* draws = &scene->draws;
	const char *lfd = NULL, *film = NULL;
	const int count = TieRemasterSnapshot_BuildActorViews(draws->views, TIE_MAX_DRAWS_2D, &draws->cel, &lfd, &film);
	draws->view_count = draws->ui_text_count = draws->paint_cmd_count = 0;
	draws->has_film = film != NULL;
	draws->has_map = scene->screens_vfs && snapshot && snapshot->brief_map.drawn &&
					 TieMapArt_Available(g_remaster.map_art);
	draws->map_z = draws->has_map ? snapshot->brief_map.first_z : 0;
	for (int i = 0; i < count; ++i) {
		if (!TieRemaster_IsInMap(draws, snapshot, draws->views[i].z_order))
			draws->views[draws->view_count++] = draws->views[i];
	}
	for (int i = 0; snapshot && i < (int)snapshot->ui_text_count; ++i) {
		if (!TieRemaster_IsInMap(draws, snapshot, snapshot->ui_texts[i].z_order))
			draws->ui_texts[draws->ui_text_count++] = snapshot->ui_texts[i];
	}
	for (int i = 0; snapshot && i < (int)snapshot->paint_cmd_count; ++i) {
		if (!TieRemaster_IsInMap(draws, snapshot, snapshot->paint_cmds[i].z_order))
			draws->paint_cmds[draws->paint_cmd_count++] = snapshot->paint_cmds[i];
	}
}

static void TieRemaster_EmitBriefingMap(void* userdata, AeronDrawList2D* list, int viewport_width,
										int viewport_height) {
	TieBriefingMap_Draw(g_remaster.map_art, list, viewport_width, viewport_height, (const TieSnapshot*)userdata);
}

/* Draws what TieRemaster_KeepDraws kept. */
static bool TieRemaster_RenderScene2dTarget(const TieSnapshot* snapshot, bool full_frame, bool just_unfroze) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	const TieRemasterDraws* draws = &scene->draws;
	const TieScene2dActorView* views = draws->views;
	const int view_count = draws->view_count;
	const int current_cel = draws->cel;
	const char* lfd = draws->has_film ? snapshot->current_lfd_basename : NULL;
	const char* film = draws->has_film ? snapshot->current_film_name : NULL;
	TieScene2dTextRenderer* text = scene->screens_vfs ? scene->screens_text : scene->text;
	int source_w, source_h;
	uint8_t source_pixel_aspect;
	TieRemaster_SnapshotLandruSource(snapshot, &source_w, &source_h, &source_pixel_aspect);
	const TieScene2dTextSpace text_space = TieRemaster_LandruTextSpace(source_w, source_h);

	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd) {
		Aeron_RequestFatalRendererError("remaster 2D command-buffer acquisition");
		return false;
	}
	if (scene->retired_target) {
		Aeron_DestroyRenderTarget(scene->retired_target);
		scene->retired_target = NULL;
	}
	if (!TieRemaster_ResizeScene2dTarget(scene, cmd)) {
		Aeron_CancelCommandBuffer(cmd);
		return false;
	}

	const bool complete =
		TieScene2dCutscene_PrepUploads(scene->cutscene, cmd, lfd, film, current_cel, views, view_count);
	if (scene->screens_vfs && !complete) {
		Aeron_CancelCommandBuffer(cmd);
		return false; /* the original screen stays */
	}
	bool prepared = !text || TieScene2dTextRenderer_PrepTitleCrawl(text, cmd, snapshot);
	if (scene->map && snapshot) {
		prepared = TieScene2dMap_Prep(scene->map, cmd, snapshot, views, view_count, lfd, film, current_cel) &&
				   prepared;
	}
	if (!prepared || Aeron_FatalErrorRequested()) {
		Aeron_CancelCommandBuffer(cmd);
		if (!Aeron_FatalErrorRequested())
			Aeron_RequestFatalRendererError("remaster 2D resource preparation");
		return false;
	}

	/* The last thing that can fail and be tried without: what it loads is lost if `cmd` is cancelled. */
	if (draws->has_map && !TieMapArt_Load(g_remaster.map_art, cmd)) {
		Aeron_CancelCommandBuffer(cmd);
		return false;
	}

	bool tag_changed = !snapshot || strncmp(g_remaster.last_scene_tag, snapshot->scene_tag,
											sizeof g_remaster.last_scene_tag) != 0;
	if (snapshot) {
		memcpy(g_remaster.last_scene_tag, snapshot->scene_tag, sizeof g_remaster.last_scene_tag);
	}
	bool clear_target = full_frame || tag_changed || just_unfroze;
	bool has_work = snapshot && (draws->ui_text_count > 0 || draws->paint_cmd_count > 0 || view_count > 0 || (scene->map && snapshot->map.active) ||
								 snapshot->title_crawl_count > 0);
	if (!clear_target && !has_work) {
		if (!Aeron_SubmitCommandBuffer(cmd)) {
			Aeron_RequestFatalRendererError("remaster 2D upload command-buffer submission");
			return false;
		}
		return true;
	}

	bool opaque_background = lfd && film &&
							 TieScene2dCutscene_BundleMatchesSource(scene->cutscene, lfd, film, source_w,
																	source_h, source_pixel_aspect) &&
							 TieScene2dCutscene_BundleIsOpaque(scene->cutscene, lfd, film);
	const float clear[4] = {
		0.0f,
		0.0f,
		0.0f,
		opaque_background ? 1.0f : 0.0f,
	};
	AeronDrawList_Begin(scene->draw_list, scene->target, scene->target_width, scene->target_height,
						clear_target ? AERON_DRAWLIST2D_CLEAR : AERON_DRAWLIST2D_LOAD, clear);

	if (full_frame) {
		TieScene2dCutscene_RecordActorsInSource(scene->cutscene, scene->draw_list, scene->target_width,
												scene->target_height, source_w, source_h, source_pixel_aspect,
												lfd, film, current_cel, views, view_count);
		if (text && snapshot && draws->ui_text_count > 0) {
			TieScene2dTextRenderer_RecordInSpace(text, scene->draw_list, scene->target_width,
												 scene->target_height, &text_space, draws->ui_texts,
												 draws->ui_text_count, snapshot->palette);
		}
	} else {
		bool map_pending = scene->map && snapshot && snapshot->map.active;
		TieRemasterMapQuadContext map_context = { scene->map, snapshot };
		TieScene2dSnapshotMergeDispatch dispatch = {
			.views = views,
			.view_count = view_count,
			.ui_texts = draws->ui_texts,
			.ui_text_count = draws->ui_text_count,
			.paint_cmds = draws->paint_cmds,
			.paint_cmd_count = draws->paint_cmd_count,
			.palette = snapshot ? snapshot->screen_palette : NULL,
			.source_w = source_w,
			.source_h = source_h,
			.source_pixel_aspect = source_pixel_aspect,
			.accept_target = TIE_EMIT_TARGET_CUTSCENE,
			.cutscene = scene->cutscene,
			.text_renderer = text,
			.lfd = lfd,
			.film = film,
			.cur_cel = current_cel,
			.map_quad_z = map_pending ? (int)snapshot->map.start_z : 0,
			.emit_map_quad = map_pending ? TieRemaster_EmitMapQuad : NULL,
			.map_quad_userdata = &map_context,
		};
		if (draws->has_map) {
			dispatch.map_quad_z = draws->map_z;
			dispatch.emit_map_quad = TieRemaster_EmitBriefingMap;
			dispatch.map_quad_userdata = (void*)snapshot;
		}
		TieScene2dSnapshotDispatch_Run(scene->draw_list, scene->target_width, scene->target_height,
									   &dispatch);
	}

	if (text && snapshot && snapshot->title_crawl_count > 0) {
		TieScene2dTextRenderer_RecordTitleCrawl(text, scene->draw_list, scene->target_width,
												scene->target_height, snapshot, snapshot->palette);
	}
	if (!AeronDrawList_Prepare(scene->draw_list, cmd)) {
		Aeron_CancelCommandBuffer(cmd);
		Aeron_RequestFatalRendererError("remaster 2D draw-list preparation");
		return false;
	}
	AeronDrawList_Render(scene->draw_list, cmd);

	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_RequestFatalRendererError("remaster 2D command-buffer submission");
		return false;
	}
	return true;
}

/* Lets go of the restored screens; the original ones show. */
static void TieRemaster_CloseScreens(void) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	if (!scene->screens_vfs)
		return;
	if (scene->screens_text)
		TieScene2dTextRenderer_Shutdown(scene->screens_text);
	if (scene->cutscene)
		TieScene2dCutscene_Shutdown(scene->cutscene);
	AeronVfs_Destroy(scene->screens_vfs);
	scene->screens_text = NULL;
	scene->cutscene = NULL;
	scene->screens_vfs = NULL;
	scene->picture_tag[0] = '\0';
	scene->picture_shown = scene->picture_fading = false;
}

/* Makes what drawing the restored screens needs, before the first one. */
static bool TieRemaster_PrepareScreens(void) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation)
		return false;
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd) {
		Aeron_RequestFatalRendererError("restored screens command-buffer acquisition");
		return false;
	}
	bool ready = scene->target ||
				 TieRemaster_CreateScene2dTarget(cmd, presentation->render_width, presentation->render_height,
												 presentation->render_generation);
	if (ready && !scene->draw_list)
		scene->draw_list = TieRemaster_CreateScene2dDrawList();
	if (ready)
		scene->screens_text = TieScene2dTextRenderer_Init(cmd, TIE_REMASTER_2D_RT_FORMAT, NULL);
	if (scene->screens_text && !TieScene2dTextRenderer_LoadTitleFont(scene->screens_text, cmd)) {
		Aeron_LogWarn("tie.remastered", "cannot load the font of the opening's text; the original scene shows");
		TieScene2dCutscene_RejectBundle(scene->cutscene, "TITLE", "title");
	}
	if (scene->screens_text && !TieScene2dTextRenderer_LoadMenuFont(scene->screens_text, cmd)) {
		Aeron_LogWarn("tie.remastered", "cannot load the font of the restored screens; the original ones show");
		ready = false;
	}
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_RequestFatalRendererError("restored screens command-buffer submission");
		return false;
	}
	return ready && scene->draw_list && scene->screens_text;
}

/* Opens the restored screens when the game shows its first film in Remastered mode, and again after each change of the
 * mode or of its folder. A folder from an older import has none. */
static void TieRemaster_UpdateScreens(const TieSnapshot* snapshot) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	const char* folder = TieRemasteredMode_Folder();
	if (scene->cutscene && !scene->screens_vfs)
		return; /* remaster_dir has its own screens */
	if (scene->screens_tried && scene->screens_generation != TieRemasteredMode_Generation()) {
		TieRemaster_CloseScreens();
		scene->screens_tried = false;
	}
	if (!TieRemasteredMode_Active() || !folder || !snapshot || !snapshot->current_film_name[0])
		return;
	if (!scene->screens_tried) {
		char root[448]; /* the image cache takes paths of up to 511 bytes */
		scene->screens_tried = true;
		scene->screens_generation = TieRemasteredMode_Generation();
		if (snprintf(root, sizeof root, "%s/screens", folder) >= (int)sizeof root)
			return;
		scene->screens_vfs = AeronVfs_Create(&(AeronVfsConfig) { .asset_root = root });
		if (scene->screens_vfs &&
			AeronVfs_Exists(scene->screens_vfs, AERON_VFS_ROOT_ASSET, "TALK/films/brf_off/manifest.yaml"))
			scene->cutscene = TieScene2dCutscene_InitVfs(scene->screens_vfs, AERON_VFS_ROOT_ASSET, root, NULL);
		if (!scene->cutscene)
			TieRemaster_CloseScreens();
	}
	if (scene->screens_vfs && !scene->screens_text && TieRemasterSnapshot_HasScene2dBundle(scene->cutscene) &&
		!TieRemaster_PrepareScreens())
		TieRemaster_CloseScreens();
}

/* A scene without a restored screen, or whose screen the original replaces. */
static void TieRemaster_ForgetPicture(void) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	if (scene->picture_tag[0])
		TieScene2dCutscene_DropTextures(scene->cutscene);
	scene->picture_tag[0] = '\0';
	scene->picture_shown = scene->picture_fading = false;
}

/* Draws the restored film, and returns whether to show it. While the game fades the old picture out, that picture
 * stays; it also stays until the new film starts. */
static bool TieRemaster_FrameFilm(const TieSnapshot* snapshot) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	if (snapshot->dialog_open) {
		scene->picture_shown = false; /* the pilot's computer covers the film; the film comes back after it */
		return false;
	}
	TieScene2dActorView views[256];
	int cel = 0;
	const char *lfd = NULL, *film = NULL;
	(void)TieRemasterSnapshot_BuildActorViews(views, 256, &cel, &lfd, &film);
	/* The scene with the opening's text has no film, and its first cel is 0. */
	const bool started = cel != 0 || snapshot->title_crawl_count > 0;
	if (snapshot->fade.freeze_overlay || !started) {
		scene->picture_fading = scene->picture_shown;
		return scene->picture_shown && TieRemaster_ReconcileScene2dSizeOnly();
	}
	if (strcmp(scene->picture_tag, snapshot->scene_tag) != 0)
		TieRemaster_ForgetPicture();
	TieScene2dCutscene_SetVideoFrame(scene->cutscene, snapshot->video_frame);
	TieRemaster_KeepDraws(snapshot);
	if (!TieRemaster_RenderScene2dTarget(snapshot, true, true)) {
		if (!Aeron_FatalErrorRequested()) {
			Aeron_LogWarn("tie.remastered", "%s is incomplete in the Remastered folder; the original film shows",
						  snapshot->scene_tag);
			TieScene2dCutscene_DropTextures(scene->cutscene); /* their upload was cancelled */
			TieScene2dCutscene_RejectBundle(scene->cutscene, lfd, film);
		}
		TieRemaster_ForgetPicture();
		return false;
	}
	snprintf(scene->picture_tag, sizeof scene->picture_tag, "%s", snapshot->scene_tag);
	scene->picture_shown = true;
	scene->picture_fading = false;
	return true;
}

/* Whether what the game draws now is all in the restored screen: the pilot's computer opens over a dialogue. The inside
 * of the briefing's map can only be drawn with the imported icons. */
static bool TieRemaster_ScreenHasDraws(const TieSnapshot* snapshot) {
	const TieRemaster2D* scene = &g_remaster.scene2d;
	const TieRemasterDraws* draws = &scene->draws;
	return draws->has_map == (snapshot->brief_map.drawn != 0) &&
		   TieScene2dCutscene_NamesActors(scene->cutscene, snapshot->current_lfd_basename, snapshot->current_film_name,
										  draws->views, draws->view_count);
}

/* Draws the restored screen from what the game drew last. Returns false when it can't: the original shows. */
static bool TieRemaster_DrawScreen(const TieSnapshot* snapshot) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	if (TieRemaster_RenderScene2dTarget(snapshot, false, true)) {
		scene->draws.map_progress = snapshot->brief_map.progress;
		return true;
	}
	if (Aeron_FatalErrorRequested())
		return false;
	if (scene->draws.has_map && !TieMapArt_Available(g_remaster.map_art)) {
		TieScene2dCutscene_DropTextures(scene->cutscene); /* their upload was cancelled */
		TieRemaster_ForgetPicture();
		return false;
	}
	if (strcmp(snapshot->current_lfd_basename, "MAP") == 0) { /* the dialogues and the cutscenes stay restored */
		Aeron_LogWarn("tie.remastered", "%s is incomplete in the Remastered folder; the original map shows",
					  snapshot->scene_tag);
		TieScene2dCutscene_DropTextures(scene->cutscene); /* their upload was cancelled */
		TieScene2dCutscene_RejectBundle(scene->cutscene, snapshot->current_lfd_basename, snapshot->current_film_name);
		TieRemaster_ForgetPicture();
		return false;
	}
	Aeron_LogWarn("tie.remastered", "%s is incomplete in the Remastered folder; the original screens show",
				  snapshot->scene_tag);
	TieRemaster_CloseScreens();
	return false;
}

/* Whether the briefing's map has moved since the screen was drawn. The game itself draws only when it moves it again. */
static bool TieRemaster_MapMoves(const TieSnapshot* snapshot) {
	const TieRemaster2D* scene = &g_remaster.scene2d;
	const TieBriefMapState* map = &snapshot->brief_map;
	return scene->draws.has_map && map->active && map->moves && map->progress != scene->draws.map_progress &&
		   scene->picture_shown && !scene->picture_fading && !snapshot->dialog_open && !snapshot->fade.freeze_overlay &&
		   g_remaster.view_mode != TIE_REMASTER_VIEW_CLASSIC && strcmp(scene->picture_tag, snapshot->scene_tag) == 0;
}

/* Draws the restored screen whenever the game draws the original one, and returns whether to show it. The two change
 * together: a scene fades out its last picture while the next scene is already drawn, so the new screen waits for the
 * second half of the fade, and the old one stays until the end of the first half. */
static bool TieRemaster_FrameScreens(const TieSnapshot* snapshot) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	const bool has_screen = snapshot && TieRemasterSnapshot_HasScene2dBundle(scene->cutscene) &&
							(g_hd_opening || !TieScene2dCutscene_BundleIsOpening(scene->cutscene, snapshot->current_lfd_basename,
																				 snapshot->current_film_name));
	if (has_screen && snapshot->redraw_model == TIE_REDRAW_FULL_FRAME)
		return TieRemaster_FrameFilm(snapshot);
	if (has_screen && snapshot->draw_2D_count > 0) {
		TieRemaster_KeepDraws(snapshot);
		if (!TieRemaster_ScreenHasDraws(snapshot)) {
			TieRemaster_ForgetPicture(); /* the original screen shows until the dialogue draws again */
			return false;
		}
		if (!TieRemaster_DrawScreen(snapshot))
			return false;
		if (strcmp(scene->picture_tag, snapshot->scene_tag) != 0)
			scene->picture_shown = false;
		snprintf(scene->picture_tag, sizeof scene->picture_tag, "%s", snapshot->scene_tag);
		scene->picture_fading = false;
	} else if (has_screen && TieRemaster_MapMoves(snapshot) && !TieRemaster_DrawScreen(snapshot)) {
		return false;
	}
	if (snapshot && snapshot->fade.freeze_overlay) {
		scene->picture_fading = scene->picture_shown;
	} else if (!has_screen || scene->picture_fading || strcmp(scene->picture_tag, snapshot->scene_tag) != 0) {
		TieRemaster_ForgetPicture();
	} else {
		scene->picture_shown = true;
	}
	return scene->picture_shown;
}

static bool TieRemaster_RenderFlightTarget(const TieSnapshot* snapshot, int32_t delta_us,
										   uint64_t host_time_us, bool paused) {
	TieRemasterFlight* flight = &g_remaster.flight;
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation)
		return false;
	if (flight->render_generation != presentation->render_generation) {
		if (flight->target_width != presentation->render_width ||
			flight->target_height != presentation->render_height) {
			if (!TieFlightRenderer_EnsureOutputSize(flight->renderer, presentation->render_width,
													presentation->render_height)) {
				return false;
			}
			AeronRenderTarget* new_target = Aeron_CreateRenderTarget(&(AeronRenderTargetDesc) {
				.width = presentation->render_width,
				.height = presentation->render_height,
				.format = TIE_FLIGHT_PRESENT_RT_FORMAT,
				.sample_count = AERON_SAMPLE_COUNT_1,
			});
			if (!new_target) {
				if (!Aeron_FatalErrorRequested())
					Aeron_RequestFatalRendererError("flight target resize");
				return false;
			}
			Aeron_DestroyRenderTarget(flight->present_target);
			flight->present_target = new_target;
			flight->target_width = presentation->render_width;
			flight->target_height = presentation->render_height;
		}
		flight->render_generation = presentation->render_generation;
	}
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd) {
		Aeron_RequestFatalRendererError("flight command-buffer acquisition");
		return false;
	}

	bool ok = TieFlightRenderer_PrepareFrame(flight->renderer, cmd, TieSnapshot_Previous(), snapshot,
											 delta_us, host_time_us, paused);
	if (ok && flight->cockpit)
		ok = TieCockpitRenderer_Prepare(flight->cockpit, cmd, snapshot);
	if (Aeron_FatalErrorRequested())
		ok = false;
	if (ok)
		ok = TieFlightRenderer_RenderFrame(flight->renderer, cmd);

	if (ok) {
		AeronRenderPass* pass = Aeron_BeginRenderPass(&(AeronRenderPassDesc) {
			.color_target = flight->present_target,
			.clear_color = 1,
			.clear_color_rgba = { 0.0f, 0.0f, 0.0f, 0.0f },
			.command_buffer = cmd,
		});
		ok = pass != NULL;
		if (pass) {
			static const float tint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			TieFlightRenderer_Present(flight->renderer, cmd, pass, tint);
			Aeron_EndRenderPass(pass);
		}
	}
	if (!ok) {
		Aeron_CancelCommandBuffer(cmd);
		if (!Aeron_FatalErrorRequested())
			Aeron_RequestFatalRendererError("flight frame recording");
		return false;
	}
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_RequestFatalRendererError("flight command-buffer submission");
		return false;
	}
	return true;
}

static bool TieRemaster_FlightCameraValid(const TieSnapshot* snapshot) {
	return snapshot && snapshot->camera.fov_h_half_rad > 0.0f && snapshot->camera.fov_v_half_rad > 0.0f;
}

/* The paused replay screen changes (buttons, text) without the flight frame
 * counter moving, so the pod contents count as a reason to redraw. */
static uint64_t TieRemaster_ReplayPodHash(const TieSnapshot* snapshot) {
	if (!snapshot->replay_pod.active)
		return 0;
	uint64_t hash = 1469598103934665603ull;
	const uint8_t* bytes = (const uint8_t*)&snapshot->replay_pod;
	for (size_t i = 0; i < sizeof snapshot->replay_pod; ++i) {
		hash ^= bytes[i];
		hash *= 1099511628211ull;
	}
	return hash;
}

static bool TieRemaster_FlightRenderDue(const TieSnapshot* snapshot) {
	TieRemasterFlight* flight = &g_remaster.flight;
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	const bool camera_valid = TieRemaster_FlightCameraValid(snapshot);
	/* PORT: The bonus task suspends world motion, so flight_frame remains
	 * fixed while the timer and score continue changing. */
	const bool training_bonus_changed =
		(flight->last_training_bonus_active || snapshot->hud.training.bonus_active) &&
		(flight->last_training_bonus_active != snapshot->hud.training.bonus_active ||
		 flight->last_training_timer_min != snapshot->hud.training.timer_min ||
		 flight->last_training_timer_sec != snapshot->hud.training.timer_sec ||
		 flight->last_training_score != snapshot->hud.training.score ||
		 flight->last_training_bonus != snapshot->hud.training.bonus);
	return !flight->rendered || flight->force_render || !presentation ||
		   flight->render_generation != presentation->render_generation ||
		   flight->last_flight_frame != snapshot->flight_frame ||
		   flight->last_mission_generation != snapshot->mission_load_generation ||
		   flight->last_camera_valid != (uint8_t)camera_valid || training_bonus_changed ||
		   flight->last_flight_screen != snapshot->flight_screen ||
		   flight->last_replay_mode != snapshot->replay_mode ||
		   flight->last_replay_pod_hash != TieRemaster_ReplayPodHash(snapshot) ||
		   /* While the flight is paused, a floating message (the pause's own) and the Classic/Remastered switch still
		    * change the picture. */
		   flight->last_message_hash != TieCockpitRenderer_FloatingMessageHash(flight->cockpit, snapshot) ||
		   flight->last_mode_generation != TieRemasteredMode_Generation();
}

static void TieRemaster_FlightRenderCommitted(const TieSnapshot* snapshot) {
	TieRemasterFlight* flight = &g_remaster.flight;
	flight->rendered = true;
	flight->force_render = false;
	flight->last_flight_frame = snapshot->flight_frame;
	flight->last_mission_generation = snapshot->mission_load_generation;
	flight->last_camera_valid = (uint8_t)TieRemaster_FlightCameraValid(snapshot);
	flight->last_training_bonus_active = snapshot->hud.training.bonus_active;
	flight->last_training_timer_min = snapshot->hud.training.timer_min;
	flight->last_training_timer_sec = snapshot->hud.training.timer_sec;
	flight->last_training_score = snapshot->hud.training.score;
	flight->last_training_bonus = snapshot->hud.training.bonus;
	flight->last_flight_screen = snapshot->flight_screen;
	flight->last_replay_mode = snapshot->replay_mode;
	flight->last_replay_pod_hash = TieRemaster_ReplayPodHash(snapshot);
	flight->last_message_hash = TieCockpitRenderer_FloatingMessageHash(flight->cockpit, snapshot);
	flight->last_mode_generation = TieRemasteredMode_Generation();
}

/* Draws the in-flight map again if it changed. Returns false when it can't: the original map shows from then on. */
static bool TieRemaster_UpdateMapTarget(const TieSnapshot* snapshot) {
	TieRemasterFlight* flight = &g_remaster.flight;
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation)
		return false;
	const bool resized = !flight->map_target || flight->map_render_generation != presentation->render_generation;
	if (!resized && flight->map_revision == snapshot->flight_map.revision &&
		flight->map_mode_generation == TieRemasteredMode_Generation())
		return true;
	if (resized) {
		AeronRenderTarget* new_target = Aeron_CreateRenderTarget(&(AeronRenderTargetDesc) {
			.width = presentation->render_width,
			.height = presentation->render_height,
			.format = TIE_REMASTER_2D_RT_FORMAT,
			.sample_count = AERON_SAMPLE_COUNT_1,
		});
		if (!new_target) {
			if (!Aeron_FatalErrorRequested())
				Aeron_RequestFatalRendererError("in-flight map target creation");
			return false;
		}
		if (flight->map_target)
			Aeron_DestroyRenderTarget(flight->map_target);
		flight->map_target = new_target;
		flight->map_render_generation = presentation->render_generation;
		flight->map_revision = 0; /* it is empty: no drawing has this number */
	}
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd) {
		Aeron_RequestFatalRendererError("in-flight map command-buffer acquisition");
		return false;
	}
	Aeron_GpuDebugPush(cmd, "TIE HD in-flight map");
	const bool ok = TieInflightMap_Render(flight->map, cmd, flight->map_target, presentation->render_width,
										  presentation->render_height, snapshot);
	Aeron_GpuDebugPop(cmd);
	if (!ok || Aeron_FatalErrorRequested()) {
		Aeron_CancelCommandBuffer(cmd);
		return false;
	}
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_RequestFatalRendererError("in-flight map command-buffer submission");
		return false;
	}
	flight->map_revision = snapshot->flight_map.revision;
	flight->map_mode_generation = TieRemasteredMode_Generation();
	return true;
}

static void TieRemaster_SubmitMapLayer(float alpha) {
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation)
		return;
	AeronTextureLayerDesc layer = { 0 };
	layer.texture = Aeron_RenderTargetGetTexture(g_remaster.flight.map_target);
	layer.logical_rect = presentation->modern;
	layer.blend_mode = AERON_LAYER_BLEND_PREMULTIPLIED;
	layer.color_space = AERON_COLOR_SPACE_LINEAR_DISPLAY;
	layer.tint_enabled = 1;
	for (int i = 0; i < 4; ++i)
		layer.tint_rgba[i] = alpha;
	if (g_remaster.view_mode == TIE_REMASTER_VIEW_SPLIT)
		layer.scissor = presentation->split_scissor;
	if (!Aeron_SubmitTextureLayer(&layer))
		Aeron_RequestFatalRendererError("in-flight map layer submission");
}

static void TieRemaster_SubmitFlightLayer(float alpha) {
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation)
		return;
	AeronTextureLayerDesc layer = { 0 };
	layer.texture = Aeron_RenderTargetGetTexture(g_remaster.flight.present_target);
	layer.logical_rect = presentation->modern;
	layer.blend_mode = AERON_LAYER_BLEND_PREMULTIPLIED;
	layer.color_space = AERON_COLOR_SPACE_LINEAR_SRGB;
	layer.tint_enabled = 1;
	for (int i = 0; i < 4; ++i)
		layer.tint_rgba[i] = alpha;
	if (g_remaster.view_mode == TIE_REMASTER_VIEW_SPLIT) {
		layer.scissor = presentation->split_scissor;
	}
	if (!Aeron_SubmitTextureLayer(&layer))
		Aeron_RequestFatalRendererError("flight texture layer submission");
}

static void TieRemaster_DrawFlightToSwapchain(AeronCommandBuffer* command_buffer,
											  AeronRenderPass* render_pass, AeronRenderTarget* target,
											  int target_width, int target_height, void* userdata) {
	(void)target;
	(void)target_width;
	(void)target_height;
	TieFlightRenderer_PresentSwapchain((TieFlightRenderer*)userdata, command_buffer, render_pass);
}

static bool TieRemaster_SubmitDirectFlightLayer(void) {
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation ||
		!Aeron_CanRenderDirectToSwapchain(presentation->render_width, presentation->render_height))
		return false;
	const AeronSwapchainRenderLayerDesc layer = {
		.callback = TieRemaster_DrawFlightToSwapchain,
		.userdata = g_remaster.flight.renderer,
		.required_width = presentation->render_width,
		.required_height = presentation->render_height,
		.debug_label = "TIE HD flight direct present",
	};
	if (!Aeron_SubmitSwapchainRenderLayer(&layer)) {
		Aeron_RequestFatalRendererError("direct flight presentation");
		return false;
	}
	return true;
}

static void TieRemaster_SubmitScene2dLayers(const TieSnapshot* snapshot, float alpha) {
	TieRemaster2D* scene = &g_remaster.scene2d;
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation)
		return;
	float hd_factor = 1.0f;
	float fade_r = 0.0f;
	float fade_g = 0.0f;
	float fade_b = 0.0f;
	if (snapshot && snapshot->fade.kind == TIE_FADE_ACTIVE) {
		hd_factor = (float)snapshot->fade.hd_factor / 255.0f;
		fade_r = TieScene2dSrgb_ByteToLinear(snapshot->fade.r);
		fade_g = TieScene2dSrgb_ByteToLinear(snapshot->fade.g);
		fade_b = TieScene2dSrgb_ByteToLinear(snapshot->fade.b);
	}

	AeronTextureLayerDesc layer = { 0 };
	layer.texture = Aeron_RenderTargetGetTexture(scene->target);
	layer.logical_rect = presentation->modern;
	layer.blend_mode = AERON_LAYER_BLEND_PREMULTIPLIED;
	layer.color_space = AERON_COLOR_SPACE_LINEAR_DISPLAY;
	layer.tint_enabled = 1;
	layer.tint_rgba[0] = hd_factor * alpha;
	layer.tint_rgba[1] = hd_factor * alpha;
	layer.tint_rgba[2] = hd_factor * alpha;
	layer.tint_rgba[3] = alpha;
	layer.bias_rgba[0] = fade_r * (1.0f - hd_factor) * alpha;
	layer.bias_rgba[1] = fade_g * (1.0f - hd_factor) * alpha;
	layer.bias_rgba[2] = fade_b * (1.0f - hd_factor) * alpha;
	if (g_remaster.view_mode == TIE_REMASTER_VIEW_SPLIT) {
		layer.scissor = presentation->split_scissor;
	}
	if (!Aeron_SubmitTextureLayer(&layer)) {
		Aeron_RequestFatalRendererError("remaster 2D layer submission");
	}
}

typedef struct TieCursorLayerPlacement {
	float hotspot_x;
	float hotspot_y;
	float scale_x;
	float scale_y;
	float opacity;
	bool scissor_split;
} TieCursorLayerPlacement;

static bool TieRemaster_ResolveCursorLayerPlacement(const TieSnapshot* snapshot, bool scene2d_is_active,
													float scene2d_alpha, TieCursorLayerPlacement* out) {
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	const bool external = TieClassicDisplay_UsesExternalCursor();
	if (!snapshot || !snapshot->cursor.visible || snapshot->cursor.w <= 0 || snapshot->cursor.h <= 0 ||
		!presentation || !out || (!external && (!scene2d_is_active || scene2d_alpha <= 0.0f))) {
		return false;
	}

	const int source_w = snapshot->landru_coord_w ? snapshot->landru_coord_w : CLASSIC_FB_W;
	const int source_h = snapshot->landru_coord_h ? snapshot->landru_coord_h : CLASSIC_FB_H;
	if (source_w <= 0 || source_h <= 0)
		return false;
	const bool tie98_external = external && snapshot->frontend_profile_id == TIE_FRONTEND_PROFILE_TIE98;
	const bool presented_vga =
		external && g_remaster.aspect_correct_legacy_scenes && TieClassicFramebuffer_PresentedVga() != NULL;
	if (presented_vga && (source_w != CLASSIC_FB_W || source_h != CLASSIC_FB_H))
		return false;
	/* A restored screen is always 4:3, whatever the original picture under it is. */
	const bool restored_screen = external && g_remaster.scene2d.screens_vfs && scene2d_is_active &&
								 scene2d_alpha > 0.0f && source_w == CLASSIC_FB_W && source_h == CLASSIC_FB_H;
	const bool aspect_corrected_vga = presented_vga || restored_screen;

	AeronRectI source_rect = presentation->classic;
	if (tie98_external && !aspect_corrected_vga && source_w == CLASSIC_FB_W && source_h == CLASSIC_FB_H) {
		/* TIE98's VGA compatibility copy doubles the source into the middle
		 * 640x400 rows of its 640x480 render surface. */
		source_rect.y += presentation->classic.height * 40 / 480;
		source_rect.height = presentation->classic.height * 400 / 480;
	}

	float framebuffer_x = 0.0f;
	float framebuffer_y = 0.0f;
	TieInput_CursorFramebufferPosition(&framebuffer_x, &framebuffer_y);
	out->hotspot_x = source_rect.x + framebuffer_x * source_rect.width / (float)source_w;
	out->hotspot_y = source_rect.y + framebuffer_y * source_rect.height / (float)source_h;
	if (external) {
		if (aspect_corrected_vga || !tie98_external) {
			out->scale_x = source_rect.width / (float)source_w;
			out->scale_y = source_rect.height / (float)source_h;
		} else {
			/* The reused Landru artwork is a 16x16 VGA cursor. Double it uniformly
			 * to the 32x32 cursor size of the TIE98 presentation. */
			out->scale_x = presentation->classic.width / 320.0f;
			out->scale_y = presentation->classic.height / 240.0f;
		}
		out->opacity = 1.0f;
		out->scissor_split = false;
	} else {
		out->scale_x = source_rect.width / (float)source_w;
		out->scale_y = source_rect.height / (float)source_h;
		out->opacity = scene2d_alpha;
		out->scissor_split = g_remaster.view_mode == TIE_REMASTER_VIEW_SPLIT;
	}
	return true;
}

static bool TieRemaster_RenderPresentationCursor(const TieSnapshot* snapshot,
												 const TieCursorLayerPlacement* placement) {
	TiePresentationCursor* cursor = &g_remaster.cursor;
	if (cursor->rendered && cursor->scale_x == placement->scale_x && cursor->scale_y == placement->scale_y &&
		cursor->hot_x == snapshot->cursor.hot_x && cursor->hot_y == snapshot->cursor.hot_y &&
		cursor->width == snapshot->cursor.w && cursor->height == snapshot->cursor.h &&
		cursor->kind == snapshot->cursor.kind &&
		memcmp(cursor->palette, snapshot->palette, sizeof cursor->palette) == 0) {
		return true;
	}

	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd) {
		Aeron_RequestFatalRendererError("cursor command-buffer acquisition");
		return false;
	}
	int16_t bitmap_width = 0;
	int16_t bitmap_height = 0;
	const uint8_t* bitmap = TieCursorSnapshot_Bitmap(&bitmap_width, &bitmap_height);
	if (!TieScene2dCursor_Prep(cursor->renderer, cmd, bitmap, bitmap_width, bitmap_height,
							   snapshot->palette)) {
		Aeron_CancelCommandBuffer(cmd);
		return false;
	}

	const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	AeronDrawList_Begin(cursor->draw_list, cursor->target, CURSOR_RT_DIM, CURSOR_RT_DIM,
						AERON_DRAWLIST2D_CLEAR, clear);
	TieScene2dCursor_RecordLayer(cursor->renderer, cursor->draw_list, CURSOR_RT_DIM, CURSOR_RT_DIM,
								 CURSOR_RT_DIM / 2.0f, CURSOR_RT_DIM / 2.0f, placement->scale_x,
								 placement->scale_y, &snapshot->cursor);
	if (!AeronDrawList_Prepare(cursor->draw_list, cmd)) {
		Aeron_CancelCommandBuffer(cmd);
		Aeron_RequestFatalRendererError("cursor draw-list preparation");
		return false;
	}
	AeronDrawList_Render(cursor->draw_list, cmd);
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		Aeron_RequestFatalRendererError("cursor command-buffer submission");
		return false;
	}
	cursor->scale_x = placement->scale_x;
	cursor->scale_y = placement->scale_y;
	cursor->hot_x = snapshot->cursor.hot_x;
	cursor->hot_y = snapshot->cursor.hot_y;
	cursor->width = snapshot->cursor.w;
	cursor->height = snapshot->cursor.h;
	cursor->kind = snapshot->cursor.kind;
	memcpy(cursor->palette, snapshot->palette, sizeof cursor->palette);
	cursor->rendered = true;
	return true;
}

static void TieRemaster_SubmitPresentationCursor(const TieSnapshot* snapshot, bool scene2d_is_active,
												 float scene2d_alpha) {
	TieCursorLayerPlacement placement;
	if (!TieRemaster_ResolveCursorLayerPlacement(snapshot, scene2d_is_active, scene2d_alpha, &placement) ||
		!TieRemaster_RenderPresentationCursor(snapshot, &placement)) {
		return;
	}

	AeronTextureLayerDesc cursor = { 0 };
	cursor.texture = Aeron_RenderTargetGetTexture(g_remaster.cursor.target);
	cursor.logical_rect = (AeronRectI) {
		(int)(placement.hotspot_x - CURSOR_RT_DIM / 2.0f),
		(int)(placement.hotspot_y - CURSOR_RT_DIM / 2.0f),
		CURSOR_RT_DIM,
		CURSOR_RT_DIM,
	};
	cursor.blend_mode = AERON_LAYER_BLEND_PREMULTIPLIED;
	cursor.color_space = AERON_COLOR_SPACE_LINEAR_DISPLAY;
	cursor.tint_enabled = 1;
	for (int i = 0; i < 4; ++i)
		cursor.tint_rgba[i] = placement.opacity;
	if (placement.scissor_split)
		cursor.scissor = TiePresentation_Layout()->split_scissor;
	if (!Aeron_SubmitTextureLayer(&cursor))
		Aeron_RequestFatalRendererError("cursor texture layer submission");
}

bool TieRemaster_Init(AeronCommandBuffer* startup_cmd, const TieRemasterConfig* config) {
	if (!config)
		return false;
	if (g_remaster.initialized) {
		Aeron_RequestFatalRendererError("duplicate remaster initialization");
		return false;
	}

	memset(&g_remaster, 0, sizeof g_remaster);
	g_remaster.initialized = true;
	g_remaster.aspect_correct_legacy_scenes = config->aspect_correct_legacy_scenes;
	g_remaster.view_mode = TIE_REMASTER_VIEW_HD;
	g_remaster.video_options = config->video_options;
	g_remaster.video_options_pending = true;
	g_remaster.config = *config;
	Aeron_BlendRampInit(&g_remaster.blend);
	AeronScenePresent_ApplySettings(&config->render.tonemap);

	if (!TieRemaster_ApplyPendingVideoOptions())
		return false;
	if (!startup_cmd) {
		Aeron_RequestFatalRendererError("remaster startup command buffer");
		return false;
	}
	g_remaster.assets = config->flight_source;
	if (!g_remaster.assets) {
		Aeron_RequestFatalError("Flight Asset Error", "selected flight model source is unavailable");
		return false;
	}
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	if (!presentation)
		return false;
	if (!TieRemaster_InitPresentationCursor())
		return false;
	if (config->remaster_dir &&
		!TieRemaster_InitScene2d(startup_cmd, config->remaster_dir, config->frontend_profile_id,
								 presentation->render_width, presentation->render_height,
								 presentation->render_generation))
		return false;
	if (!TieRemaster_InitFlight(startup_cmd, config->remaster_dir, config))
		return false;
	return !Aeron_FatalErrorRequested();
}

static void TieRemaster_ShowView(TieRemasterViewMode mode) {
	g_remaster.pending_view_mode_valid = false;
	g_remaster.view_mode = mode;
	g_remaster.flight.force_render = true;
	g_remaster.blend.target = mode == TIE_REMASTER_VIEW_CLASSIC ? 0.0f : 1.0f;
}

/* The window that gets the focus also gets the repeats of a key still held. After Command+Tab that is a Tab without its
 * Command, which must not change the view. */
static bool TieRemaster_FocusIsNew(const AeronInputSnapshot* input) {
	const uint64_t now = Aeron_NowUs();
	if (input->has_focus && !g_remaster.had_focus)
		g_remaster.focus_us = now;
	g_remaster.had_focus = input->has_focus;
	return now - g_remaster.focus_us < 1000000;
}

void TieRemaster_BeginFrame(const AeronInputSnapshot* input) {
	if (!g_remaster.initialized)
		return;
	const bool focus_is_new = input && TieRemaster_FocusIsNew(input);
	if (!TieRemaster_ApplyPendingVideoOptions())
		return;

	const TieSnapshot* snapshot = TieSnapshot_Current();
	bool has_modern_target = TieRemaster_Scene2dActive() || TieRemaster_FlightActive(snapshot);
	if (input && input->key_pressed[AERON_KEY_TAB] && has_modern_target) {
		if (input->has_focus && !focus_is_new && !TieRemaster_ModifierActiveThisFrame(input)) {
			const TieRemasterViewMode selected =
				g_remaster.pending_view_mode_valid ? g_remaster.pending_view_mode : g_remaster.view_mode;
			const TieRemasterViewMode requested = TieRemaster_NextViewMode(selected);
			if (g_remaster.pending_view_mode_valid) {
				g_remaster.pending_view_mode = requested;
			} else if (g_remaster.view_mode == TIE_REMASTER_VIEW_HD && requested != TIE_REMASTER_VIEW_HD &&
					   TieClassicDisplay_OutputKind() == TIE_CLASSIC_OUTPUT_DX5_SURFACE &&
					   AeronDx5_IsClassicFlightRenderingSuppressed()) {
				g_remaster.pending_view_mode = requested;
				g_remaster.pending_view_mode_valid = true;
				g_remaster.pending_classic_frame_serial = AeronDx5_GetClassicFlightFrameSerial();
				/* Re-enable the recovered pass before this host frame advances. */
				AeronDx5_SetClassicFlightRenderingSuppressed(0);
			} else {
				TieRemaster_ShowView(requested);
			}
		}
		TieInput_SuppressKey(AERON_KEY_TAB);
	}
}

bool TieRemaster_Frame(const TieSnapshot* snapshot, int32_t delta_us, bool paused) {
	if (!g_remaster.initialized)
		return true;
	if (delta_us > 0)
		g_remaster.host_elapsed_us += (uint32_t)delta_us;
	if (!TieRemaster_PrepareLoadingFlightAssets(snapshot) ||
		!TieRemaster_PreparePendingFlightRenderer(snapshot))
		return false;
	TieHyperspaceJump_SetEnabled(g_remaster.view_mode != TIE_REMASTER_VIEW_CLASSIC &&
								 TieFlightRenderer_ShowsJump(g_remaster.flight.renderer));

	if (g_remaster.pending_view_mode_valid &&
		AeronDx5_GetClassicFlightFrameSerial() != g_remaster.pending_classic_frame_serial) {
		g_remaster.view_mode = g_remaster.pending_view_mode;
		g_remaster.pending_view_mode_valid = false;
		g_remaster.flight.force_render = true;
		g_remaster.blend.target = g_remaster.view_mode == TIE_REMASTER_VIEW_CLASSIC ? 0.0f : 1.0f;
	}

	/* Turning the Remastered mode on shows it, even if the Tab key had left the original view. */
	if (g_remaster.view_generation != TieRemasteredMode_Generation()) {
		g_remaster.view_generation = TieRemasteredMode_Generation();
		if (TieRemasteredMode_Active() &&
			(g_remaster.view_mode == TIE_REMASTER_VIEW_CLASSIC || g_remaster.pending_view_mode_valid))
			TieRemaster_ShowView(TIE_REMASTER_VIEW_HD);
	}

	TieRemaster_UpdateScreens(snapshot);
	const bool restored_screens = g_remaster.scene2d.screens_vfs != NULL;
	bool scene2d_is_active = restored_screens ? TieRemaster_FrameScreens(snapshot) : TieRemaster_Scene2dActive();
	bool flight_is_active =
		TieRemaster_FlightActive(snapshot) && !TieRemaster_FlightRequiresClassicScreen(snapshot);
	Aeron_BlendRampAdvance(&g_remaster.blend, delta_us, g_remaster.blend.target);
	float alpha = (scene2d_is_active || flight_is_active) ? g_remaster.blend.alpha : 0.0f;

	if (snapshot) {
		TieInput_UpdateCursor(alpha > 0.0f, snapshot->cursor.x, snapshot->cursor.y);
	}

	bool freeze_overlay = snapshot && snapshot->fade.freeze_overlay;
	bool just_unfroze = g_remaster.overlay_was_frozen && !freeze_overlay;
	g_remaster.overlay_was_frozen = freeze_overlay;

	bool compose_scene2d = scene2d_is_active && alpha > 0.0f;
	if (restored_screens) {
		/* FrameScreens has drawn it. */
	} else if (compose_scene2d && !freeze_overlay) {
		bool full_frame = snapshot && snapshot->redraw_model == TIE_REDRAW_FULL_FRAME;
		TieRemaster_KeepDraws(snapshot);
		compose_scene2d = TieRemaster_RenderScene2dTarget(snapshot, full_frame, just_unfroze);
	} else if (compose_scene2d && freeze_overlay) {
		compose_scene2d = TieRemaster_ReconcileScene2dSizeOnly();
	}

	bool compose_flight = flight_is_active && alpha > 0.0f;
	TieRemasterFlight* flight = &g_remaster.flight;
	if (!compose_flight && flight_is_active && !flight->render_suspended) {
		flight->render_suspended = true;
		TieFlightRenderer_InvalidateHistory(flight->renderer);
	} else if (compose_flight && flight->render_suspended) {
		flight->render_suspended = false;
		flight->force_render = true;
	} else if (!flight_is_active) {
		flight->render_suspended = false;
	}
	if (!TieRemaster_FlightActive(snapshot))
		flight->after_map = false;
	bool compose_map = false;
	bool holds_picture = false;
	if (compose_flight && snapshot->flight_screen == TIE_FLIGHT_SCREEN_MAP) {
		flight->after_map = true;
		flight->map_flight_frame = snapshot->flight_frame;
		compose_map = snapshot->flight_map.active && TieRemaster_UpdateMapTarget(snapshot);
		/* The map takes some frames to open. What was there stays: the flight, or another room of the game. */
		holds_picture = !snapshot->flight_map.active && flight->shown;
		compose_flight = false;
	} else if (compose_flight && flight->after_map && flight->map_flight_frame == snapshot->flight_frame) {
		/* The map has closed, but the game's camera is still the map's until the flight moves on. */
		holds_picture = true;
	} else if (compose_flight && TieRemaster_FlightRenderDue(snapshot)) {
		if (flight->after_map) /* no motion from the map's camera to the flight's */
			TieFlightRenderer_InvalidateHistory(flight->renderer);
		flight->after_map = false;
		compose_flight =
			TieRemaster_RenderFlightTarget(snapshot, delta_us, g_remaster.host_elapsed_us, paused);
		if (compose_flight)
			TieRemaster_FlightRenderCommitted(snapshot);
	}
	if (holds_picture) {
		/* The flight's last picture stays, or the map's if the original view was showing when the flight stopped. */
		compose_flight = flight->rendered && flight->last_flight_frame == snapshot->flight_frame;
		compose_map = !compose_flight && flight->map_revision != 0;
	}

	TieCursorLayerPlacement cursor_placement;
	const bool cursor_layer_active =
		TieRemaster_ResolveCursorLayerPlacement(snapshot, scene2d_is_active, alpha, &cursor_placement);
	const TiePresentationLayout* presentation = TiePresentation_Layout();
	/* A held picture is only in the flight's target: new video options may have emptied what the direct way draws. */
	const bool direct_flight =
		compose_flight && !holds_picture && !scene2d_is_active && !cursor_layer_active && presentation &&
		g_remaster.view_mode == TIE_REMASTER_VIEW_HD && g_remaster.blend.alpha >= 1.0f &&
		g_remaster.flight.render_generation == presentation->render_generation &&
		Aeron_CanRenderDirectToSwapchain(presentation->render_width, presentation->render_height);
	if (direct_flight && !Aeron_FatalErrorRequested())
		(void)TieRemaster_SubmitDirectFlightLayer();
	else if (compose_flight && !Aeron_FatalErrorRequested())
		TieRemaster_SubmitFlightLayer(alpha);
	if (compose_map && !Aeron_FatalErrorRequested())
		TieRemaster_SubmitMapLayer(alpha);
	flight->shown = compose_flight || compose_map;
	if (compose_scene2d && !Aeron_FatalErrorRequested())
		TieRemaster_SubmitScene2dLayers(snapshot, alpha);
	if (!Aeron_FatalErrorRequested())
		TieRemaster_SubmitPresentationCursor(snapshot, scene2d_is_active, alpha);
	return !Aeron_FatalErrorRequested();
}

bool TieRemaster_ApplyVideoOptions(const TieVideoOptions* options) {
	if (!g_remaster.initialized || !options)
		return false;
	g_remaster.video_options = *options;
	g_remaster.config.video_options = *options;
	g_remaster.config.render.ssao.ssao_quality = options->ssao_quality;
	g_remaster.config.render.shadows.enabled = options->shadows_enabled;
	g_remaster.config.render.shadows.atlas_size = options->shadow_atlas_size;
	g_remaster.config.render.temporal_mode = (TieFlightTemporalMode)options->fsr_mode;
	g_remaster.config.render.temporal_sharpness = options->fsr_sharpness;
	g_remaster.config.render.motion_blur_quality = options->motion_blur_quality;
	g_remaster.config.render.motion_blur_shutter = options->motion_blur_shutter;
	g_remaster.config.render.msaa_samples = options->msaa_samples;
	g_remaster.config.render.starfield_style = options->starfield_style;
	g_remaster.video_options_pending = true;
	g_remaster.flight.force_render = true;
	return true;
}

bool TieRemaster_SuppressesClassicFlight(const TieSnapshot* snapshot) {
	/* The original map only draws when something on it changes, so it must be ready for when the Tab key shows it. */
	return g_remaster.initialized && snapshot && snapshot->scene_kind == TIE_SCENE_FLIGHT &&
		   snapshot->flight_screen != TIE_FLIGHT_SCREEN_MAP &&
		   !TieRemaster_FlightRequiresClassicScreen(snapshot) && !g_remaster.pending_view_mode_valid &&
		   g_remaster.view_mode == TIE_REMASTER_VIEW_HD && g_remaster.blend.alpha >= 1.0f;
}

bool TieRemaster_GetVideoOptions(TieVideoOptions* out_options) {
	if (!g_remaster.initialized || !out_options)
		return false;
	*out_options = g_remaster.video_options;
	return true;
}

bool TieRemaster_SetAspectCorrectLegacyScenes(bool enabled) {
	if (!g_remaster.initialized)
		return false;
	g_remaster.aspect_correct_legacy_scenes = enabled;
	return true;
}

void TieRemaster_SetHdOpening(bool on) { g_hd_opening = on; }

bool TieRemaster_SetFlightSource(const TieFlightAssetSource* source) {
	if (!g_remaster.initialized)
		return false;
	if (!source) {
		Aeron_LogError("tie.assets", "flight model source for the requested engine is unavailable");
		return false;
	}
	if (source == g_remaster.assets)
		return true;
	g_remaster.assets = source;
	g_remaster.config.flight_source = source;
	g_remaster.flight_rebuild_pending = true;
	g_remaster.loading_generation_seen = 0;
	g_remaster.loading_generation_prepared = 0;
	Aeron_LogInfo("tie.assets", "selected %s for the next flight", source->name);
	return true;
}

void TieRemaster_ReleaseFlightResources(void) {
	if (!g_remaster.initialized)
		return;

	TieFlightRenderer_ReleaseMissionAssets(g_remaster.flight.renderer);
}

void TieRemaster_Shutdown(void) {
	if (!g_remaster.initialized)
		return;

	TieRemaster_ShutdownFlight();
	TieMapArt_Destroy(g_remaster.map_art);
	TieRemasteredMode_Shutdown();
	TiePresentationCursor* cursor = &g_remaster.cursor;
	if (cursor->target)
		Aeron_DestroyRenderTarget(cursor->target);
	AeronDrawList_Destroy(cursor->draw_list);
	if (cursor->renderer)
		TieScene2dCursor_Shutdown(cursor->renderer);

	TieRemaster_CloseScreens();
	TieRemaster2D* scene = &g_remaster.scene2d;
	AeronDrawList_Destroy(scene->draw_list);
	if (scene->map)
		TieScene2dMap_Shutdown(scene->map);
	if (scene->text)
		TieScene2dTextRenderer_Shutdown(scene->text);
	if (scene->target)
		Aeron_DestroyRenderTarget(scene->target);
	if (scene->retired_target)
		Aeron_DestroyRenderTarget(scene->retired_target);
	if (scene->cutscene)
		TieScene2dCutscene_Shutdown(scene->cutscene);
	memset(&g_remaster, 0, sizeof g_remaster);
}
