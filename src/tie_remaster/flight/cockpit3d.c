#include "tie_remaster/flight/cockpit3d.h"
#include "tie_remaster/flight/cockpit/common.h"
#include "tie_remaster/flight/cockpit/screen_sources.h"

#include "aeron/aeron.h"
#include "aeron/asset/flight_emissive_light.h"
#include "aeron/asset/flight_model.h"
#include "aeron/asset/flight_names.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/effect_atlas.h"
#include "aeron/scene/mesh.h"
#include "aeron/scene/present.h"
#include "aeron/scene/scene3d.h"
#include "aeron/scene/world.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/remastered_bolts.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_remaster/flight/target_display.h"
#include "tie_remaster/scene2d/srgb_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COCKPIT3D_MAX_BYTES ((size_t)512 * 1024 * 1024)

/* The cockpit view name (TieCockpitState.view_name, for example "TIEFTR12")
 * starts with the craft's prefix. A craft that isn't in k_entries keeps its
 * 2D cockpit. */
#define TIE_COCKPIT3D_EMISSION_EV100 15.0f /* OpenXWA exposure.ev100 */
/* The radiance of a white image in OpenXWA (XwaRemaster_ClassicRadiance). It is 1 in this renderer. */
#define TIE_COCKPIT3D_CLASSIC_RADIANCE 59.2056f
/* The limits of TieFlightCockpit3d_LightGain, from the meter's own limits. */
#define TIE_COCKPIT3D_GAIN_MIN 0.5f  /* max_ev100 16 */
#define TIE_COCKPIT3D_GAIN_MAX 2.83f /* min_ev100 13.5 */

/* The light that the cockpit's lamps and screens cast on the cabin: OpenXWA's cockpit_light.brightness, which
 * multiplies the light that the import baked. */
#define TIE_COCKPIT3D_BAKED_LIGHT_BRIGHTNESS 11.0f
/* The baked light is made this much brighter when it is loaded, and the strength that draws it this much lower:
 * brightness times gain would pass Aeron's limit for the strength, 16. */
#define TIE_COCKPIT3D_BAKED_LIGHT_SCALE 8.0f

/* Where the two hologram texts beside the pilot go, against TFTC. There, the last lines fall below the window's edge in
 * two craft. The text always gets the middle of the hologram, on an opaque background. The move is of the left one; the
 * right one mirrors it. */
typedef struct TieCockpit3dTextPlace {
	float width, height; /* of the hologram, 1 as in TFTC */
	float outwards, up;	 /* metres; the text keeps its slant and its distance */
} TieCockpit3dTextPlace;

typedef struct TieCockpit3dEntry {
	const char* view_prefix;
	const char* file; /* relative to the TFRemastered cache folder */
	int eye[3];       /* pilot eye in craft-table units (CockpitPovX/Y/Z) */
	float fov_degrees; /* xwahacker_fov of the cockpit's .dc file */
	float gunsight_y;  /* where the forward axis crosses the screen, as a fraction of its height from the top */
	int hull_icon;     /* HUD.dat group 26000 image of the craft's outline (object type * 100) */
	/* The number of each gun's lamp in the model (cannon.1 .. cannon.8), 0 for none: the lasers on the left, upper and
	 * lower, the lasers on the right, upper and lower, the left and the right ion cannon. */
	uint8_t cannon_lamps[6];
	/* The HUD picture (group 12000) of the warheads' reticle: its ring, then the lock's ring; the first of the four
	 * threat plates is 8 after it. */
	int warhead_reticle;
	/* The model's parts that aren't drawn, one bit each: those that the craft's default ObjectProfiles in TFTC-C hides,
	 * where the model has another version of a part in the same place. */
	uint32_t hidden_parts;
	TieCockpit3dTextPlace text_place; /* all 0 to leave the texts where they are */
} TieCockpit3dEntry;

/* The gunsight is OpenXWA's: 76 of 1080 lines above the middle (gunsightOffsetY in model_def_static_data.inc), the same
 * for all of these craft. */
#define GUNSIGHT_Y ((540.0f - 76.0f) / 1080.0f)

static const TieCockpit3dEntry k_entries[] = {
	/* The other craft's outlines (shield_silhouettes.inc, object type * 100) are 600 Interceptor, 700 Bomber,
	 * 800 Avenger (TFTC-C's slot 8, ModCorvetteTFTC-C.ini:200), 900 Defender, 1200 Missile Boat, 1600 Gunboat. */
	{ "TIEFTR", "cockpits/TieFighterCockpit.glb", { 0, -3, 3 }, 88.0f, GUNSIGHT_Y, 500, { 2, 2, 1, 1 }, 6065, 0, { 0, 0, 0, 0 } },
	{ "TIEINT", "cockpits/TieInterceptorCockpit.glb", { 0, -3, 3 }, 88.0f, GUNSIGHT_Y, 600, { 1, 2, 3, 4 }, 6065, 0, { 0, 0, 0, 0 } },
	{ "TIEBMB", "cockpits/TieBomberCockpit.glb", { 52, 37, 3 }, 88.0f, GUNSIGHT_Y, 700, { 1, 1, 2, 2 }, 6065, 0, { 0, 0, 0, 0 } },
	/* TA-Mk2 of TieAvenger.ini. TA-Mk1 is the other window frame, with a larger display on top. The texts fill the open
	 * frames beside the shield displays. */
	{ "TIEADV", "cockpits/TieAvengerCockpit.glb", { 0, -3, 3 }, 88.0f, GUNSIGHT_Y, 800, { 3, 4, 1, 2 }, 6065,
	  1u << 13 | 1u << 15 | 1u << 23 | 1u << 25, { 1.116f, 1.0f, 0.0101f, 0.0106f } },
	{ "TIEDLX", "cockpits/TieDefenderCockpit.glb", { 0, -3, 3 }, 88.0f, GUNSIGHT_Y, 900, { 1, 2, 4, 3, 5, 6 }, 6065, 0, { 0, 0, 0, 0 } },
	/* Under the window's edge. */
	{ "GUNBT", "cockpits/AssaultGunboatCockpit.glb", { 0, 39, 18 }, 89.5f, GUNSIGHT_Y, 1600, { 0 }, 6065, 0,
	  { 0.891f, 0.668f, 0.0f, 0.045f } },
	/* Smaller, to fit between the power bars and the radar. */
	{ "MISSBT", "cockpits/MissileBoatCockpit.glb", { 0, 126, 22 }, 98.0f, GUNSIGHT_Y, 1200, { 0 }, 5381, 0,
	  { 0.78f, 0.74f, 0.012f, 0.0575f } },
};
#define COCKPIT3D_ENTRY_COUNT (sizeof k_entries / sizeof k_entries[0])

typedef struct TieCockpit3dSlot {
	bool tried;
	bool ready;
	AeronFlightModel model;
	AeronSceneMesh* mesh;
	bool has_eye;
	float eye[3]; /* pilot eye in the model frame, metres */
} TieCockpit3dSlot;

static struct {
	bool enabled;
	AeronVfs* vfs;
	AeronEffectAtlas* atlas; /* the cockpits' effect libraries, cockpits/effects */
	bool atlas_tried;
	AeronScene3D* scene; /* last scene given the atlas, cleared in Release */
	float light_gain;    /* TieFlightCockpit3d_LightGain */
	float seconds;       /* the animations' clock at the last Submit */
	AeronSceneMeshTable tables[2]; /* the moving parts now and a frame ago; the instance keeps only the pointers */
	int table;					   /* which of the two is now's */
	bool drawn;					   /* the last Submit drew the cockpit, and left `eye` and its table */
	float eye[3];				   /* the pilot's eye with the sway, in the model */
	TieCockpit3dSlot slots[COCKPIT3D_ENTRY_COUNT];
} g_cockpit3d;

#define COCKPIT3D_EFFECTS_DIR "cockpits/effects"

/* The libraries of the cockpit models' material animations (OpenXWA ship.c:553). A missing folder or library only
 * leaves those animations on the static material. */
static void TieFlightCockpit3d_EnsureAtlas(void) {
	if (g_cockpit3d.atlas_tried)
		return;
	g_cockpit3d.atlas_tried = true;
	g_cockpit3d.atlas = AeronEffectAtlas_Create(g_cockpit3d.vfs, AERON_VFS_ROOT_ASSET, COCKPIT3D_EFFECTS_DIR);
}

/* The craft whose cockpit view this is, or whose view without a cockpit, which has the HUD but not the cockpit. */
static int TieFlightCockpit3d_FindEntry(const TieSnapshot* snap) {
	if (!snap || snap->scene_kind != TIE_SCENE_FLIGHT ||
		(snap->cockpit.view_idx != 0 && snap->cockpit.view_idx != 19) || !snap->cockpit.view_name[0])
		return -1;
	for (size_t i = 0; i < COCKPIT3D_ENTRY_COUNT; ++i)
		if (strncmp(snap->cockpit.view_name, k_entries[i].view_prefix, strlen(k_entries[i].view_prefix)) == 0)
			return (int)i;
	return -1;
}

void TieFlightCockpit3d_Release(void) {
	for (size_t i = 0; i < COCKPIT3D_ENTRY_COUNT; ++i) {
		TieCockpit3dSlot* s = &g_cockpit3d.slots[i];
		if (s->mesh)
			AeronScene_MeshDestroy(s->mesh);
		if (s->ready)
			Aeron_FlightModelFree(&s->model);
		memset(s, 0, sizeof *s);
	}
	if (g_cockpit3d.scene)
		AeronScene_SetEffectAtlas(g_cockpit3d.scene, NULL);
	g_cockpit3d.scene = NULL;
	AeronEffectAtlas_Destroy(g_cockpit3d.atlas);
	g_cockpit3d.atlas = NULL;
	g_cockpit3d.atlas_tried = false;
	g_cockpit3d.drawn = false;
}

void TieFlightCockpit3d_Shutdown(void) {
	TieFlightCockpit3d_Release();
	if (g_cockpit3d.vfs)
		AeronVfs_Destroy(g_cockpit3d.vfs);
	memset(&g_cockpit3d, 0, sizeof g_cockpit3d);
}

void TieFlightCockpit3d_Configure(bool enabled, const char* cache_dir) {
	TieFlightCockpit3d_Shutdown();
	if (!enabled)
		return;
	if (!cache_dir || !cache_dir[0]) {
		Aeron_LogWarn("tie.cockpit3d", "3D cockpit requested but there is no Remastered folder; using the 2D cockpit");
		return;
	}
	g_cockpit3d.vfs = AeronVfs_Create(&(AeronVfsConfig) { .asset_root = cache_dir });
	if (!g_cockpit3d.vfs) {
		Aeron_LogWarn("tie.cockpit3d", "could not open the Remastered folder %s; using the 2D cockpit",
					  cache_dir);
		return;
	}
	g_cockpit3d.enabled = true;
	Aeron_LogInfo("tie.cockpit3d", "3D cockpit enabled, cache folder %s", cache_dir);
}

bool TieFlightCockpit3d_Enabled(void) { return g_cockpit3d.enabled && TieRemasteredMode_Active(); }

bool TieFlightCockpit3d_Active(const TieSnapshot* snap) {
	return TieFlightCockpit3d_ModernHud(snap) && snap->cockpit.view_idx == 0;
}

bool TieFlightCockpit3d_ModernHud(const TieSnapshot* snap) {
	if (!TieFlightCockpit3d_Enabled())
		return false;
	const int index = TieFlightCockpit3d_FindEntry(snap);
	if (index < 0)
		return false;
	const TieCockpit3dSlot* s = &g_cockpit3d.slots[index];
	return !s->tried || s->ready;
}

int TieFlightCockpit3d_HullIcon(const TieSnapshot* snap) {
	const int index = TieFlightCockpit3d_FindEntry(snap);
	return index < 0 ? 0 : k_entries[index].hull_icon;
}

int TieFlightCockpit3d_WarheadReticle(const TieSnapshot* snap) {
	const int index = TieFlightCockpit3d_FindEntry(snap);
	return index < 0 ? 0 : k_entries[index].warhead_reticle;
}

bool TieFlightCockpit3d_ReadFile(const char* path, size_t max_bytes, uint8_t** bytes, size_t* size) {
	return g_cockpit3d.vfs && AeronVfs_ReadAll(g_cockpit3d.vfs, AERON_VFS_ROOT_ASSET, path, max_bytes, bytes, size);
}

bool TieFlightCockpit3d_EyeMeters(const TieSnapshot* snap, float eye[3]) {
	const int index = TieFlightCockpit3d_FindEntry(snap);
	const TieCockpit3dSlot* s = index >= 0 ? &g_cockpit3d.slots[index] : NULL;
	if (!s || !s->has_eye)
		return false;
	memcpy(eye, s->eye, sizeof s->eye);
	return true;
}

#define COCKPIT3D_EXTENT_MARGIN_M 0.2f

float TieFlightCockpit3d_ExtentUnits(const TieSnapshot* snap) {
	if (!TieFlightCockpit3d_Active(snap))
		return 0.0f;
	const int index = TieFlightCockpit3d_FindEntry(snap);
	if (index < 0)
		return 0.0f;
	const TieCockpit3dSlot* s = &g_cockpit3d.slots[index];
	if (!s->ready)
		return 0.0f;
	float far_sq = 0.0f;
	for (int corner = 0; corner < 8; ++corner) {
		float sq = 0.0f;
		for (int axis = 0; axis < 3; ++axis) {
			const float v = (corner >> axis & 1) ? s->mesh->bound_max[axis] : s->mesh->bound_min[axis];
			const float d = v - (s->has_eye ? s->eye[axis] : 0.0f);
			sq += d * d;
		}
		if (sq > far_sq)
			far_sq = sq;
	}
	const float metres = sqrtf(far_sq) + COCKPIT3D_EXTENT_MARGIN_M;
	static bool logged;
	if (!logged) {
		logged = true;
		Aeron_LogInfo("tie.cockpit3d", "target box hidden within %.2f m of the eye", metres);
	}
	return metres * AERON_OPT_UNITS_PER_METER;
}

uint64_t TieFlightCockpit3d_ScreenSources(const TieSnapshot* snap) {
	const int index = TieFlightCockpit3d_Active(snap) ? TieFlightCockpit3d_FindEntry(snap) : -1;
	const TieCockpit3dSlot* s = index >= 0 ? &g_cockpit3d.slots[index] : NULL;
	return s && s->ready ? s->mesh->screen_source_mask : 0;
}

/* How far up the side screens' text goes from where TFTC has it, in the screen's height. There the last rows fall below
 * the window's edge while the top of the screen is empty. The craft that show these texts in holograms don't need it. */
#define COCKPIT3D_TEXT_BOX_RAISE 0.07f

/* Gives each screen rectangle the index of its source, as OpenXWA does after loading a model
 * (XwaRenderModel_ResolveScreens). It must run before the mesh is made. */
static void TieFlightCockpit3d_ResolveScreens(AeronGltfModel* render, const char* path) {
	for (uint32_t i = 0; i < render->screen_rect_count; ++i) {
		AeronGltfScreenRect* rect = &render->screen_rects[i];
		const int source = TieCockpitScreen_Find(rect->source_name);
		if (source < 0) {
			Aeron_LogWarn("tie.cockpit3d", "%s: '%s' isn't a cockpit screen source; it shows nothing", path,
						  rect->source_name);
			rect->source = 0;
			rect->layers = 0;
			continue;
		}
		rect->source = (uint32_t)source;
		const bool hologram = (render->materials[rect->material].screen_flags & AERON_GLTF_SCREEN_HOLOGRAM) != 0;
		if (!hologram &&
			(strcmp(rect->source_name, "left_text_box") == 0 || strcmp(rect->source_name, "right_text_box") == 0)) {
			rect->dst[1] += COCKPIT3D_TEXT_BOX_RAISE;
			rect->dst[3] += COCKPIT3D_TEXT_BOX_RAISE;
		}
	}
}

/* The space from a hologram's edges to its text. The hologram's own dark panel fades out in it. */
#define COCKPIT3D_HOLOGRAM_MARGIN 0.07f

/* Moves the texts beside the pilot to `place`. Each is a rectangle of its own, with the whole image on it, so a corner's
 * texture coordinates tell which one it is. It must run before the mesh is made. */
static void TieFlightCockpit3d_PlaceTexts(AeronGltfModel* render, const TieCockpit3dTextPlace* place) {
	if (place->width <= 0.0f)
		return;
	for (uint32_t i = 0; i < render->screen_rect_count; ++i) {
		AeronGltfScreenRect* rect = &render->screen_rects[i];
		const bool left = strcmp(rect->source_name, "left_text_box") == 0;
		if (!left && strcmp(rect->source_name, "right_text_box") != 0)
			continue;
		AeronGltfVertex* corners[4];
		float across[3] = { 0.0f, 0.0f, 0.0f }, upwards[3] = { 0.0f, 0.0f, 0.0f }; /* half of its sides */
		int count = 0;
		for (uint32_t v = 0; v < render->vertex_count; ++v) {
			AeronGltfVertex* vertex = &render->vertices[v];
			if (render->prim_variant_material[(size_t)vertex->prim_id * render->variant_columns] != rect->material)
				continue;
			if (count < 4)
				corners[count] = vertex;
			++count;
			for (int axis = 0; axis < 3; ++axis) {
				across[axis] += (vertex->uv[0] > 0.5f ? 0.25f : -0.25f) * vertex->pos[axis];
				upwards[axis] += (vertex->uv[1] > 0.5f ? 0.25f : -0.25f) * vertex->pos[axis];
			}
		}
		if (count != 4)
			continue;
		rect->dst[0] = rect->dst[3] = COCKPIT3D_HOLOGRAM_MARGIN;
		rect->dst[1] = rect->dst[2] = 1.0f - COCKPIT3D_HOLOGRAM_MARGIN;
		const float move[3] = { left ? -place->outwards : place->outwards, 0.0f, place->up };
		for (int c = 0; c < 4; ++c) {
			const float wider = (corners[c]->uv[0] > 0.5f ? 1.0f : -1.0f) * (place->width - 1.0f);
			const float taller = (corners[c]->uv[1] > 0.5f ? 1.0f : -1.0f) * (place->height - 1.0f);
			for (int axis = 0; axis < 3; ++axis)
				corners[c]->pos[axis] += wider * across[axis] + taller * upwards[axis] + move[axis];
		}
	}
}

static void TieFlightCockpit3d_FindPilotEye(TieCockpit3dSlot* s) {
	const int eye_type = Aeron_FlightNameFind(AERON_FLIGHT_HARDPOINT_TYPES, "pilot_eye");
	if (eye_type < 0)
		return;
	for (uint32_t c = 0; c < s->model.component_count; ++c) {
		const AeronFlightComponent* comp = &s->model.components[c];
		for (uint32_t h = 0; h < comp->hardpoint_count; ++h) {
			if (comp->hardpoints[h].type != eye_type)
				continue;
			s->eye[0] = comp->hardpoints[h].position.x;
			s->eye[1] = comp->hardpoints[h].position.y;
			s->eye[2] = comp->hardpoints[h].position.z;
			s->has_eye = true;
			return;
		}
	}
}

/* The cockpit OPT has no eye of its own (OpenXWA's converter puts it on the
 * craft model). This applies the converter's own mapping to the craft-table
 * value: hardpoint (x, -y, z), axes (-x, z, -y), OPT units to metres. */
static void TieFlightCockpit3d_EyeFromTable(TieCockpit3dSlot* s, const float eye[3]) {
	const float metres = 1.0f / AERON_OPT_UNITS_PER_METER;
	/* The model frame is the OPT frame (Aeron's gltf_to_aeron), and the
	 * converter's eye hardpoint is (x, -y, z) in craft-table units. */
	s->eye[0] = eye[0] * metres;
	s->eye[1] = -eye[1] * metres;
	s->eye[2] = eye[2] * metres;
	s->has_eye = true;
}

/* With the modern HUD, the camera keeps the engine's aperture and
 * takes the cockpit's own field of view and gunsight height. The vertical
 * angle follows OpenXWA (XwauModel_VerticalFov); the horizontal one is set
 * so BuildCamera gives square pixels. */
void TieFlightCockpit3d_AdjustCamera(const TieSnapshot* snap, TieCameraState* camera) {
	if (!snap || !camera || !TieFlightCockpit3d_ModernHud(snap))
		return;
	const int index = TieFlightCockpit3d_FindEntry(snap);
	if (index < 0)
		return;
	const float half = k_entries[index].fov_degrees * (3.14159265f / 360.0f);
	/* Like OpenXWA's cockpit view: the engine keeps its aperture, and the
	 * craft's field of view sets the focal length. */
	const float tan_v = tanf(half) * 0.5f;
	const float frac_w = camera->viewport_frac_w > 0.0f ? camera->viewport_frac_w : 1.0f;
	const float frac_h = camera->viewport_frac_h > 0.0f ? camera->viewport_frac_h : 1.0f;
	camera->fov_v_half_rad = atanf(tan_v * frac_h);
	camera->fov_h_half_rad = atanf(tan_v * (4.0f / 3.0f) * frac_w);
	/* The offset is from the middle of the aperture, in half apertures, downwards (TieFlightRenderer_ReticleProjYOffset). */
	const float frac_y = camera->viewport_frac_h > 0.0f ? camera->viewport_frac_y : 0.0f;
	camera->screen_y_offset_ndc = (k_entries[index].gunsight_y - frac_y) / (frac_h * 0.5f) - 1.0f;
}

/* A positive half float, and back. */
static float TieFlightCockpit3d_HalfToFloat(uint16_t half) {
	const int exponent = half >> 10 & 31;
	const float mantissa = (float)(half & 1023);
	return exponent ? ldexpf(1024.0f + mantissa, exponent - 25) : ldexpf(mantissa, -24);
}

static uint16_t TieFlightCockpit3d_FloatToHalf(float value) {
	if (value >= 65504.0f)
		return 0x7BFF;
	if (value < ldexpf(1.0f, -14))
		return (uint16_t)lroundf(ldexpf(value, 24));
	int exponent;
	frexpf(value, &exponent);
	/* Rounding up to the next power of two carries into the exponent. */
	return (uint16_t)(((exponent + 14) << 10) + lroundf(ldexpf(value, 11 - exponent)) - 1024);
}

/* Puts the baked light of the lamps and the screens in this renderer's units, as Prepare does with the materials.
 * TieFlightCockpit3d_LightGain changes the light with the strength (TieFlightCockpit3d_BakedLight). The screens' image
 * already has the gain in it, so theirs is divided by the highest gain: it is right in dark space, and too weak where
 * the gain is lower. The screens give about 2% of the cabin's light. */
static void TieFlightCockpit3d_ScaleBakedLight(AeronFlightEmissiveLight* light, float emission_exposure) {
	const float lamp_scale = TIE_COCKPIT3D_BAKED_LIGHT_SCALE * emission_exposure;
	const float screen_scale = TIE_COCKPIT3D_BAKED_LIGHT_SCALE / TIE_COCKPIT3D_GAIN_MAX;
	for (uint32_t e = 0; e < light->entry_count; ++e) {
		AeronFlightEmissiveEntry* entry = &light->entries[e];
		const bool screen = light->emitters[entry->emitter].kind == AERON_FLIGHT_EMISSIVE_SCREEN;
		const float scale = TieFlightCockpit3d_HalfToFloat(entry->scale) * (screen ? screen_scale : lamp_scale);
		entry->scale = TieFlightCockpit3d_FloatToHalf(scale);
	}
	/* The frames that are images, such as the targeting computer's cover, hold their colour from 0 to 1, and Aeron
	 * multiplies it by the radiance of a white image. That is 1 here, but lamp_scale expects OpenXWA's. A row is its
	 * flags, then the colour of each lamp group. */
	uint32_t* row = light->table;
	for (uint32_t m = 0; m < light->anim_material_count; ++m) {
		const uint32_t colours = 3u * light->anim_materials[m].group_count;
		for (uint32_t r = 0; r < light->anim_materials[m].row_count; ++r, row += 1u + colours) {
			if (!(row[0] & AERON_FLIGHT_EMISSIVE_LIGHT_ROW_COLOUR_FRAME))
				continue;
			for (uint32_t c = 1; c <= colours; ++c) {
				float colour;
				memcpy(&colour, &row[c], sizeof colour);
				colour *= TIE_COCKPIT3D_CLASSIC_RADIANCE;
				memcpy(&row[c], &colour, sizeof colour);
			}
		}
	}
}

void TieFlightCockpit3d_Prepare(AeronCommandBuffer* cmd, const TieSnapshot* snap) {
	if (!cmd || !g_cockpit3d.enabled || !TieRemasteredMode_Active())
		return;
	if (g_cockpit3d.atlas)
		AeronEffectAtlas_Commit(g_cockpit3d.atlas);
	const int index = TieFlightCockpit3d_FindEntry(snap);
	if (index < 0)
		return;
	TieCockpit3dSlot* s = &g_cockpit3d.slots[index];
	if (s->tried)
		return;
	s->tried = true;

	const char* path = k_entries[index].file;
	uint8_t* bytes = NULL;
	size_t size = 0;
	if (!AeronVfs_ReadAll(g_cockpit3d.vfs, AERON_VFS_ROOT_ASSET, path, COCKPIT3D_MAX_BYTES, &bytes, &size)) {
		Aeron_LogWarn("tie.cockpit3d", "cannot read %s from the Remastered folder; using the 2D cockpit", path);
		return;
	}
	const bool built = Aeron_FlightModelBuildMemory(bytes, size, path, &s->model);
	free(bytes);
	if (!built) {
		Aeron_LogWarn("tie.cockpit3d", "%s is not a valid flight model; using the 2D cockpit", path);
		return;
	}
	TieFlightCockpit3d_ResolveScreens(&s->model.render, path);
	TieFlightCockpit3d_PlaceTexts(&s->model.render, &k_entries[index].text_place);
	TieFlightCockpit3d_EnsureAtlas();
	/* The importer bakes emission in W/m^2/sr (CLASSIC_RADIANCE 59.2056).
	 * OpenXWA shows it at exposure.ev100 15; this renderer presents at
	 * exposure 1.0. */
	const float emission_exposure = AeronScenePresent_ExposureFromEv100(TIE_COCKPIT3D_EMISSION_EV100);
	for (uint32_t m = 0; m < s->model.render.material_count; ++m)
		s->model.render.materials[m].emissive_strength *= emission_exposure;
	for (uint32_t f = 0; f < s->model.render.flipbook_count; ++f)
		s->model.render.flipbooks[f].emissive_strength *= emission_exposure;
	if (s->model.emissive_light)
		TieFlightCockpit3d_ScaleBakedLight(s->model.emissive_light, emission_exposure);
	const AeronSceneMeshCreateInfo create = { .model = &s->model,
											  .debug_name = "cockpit3d",
											  .effect_atlas = g_cockpit3d.atlas };
	AeronSceneMeshCreateStatus status = AERON_SCENE_MESH_CREATE_SUCCESS;
	s->mesh = AeronScene_MeshCreateEx(cmd, &create, &status);
	if (!s->mesh) {
		Aeron_LogWarn("tie.cockpit3d", "scene mesh creation failed for %s (%s); using the 2D cockpit", path,
					  status == AERON_SCENE_MESH_CREATE_RESOURCE_FAILURE ? "GPU resource failure"
																		 : "invalid converted model");
		Aeron_FlightModelFree(&s->model);
		memset(&s->model, 0, sizeof s->model);
		return;
	}
	Aeron_FlightModelReleaseRenderData(&s->model);
	TieFlightCockpit3d_FindPilotEye(s);
	const float table_eye[3] = { (float)k_entries[index].eye[0], (float)k_entries[index].eye[1],
						   (float)k_entries[index].eye[2] };
	if (!s->has_eye)
		TieFlightCockpit3d_EyeFromTable(s, table_eye);
	s->ready = true;
	Aeron_LogInfo("tie.cockpit3d",
				  "loaded %s: %u vertices, %u primitives, %u materials, eye (%.3f, %.3f, %.3f) m, %s cabin light", path,
				  s->mesh->vertex_count, s->mesh->total_prim_count, s->mesh->material_count, s->eye[0], s->eye[1],
				  s->eye[2], s->mesh->emissive_light ? "baked" : "no baked");
}

/* A small white lamp in the cabin, which OpenXWA doesn't have: there, only the cockpit's own lamps and screens light
 * the cabin, and it is very dark. It is one point light above and in front of the pilot's head, as a Blender point light
 * of P watts: P * 683 / (4 pi) candela (flight.c:5906). OpenXWA shows watts at exposure.ev100 15, and this
 * renderer presents at exposure 1.0, so the same factor goes into the intensity, as for the emission above. */
#define TIE_COCKPIT3D_LAMP_POWER_W 100.0f
/* The lamp of a cockpit without baked light, where nothing else lights the cabin. */
#define TIE_COCKPIT3D_LAMP_ALONE_POWER_W 400.0f
#define TIE_COCKPIT3D_STICK_EASE_S 0.35f /* time constant of the drawn stick following the game's, in seconds */
#define TIE_COCKPIT3D_LAMP_RANGE_M 2.0f /* the cabin is about 1.8 x 2.2 x 2.8 m */
/* From the pilot's eye, in the model's axes: x right, y backward, z up, metres. */
static const float k_lamp_offset_m[3] = { 0.0f, -0.25f, 0.40f };

static const float k_lamp_color[3] = { 1.0f, 0.95f, 0.85f };

/* Adds a point light of `power_w` watts and a linear colour to the cabin, `offset` metres from the pilot's eye. */
static void TieFlightCockpit3d_AddCabinLight(AeronScene3D* scene, const TieCockpit3dSlot* s,
											 const float transform[16], const float offset[3], const float color[3],
											 float power_w) {
	AeronFlightLight lamp;
	memset(&lamp, 0, sizeof lamp);
	lamp.position.x = s->eye[0] + offset[0];
	lamp.position.y = s->eye[1] + offset[1];
	lamp.position.z = s->eye[2] + offset[2];
	memcpy(lamp.color, color, sizeof lamp.color);
	lamp.intensity = power_w * AERON_SCENE_LUMENS_PER_WATT / (4.0f * 3.14159265f);
	lamp.range = TIE_COCKPIT3D_LAMP_RANGE_M;
	lamp.shape = AERON_FLIGHT_LIGHT_POINT;
	const float exposure = AeronScenePresent_ExposureFromEv100(TIE_COCKPIT3D_EMISSION_EV100);
	AeronSceneLight light;
	if (AeronScene_FlightLight(&lamp, transform, AERON_OPT_UNITS_PER_METER,
							   TieFlightCockpit3d_LightGain() * exposure / AERON_SCENE_LUMENS_PER_WATT, 1.0f, &light))
		AeronScene_AddLight(scene, &light);
}

/* Lights the cabin with the baked light of the cockpit's lamps and screens. Returns false when the model has none. */
static bool TieFlightCockpit3d_BakedLight(AeronScene3D* scene, const TieCockpit3dSlot* s, AeronSceneMeshInstance* in) {
	if (!s->mesh->emissive_light)
		return false;
	/* The strengths of the ships' own light stay at Aeron's defaults. */
	const AeronSceneEmissiveLightSettings settings = {
		.strength = TIE_COCKPIT3D_BAKED_LIGHT_BRIGHTNESS * TieFlightCockpit3d_LightGain() /
					TIE_COCKPIT3D_BAKED_LIGHT_SCALE,
		.static_strength = 1.0f,
		.static_levels = AERON_GLTF_MAX_LODS,
	};
	AeronScene_SetEmissiveLightSettings(scene, &settings);
	in->emissive_light = 1;
	return true;
}

/* The 3x4 affine helpers of OpenXWA's ship.c (877-915). */
static void TieMat3x4Identity(float out[3][4]) {
	memset(out, 0, 12 * sizeof(float));
	out[0][0] = out[1][1] = out[2][2] = 1.0f;
}

/* Math3D_BuildAxisAngleMatrix's matrix, about `pivot`. Like the original, it does not normalize the axis. */
static void TieMat3x4RotationAboutPivot(float out[3][4], const float axis[3], const float pivot[3], float angle) {
	const float ax = axis[0], ay = axis[1], az = axis[2];
	const float c = cosf(angle), s = sinf(angle), omc = 1.0f - c;
	out[0][0] = c + ax * ax * omc;
	out[0][1] = ax * ay * omc - az * s;
	out[0][2] = ax * az * omc + ay * s;
	out[1][0] = ay * ax * omc + az * s;
	out[1][1] = c + ay * ay * omc;
	out[1][2] = ay * az * omc - ax * s;
	out[2][0] = az * ax * omc - ay * s;
	out[2][1] = az * ay * omc + ax * s;
	out[2][2] = c + az * az * omc;
	for (int r = 0; r < 3; r++)
		out[r][3] = pivot[r] - (out[r][0] * pivot[0] + out[r][1] * pivot[1] + out[r][2] * pivot[2]);
}

/* Composes two affine transforms in the shader's row-major convention. */
static void TieMat3x4Mul(float out[3][4], const float lhs[3][4], const float rhs[3][4]) {
	float result[3][4];
	for (int r = 0; r < 3; r++) {
		for (int c = 0; c < 3; c++)
			result[r][c] = lhs[r][0] * rhs[0][c] + lhs[r][1] * rhs[1][c] + lhs[r][2] * rhs[2][c];
		result[r][3] = lhs[r][0] * rhs[0][3] + lhs[r][1] * rhs[1][3] + lhs[r][2] * rhs[2][3] + lhs[r][3];
	}
	memcpy(out, result, sizeof result);
}

/* The value that the stick and the throttle give `control` (OpenXWA ship_control_value). */
static float TieFlightCockpit3d_ControlValue(const AeronFlightControl* control, const float stick[3],
											 float throttle) {
	static const char* const tags[] = { "cockpit.stick.x", "cockpit.stick.y", "cockpit.stick.roll",
										"cockpit.throttle" };
	const float values[] = { stick[0], stick[1], stick[2], throttle };
	for (uint32_t t = 0; t < control->tag_count; ++t)
		for (size_t k = 0; k < sizeof tags / sizeof tags[0]; ++k)
			if (strcmp(control->tags[t].name, tags[k]) == 0)
				return values[k];
	return 0.0f;
}

/* Fills the mesh table: every component at rest, but those of `hidden_parts` not drawn, then each control moved by its
 * value (OpenXWA ship_mesh_table_controls). Returns false when the model has no controls. */
static bool TieFlightCockpit3d_BuildTable(const AeronSceneMesh* mesh, uint32_t hidden_parts, const float stick[3],
										  float throttle, AeronSceneMeshTable* out) {
	if (!mesh || mesh->row_count == 0)
		return false;
	out->component_count = mesh->row_count;
	for (uint32_t mi = 0; mi < out->component_count; ++mi) {
		TieMat3x4Identity(out->rows[mi]);
		const bool hidden = mi < mesh->component_count && mi < 32 && (hidden_parts >> mi & 1u);
		out->visibility_packed[mi >> 2][mi & 3] = hidden ? 0.0f : 1.0f;
		out->highlight_packed[mi >> 2][mi & 3] = 0.0f;
		out->markings_packed[mi >> 2][mi & 3] = 0.0f;
		out->emissive_packed[mi >> 2][mi & 3] = TieFlightCockpit3d_LightGain();
	}
	for (uint32_t k = 0; k < mesh->control_count; ++k) {
		const AeronFlightControl* control = &mesh->controls[k];
		const uint32_t row = mesh->component_count + k;
		const uint32_t parent = control->parent_row;
		if (row >= out->component_count || parent >= out->component_count)
			continue;
		out->visibility_packed[row >> 2][row & 3] = out->visibility_packed[parent >> 2][parent & 3];
		const float value = TieFlightCockpit3d_ControlValue(control, stick, throttle);
		if (value != 0.0f && (control->slides || control->angle != 0.0f)) {
			const float axis[3] = { control->axis.x, control->axis.y, control->axis.z };
			float motion[3][4];
			if (control->slides) {
				TieMat3x4Identity(motion);
				for (int r = 0; r < 3; ++r)
					motion[r][3] = value * axis[r];
			} else {
				const float pivot[3] = { control->pivot.x, control->pivot.y, control->pivot.z };
				TieMat3x4RotationAboutPivot(motion, axis, pivot, value * control->angle);
			}
			TieMat3x4Mul(out->rows[row], out->rows[parent], motion);
		} else {
			memcpy(out->rows[row], out->rows[parent], sizeof out->rows[row]);
		}
	}
	return true;
}

/* Head sway, copied from OpenXWA (camera_motion.c:132-295, config.yaml:541-551). */
#define TIE_COCKPIT3D_SWAY_LAG_S 0.32f
#define TIE_COCKPIT3D_SWAY_STRENGTH_M 0.122f
#define TIE_COCKPIT3D_SWAY_MAX_M 0.061f
#define TIE_COCKPIT3D_SWAY_MAX_STEP_S 0.25f
/* The sway back and forth: metres for each MGLT of speed change, which is 2.25 of the game's speed units, and how much
 * faster the second speed filter is than the first. */
#define TIE_COCKPIT3D_SPEED_SWAY_M (0.0041f / 2.25f)
#define TIE_COCKPIT3D_SLOW_SPEED_RATE 2.05f

/* No screen, hologram or window glass of the seven cockpits is less deep in the view than this, also when the head
 * leans forward. */
#define TIE_COCKPIT3D_NEAREST_SCREEN_M 0.45f

/* Not in g_cockpit3d, which Configure clears. */
static bool g_head_sway = true;

void TieFlightCockpit3d_SetHeadSway(bool on) { g_head_sway = on; }

static struct {
	bool valid;
	uint32_t id;
	double last_seconds;
	float slow_forward[3];
	float lag_side, lag_up;
	float smooth_speed; /* follows the craft's speed */
	float slow_speed;   /* follows smooth_speed */
} g_sway;

/* A slow copy of the craft's forward axis follows the real one; the eye is pushed along the craft's right and up
 * axes by how far it lags (OpenXWA XwaCameraMotion_Update and _CockpitSway). It is also pushed back while the craft
 * speeds up and forward while it brakes, by how far one slow copy of the speed is from a slower one. `speed` is in the
 * game's units. `out` is the eye offset in the model's axes (x right, y backward, z up), in metres. */
static void TieFlightCockpit3d_Sway(const float right[3], const float forward[3], const float up[3], float speed,
									uint32_t id, double seconds, float out[3]) {
	const double dt = seconds - g_sway.last_seconds;
	if (!g_sway.valid || g_sway.id != id || dt < 0.0 || dt > TIE_COCKPIT3D_SWAY_MAX_STEP_S) {
		memcpy(g_sway.slow_forward, forward, sizeof g_sway.slow_forward);
		g_sway.lag_side = g_sway.lag_up = 0.0f;
		g_sway.smooth_speed = g_sway.slow_speed = speed;
		g_sway.id = id;
		g_sway.last_seconds = seconds;
		g_sway.valid = true;
	} else if (dt > 0.0) {
		g_sway.last_seconds = seconds;
		const float k = 1.0f - expf(-(float)dt / TIE_COCKPIT3D_SWAY_LAG_S);
		float* slow = g_sway.slow_forward;
		for (int i = 0; i < 3; ++i)
			slow[i] += k * (forward[i] - slow[i]);
		const float length = sqrtf(slow[0] * slow[0] + slow[1] * slow[1] + slow[2] * slow[2]);
		if (length > 1e-6f) {
			for (int i = 0; i < 3; ++i)
				slow[i] /= length;
		} else {
			memcpy(slow, forward, sizeof g_sway.slow_forward);
		}
		g_sway.lag_side = -(slow[0] * right[0] + slow[1] * right[1] + slow[2] * right[2]);
		g_sway.lag_up = -(slow[0] * up[0] + slow[1] * up[1] + slow[2] * up[2]);
		const float k_slow = 1.0f - expf(-(float)dt * TIE_COCKPIT3D_SLOW_SPEED_RATE / TIE_COCKPIT3D_SWAY_LAG_S);
		g_sway.smooth_speed += k * (speed - g_sway.smooth_speed);
		g_sway.slow_speed += k_slow * (g_sway.smooth_speed - g_sway.slow_speed);
	}
	const float limit = TIE_COCKPIT3D_SWAY_MAX_M;
	out[0] = limit * tanhf(TIE_COCKPIT3D_SWAY_STRENGTH_M * g_sway.lag_side / limit);
	out[1] = limit * tanhf(TIE_COCKPIT3D_SPEED_SWAY_M * (g_sway.smooth_speed - g_sway.slow_speed) / limit);
	out[2] = limit * tanhf(TIE_COCKPIT3D_SWAY_STRENGTH_M * g_sway.lag_up / limit);
}

/* OpenXWA meters its exposure from the image (config.yaml exposure: metered, resources/remaster/config.yaml:992-1019;
 * flight.c:6678-6702) and shows the cockpit at that exposure. This renderer presents at the fixed exposure 1.0, so
 * the meter only supplies a number: the cockpit's light is multiplied by 2^(anchor - EV), the ratio of the two
 * exposures, and nothing else in the frame changes. The scene here is in classic units (white is 1) where OpenXWA's
 * is 59.2056 times brighter (XwaRemaster_ClassicRadiance), so every EV of the meter moves down by log2 of that. */
void TieFlightCockpit3d_UpdateExposure(AeronScene3D* scene, const TieSnapshot* snap) {
	if (!scene)
		return;
	if (!TieFlightCockpit3d_Active(snap)) {
		/* The meter leaves the last metered exposure in the scene; a fixed exposure takes it back to 1. The gain
		 * keeps its last value, so that coming back to the cockpit doesn't start from 1. */
		AeronScene_SetAutoExposure(scene, NULL);
		AeronScene_SetExposure(scene, 1.0f);
		return;
	}
	const float shift = log2f(TIE_COCKPIT3D_CLASSIC_RADIANCE);
	const float anchor = TIE_COCKPIT3D_EMISSION_EV100 - shift;
	/* OpenXWA's values (config.yaml:992-1019), with the EVs moved to this scene's units. */
	const AeronSceneAutoExposure meter = {
		.ev100 = anchor,
		.compensation = 0.0f,
		.metering = 0.6f,
		.min_ev100 = 13.5f - shift,
		.max_ev100 = 16.0f - shift,
		.brighten_speed = 1.5f,
		.darken_speed = 1.5f,
		.low_percent = 10.0f,
		.high_percent = 90.0f,
		.sky_weight = 0.02f,
		.near_weight = 0.05f,
		.near_distance = 5.0f,
		.edge_weight = 0.25f,
		.channel = AERON_SCENE_EXPOSURE_MAX,
		.freeze = 0,
	};
	AeronScene_SetAutoExposure(scene, &meter);
	/* The newest reading is a few frames old. Until there is one the gain stays where it was. */
	AeronSceneExposureReadout reading;
	if (!AeronScene_GetExposureReadout(scene, &reading) || !isfinite(reading.ev100))
		return;
	float gain = exp2f(anchor - reading.ev100);
	if (gain < TIE_COCKPIT3D_GAIN_MIN)
		gain = TIE_COCKPIT3D_GAIN_MIN;
	if (gain > TIE_COCKPIT3D_GAIN_MAX)
		gain = TIE_COCKPIT3D_GAIN_MAX;
	g_cockpit3d.light_gain = gain;
}

float TieFlightCockpit3d_LightGain(void) { return g_cockpit3d.light_gain > 0.0f ? g_cockpit3d.light_gain : 1.0f; }

/* The states of the cockpit's animated materials that the game sets (material_anim_layout.hlsli). */
enum {
	STATE_THREAT_LASER = 0,
	STATE_THREAT_TURRET = 1,
	STATE_THREAT_MISSILE_LOCKING = 3,
	STATE_THREAT_MISSILE_LOCKED = 4,
	STATE_CANNON_1 = 5, /* cannon.2 to cannon.8 follow */
	STATE_BROKEN_CMD = 13,
	STATE_BROKEN_LASER_ION = 14,
	STATE_BROKEN_BEAM_WEAPON = 15,
	STATE_BROKEN_SHIELDS = 16,
	STATE_BROKEN_SENSORS = 18,
	STATE_BROKEN_LASER_RECHARGE = 19,
	STATE_BROKEN_ENGINE_POWER = 20,
	STATE_BROKEN_SHIELD_RECHARGE = 21,
	STATE_BROKEN_BEAM_RECHARGE = 22,
	STATE_HULL_25 = 23,
	STATE_HULL_50 = 24,
	STATE_HULL_75 = 25,
	STATE_LASER_LOCK = 26,
	STATE_WARHEAD_LOCKING = 27,
	STATE_WARHEAD_LOCKED = 28,
	STATE_TARGET = 30
};

/* The bits of TieHudState.working_subsystems. The two halves of the lasers and of the sensors break together
 * (collide.c, instrumentdisable). */
enum {
	SUBSYSTEM_LASERS = 0x006,
	SUBSYSTEM_WARHEADS = 0x008,
	SUBSYSTEM_BEAM_WEAPON = 0x010,
	SUBSYSTEM_SHIELDS = 0x020,
	SUBSYSTEM_SENSORS = 0x180,
	SUBSYSTEM_LASER_RECHARGE = 0x200,
	SUBSYSTEM_ENGINE_POWER = 0x400,
	SUBSYSTEM_SHIELD_RECHARGE = 0x800,
	SUBSYSTEM_BEAM_RECHARGE = 0x1000
};

/* The frame of the laser lever of a gun that is cooling down, and of one that is ready (panel.c:1496-1525). */
enum { LEVER_COOLDOWN = 2, LEVER_READY = 3 };

/* The frames of the gunsight's lever while a warhead locks on the target, and once it has (panel_updategunsight). */
enum { GUNSIGHT_LOCKING = 2, GUNSIGHT_LOCKED = 3 };

/* Whether the lasers have the target in range. The engine drops its lock while the guns cool down after a shot
 * (panel_updatelasers); OpenXWA doesn't, so the lock is kept through the cooldown as long as the target is the same. */
static bool TieFlightCockpit3d_LaserLock(const TieHudState* hud) {
	static uint16_t locked_target = 0xFFFF;
	bool lock = hud->weapon_mode == 0 && hud->lock_present;
	if (!lock && hud->weapon_mode == 0 && locked_target == hud->target_obj_slot) {
		bool cooldown = false, ready = false;
		for (int i = TIE_HUDI_WEAPON_FIRE_FIRST;
			 i <= TIE_HUDI_WEAPON_FIRE_LAST && i < TIE_HUDI_WEAPON_FIRE_FIRST + hud->weapon_group_cnt; ++i) {
			cooldown = cooldown || hud->instruments[i].value == LEVER_COOLDOWN;
			ready = ready || hud->instruments[i].value == LEVER_READY;
		}
		lock = cooldown && !ready;
	}
	locked_target = lock ? hud->target_obj_slot : 0xFFFF;
	return lock;
}

/* The lock on the target that the cockpit shows: the state of a warhead's, or of the lasers', or 0 for none. */
static int TieFlightCockpit3d_TargetLock(const TieSnapshot* snap) {
	const TieHudState* hud = &snap->hud;
	if (!TieFlightTargetDisplay_Visible(snap))
		return 0;
	/* Every frame, as it also forgets the last lock when the player changes weapon. */
	const bool laser_lock = TieFlightCockpit3d_LaserLock(hud);
	const int gunsight = hud->weapon_mode ? hud->instruments[TIE_HUDI_GUNSIGHT].value : 0;
	if (gunsight == GUNSIGHT_LOCKING)
		return STATE_WARHEAD_LOCKING;
	if (gunsight == GUNSIGHT_LOCKED)
		return STATE_WARHEAD_LOCKED;
	return laser_lock ? STATE_LASER_LOCK : 0;
}

/* OpenXWA's dynamic_cockpit.display_emissive_strength and hologram_emissive_strength. */
#define TIE_COCKPIT3D_SCREEN_STRENGTH 0.7f
#define TIE_COCKPIT3D_HOLOGRAM_STRENGTH 0.7f
/* The holograms' panel has the craft's HUD colour, HUDInnerColor = 0.2, 0.2, 0.22 in the ini files of all these craft. */
#define TIE_COCKPIT3D_HOLOGRAM_COLOR 0xff333338u

/* OpenXWA's dc_build_frame (dynamic_cockpit.c:592). */
void TieFlightCockpit3d_ScreenLook(const TieSnapshot* snap, AeronSceneScreenFrame* frame) {
	const float gain = TieFlightCockpit3d_LightGain();
	const int lock = TieFlightCockpit3d_TargetLock(snap);
	frame->color_state = lock == STATE_WARHEAD_LOCKED ? 2u : lock == STATE_LASER_LOCK ? 1u : 0u;
	frame->display_strength = TIE_COCKPIT3D_SCREEN_STRENGTH * gain;
	/* OpenXWA fades the holograms when a key turns them on or off; here they are always on. */
	frame->holo_fade = 1.0f;
	frame->holo_time = g_cockpit3d.seconds;
	TieScene2dSrgb_PalToLinearRgb(TIE_COCKPIT3D_HOLOGRAM_COLOR, &frame->holo_color[0], &frame->holo_color[1],
								  &frame->holo_color[2]);
	frame->holo_color[3] = TIE_COCKPIT3D_HOLOGRAM_STRENGTH * gain;
}

/* The value of one of the classic panel's three warning lamps (panel_updateweaponwarnings), 0 while it is off. The
 * panel leaves them as they were in hyperspace and once the craft is lost, so they count as off there. */
static int TieFlightCockpit3d_WarningLamp(const TieSnapshot* snap, int lamp) {
	const TieHudState* hud = &snap->hud;
	const bool flying = snap->hyperspace.phase == 0 && hud->hull_damage < hud->hull_max;
	const int value = hud->instruments[lamp].value; /* -1 until the panel paints it */
	return flying && value > 0 ? value : 0;
}

/* The states of the warning lights: who has the player in its sights, the guns that fire next, what is broken and
 * how much hull is left (OpenXWA's fl_update_material_states, fl_cannons_ready, fl_broken_states and fl_hull_stage,
 * flight.c). */
static uint32_t TieFlightCockpit3d_WarningStates(const TieSnapshot* snap) {
	const TieHudState* hud = &snap->hud;
	uint32_t states = 0;

	/* While a missile is being locked, the lamp is 1 every other quarter of a second; once locked it stays at 2. */
	const int missile = TieFlightCockpit3d_WarningLamp(snap, TIE_HUDI_WARN_IMPACT);
	if (TieFlightCockpit3d_WarningLamp(snap, TIE_HUDI_WARN_INCOMING))
		states |= 1u << STATE_THREAT_LASER;
	if (TieFlightCockpit3d_WarningLamp(snap, TIE_HUDI_WARN_LOCK))
		states |= 1u << STATE_THREAT_TURRET;
	if (missile)
		states |= 1u << (missile == 1 ? STATE_THREAT_MISSILE_LOCKING : STATE_THREAT_MISSILE_LOCKED);

	const int entry = TieFlightCockpit3d_FindEntry(snap);
	const uint8_t* lamps = entry >= 0 ? k_entries[entry].cannon_lamps : NULL;
	const bool lasers_work = (hud->working_subsystems & SUBSYSTEM_LASERS) == SUBSYSTEM_LASERS;
	for (int g = 0; lamps && lasers_work && g < hud->weapon_group_cnt && TIE_HUDI_WEAPON_FIRE_FIRST + g <= TIE_HUDI_WEAPON_FIRE_LAST;
		 ++g) {
		const int lever = hud->instruments[TIE_HUDI_WEAPON_FIRE_FIRST + g].value;
		const int right = TieCockpitCommon_LaserIsRight(hud, g), lower = !TieCockpitCommon_LaserIsUpper(hud, g);
		const int lamp = lamps[hud->laser_is_ion[g] ? 4 + right : right * 2 + lower];
		if (lamp && (lever == LEVER_READY || lever == LEVER_COOLDOWN))
			states |= 1u << (STATE_CANNON_1 + lamp - 1);
	}

	/* Every craft has the first four; the others break only on a craft that has them. */
	const uint16_t broken = (uint16_t)~hud->working_subsystems;
	const uint16_t lost = hud->installed_subsystems & broken;
	if (broken & (SUBSYSTEM_LASERS | SUBSYSTEM_WARHEADS))
		states |= 1u << STATE_BROKEN_LASER_ION;
	if (broken & SUBSYSTEM_SENSORS)
		states |= 1u << STATE_BROKEN_SENSORS;
	if (broken & SUBSYSTEM_LASER_RECHARGE)
		states |= 1u << STATE_BROKEN_LASER_RECHARGE;
	if (broken & SUBSYSTEM_ENGINE_POWER)
		states |= 1u << STATE_BROKEN_ENGINE_POWER;
	if (lost & SUBSYSTEM_BEAM_WEAPON)
		states |= 1u << STATE_BROKEN_BEAM_WEAPON;
	if (lost & SUBSYSTEM_SHIELDS)
		states |= 1u << STATE_BROKEN_SHIELDS;
	if (lost & SUBSYSTEM_SHIELD_RECHARGE)
		states |= 1u << STATE_BROKEN_SHIELD_RECHARGE;
	if (lost & SUBSYSTEM_BEAM_RECHARGE)
		states |= 1u << STATE_BROKEN_BEAM_RECHARGE;

	if (hud->hull_max > 0) {
		const float hull = 100.0f * (1.0f - (float)hud->hull_damage / (float)hud->hull_max);
		if (hull <= 25.0f)
			states |= 1u << STATE_HULL_25;
		else if (hull <= 50.0f)
			states |= 1u << STATE_HULL_50;
		else if (hull <= 75.0f)
			states |= 1u << STATE_HULL_75;
	}
	return states;
}

/* The two lights that warn the pilot, at the pilot's eye (XWA's g_cockpitLights, flight_light.c:340-363, with the
 * power OpenXWA gives them, config.yaml cockpit_lights). The colours are linear. */
#define TIE_COCKPIT3D_WARNING_POWER_W 400.0f
#define TIE_COCKPIT3D_TICKS_PER_SECOND 236.0

typedef struct TieCockpit3dWarningLight {
	float color[3];
	float cycle_ticks; /* the light is on for the first half of each cycle */
	float fade;		   /* the part of a half cycle that it takes to come on, and to go out */
} TieCockpit3dWarningLight;

static const TieCockpit3dWarningLight k_hull_critical = { { 1.0f, 0.0f, 0.0f }, 236.0f, 0.75f };
static const TieCockpit3dWarningLight k_missile_lock = { { 0.448f, 0.604f, 0.010f }, 177.0f, 0.25f };

/* How bright a warning light is now, 0 to 1 (OpenXWA fl_add_cockpit_lights). */
static float TieFlightCockpit3d_WarningBlink(const TieCockpit3dWarningLight* light, double seconds) {
	const double cycles = seconds * TIE_COCKPIT3D_TICKS_PER_SECOND / light->cycle_ticks;
	const float phase = (float)(cycles - floor(cycles));
	const bool going_out = phase > 0.5f;
	const float t = (going_out ? phase - 0.5f : phase) * 2.0f / light->fade;
	const float level = t < 1.0f ? t : 1.0f;
	return going_out ? 1.0f - level : level;
}

static void TieFlightCockpit3d_AddWarningLight(AeronScene3D* scene, const TieCockpit3dSlot* s,
											   const float transform[16], const TieCockpit3dWarningLight* light,
											   double seconds) {
	static const float at_the_eye[3] = { 0.0f, 0.0f, 0.0f };
	const float power_w = TIE_COCKPIT3D_WARNING_POWER_W * TieFlightCockpit3d_WarningBlink(light, seconds);
	if (power_w > 0.0f)
		TieFlightCockpit3d_AddCabinLight(scene, s, transform, at_the_eye, light->color, power_w);
}

/* The last third of the hull with the shields down (hud.c:10365-10383). */
static bool TieFlightCockpit3d_HullCritical(const TieHudState* hud) {
	const int third = hud->hull_max / 3;
	if (third <= 0 || hud->hull_damage / third != 2)
		return false;
	/* A craft without a shield generator has no shield recharge (create.c). */
	if (!(hud->installed_subsystems & SUBSYSTEM_SHIELD_RECHARGE))
		return true;
	return hud->shield_leds[0] + hud->shield_leds[1] + hud->shield_leds[2] + hud->shield_leds[3] == 0;
}

/* The state of the cockpit's animated materials: the warning lights, and the targeting computer, whose cover opens
 * with a target, shows the lock, and shows static when it is broken (OpenXWA's fl_update_material_states, flight.c). */
static const AeronSceneMaterialAnim* TieFlightCockpit3d_MaterialAnim(const TieSnapshot* snap,
																	 double animation_seconds) {
	static AeronSceneMaterialAnim anim;
	static double last_seconds;
	static bool was_selected;
	if (animation_seconds < last_seconds) { /* a new mission: the clock starts over */
		memset(&anim, 0, sizeof anim);
		was_selected = false;
	}
	last_seconds = animation_seconds;
	const TieHudState* hud = &snap->hud;
	const bool visible = TieFlightTargetDisplay_Visible(snap);
	const int lock = TieFlightCockpit3d_TargetLock(snap);
	uint32_t states = TieFlightCockpit3d_WarningStates(snap);
	if ((hud->installed_subsystems & 1u) && !(hud->working_subsystems & 1u))
		states |= 1u << STATE_BROKEN_CMD;
	else if (visible || hud->training.active)
		states |= 1u << STATE_TARGET;
	if (lock)
		states |= 1u << lock;
	for (int i = 0; i < 32; ++i)
		if ((states & ~anim.state_mask) >> i & 1u)
			anim.onset[i] = (float)animation_seconds;
	/* The target's animation also starts again when a lock ends. */
	const bool selected = (states >> STATE_TARGET & 1u) && !lock;
	if (selected && !was_selected)
		anim.onset[STATE_TARGET] = (float)animation_seconds;
	was_selected = selected;
	anim.state_mask = states;
	return &anim;
}

/* The craft that the camera is on, or NULL. */
static const TieFlightObjectState* TieFlightCockpit3d_PlayerCraft(const TieSnapshot* snap) {
	for (uint16_t i = 0; i < snap->flight_count; ++i)
		if (snap->flights[i].slot == snap->camera.target_obj_slot)
			return &snap->flights[i];
	return NULL;
}

/* The model's transform for a craft with the orientation `ori`, with `eye`, a point of the model, at `camera`. */
static void TieFlightCockpit3d_Place(const float ori[4], const float eye[3], const float camera[3], float out[16]) {
	const float origin[3] = { 0.0f, 0.0f, 0.0f };
	TieRenderMath_Mat4FromQuaternionTranslation(out, ori, origin, AERON_OPT_UNITS_PER_METER);
	for (int i = 0; i < 3; ++i) {
		const float* m = out + i * 4;
		out[i * 4 + 3] = camera[i] - (m[0] * eye[0] + m[1] * eye[1] + m[2] * eye[2]);
	}
}

/* The player's own laser and ion shots flash in the cabin. The bolts' own light hardly shows there: they fly off at
 * 400 m/s. The flash is as strong as the alarm lamps, and comes from in front of the pilot and below the window, on the
 * side of the gun. */
#define TIE_COCKPIT3D_SHOT_POWER_W 800.0f
/* A shot's position is near its front end: when it is fired, 22.5 m ahead of the gun, and the guns are up to 7 m ahead
 * of the craft's centre. The flash fades out over the next 48 m, which take 0.12 s. */
#define TIE_COCKPIT3D_SHOT_NEAR_M 30.0f
#define TIE_COCKPIT3D_SHOT_FADE_M 48.0f
#define TIE_COCKPIT3D_SHOT_SIDE_M 0.34f

static void TieFlightCockpit3d_AddShotLight(AeronScene3D* scene, const TieCockpit3dSlot* s, const float transform[16],
											const TieSnapshot* snap, const TieFlightObjectState* craft) {
	float axes[9], strongest = 0.0f, total = 0.0f, side = 0.0f, color[3] = { 0.0f, 0.0f, 0.0f };
	TieRenderMath_QuaternionToMat3(craft->ori, axes);
	for (uint16_t i = 0; i < snap->flight_count; ++i) {
		const TieFlightObjectState* shot = &snap->flights[i];
		if ((shot->genus != TIE_GENUS_PROJECTILE_PLAYER && shot->genus != TIE_GENUS_PROJECTILE_NPC) ||
			shot->source_slot != craft->slot)
			continue;
		const TieRemasteredBolt* bolt = TieRemasteredBolts_Get(shot->ship_idx);
		if (!bolt || bolt->warhead)
			continue;
		float away[3];
		AeronWorld_LocalI32(craft->world_pos, shot->world_pos, away);
		const float distance_m =
			sqrtf(away[0] * away[0] + away[1] * away[1] + away[2] * away[2]) / AERON_OPT_UNITS_PER_METER;
		const float level =
			fminf(1.0f, 1.0f - (distance_m - TIE_COCKPIT3D_SHOT_NEAR_M) / TIE_COCKPIT3D_SHOT_FADE_M);
		if (level <= 0.0f)
			continue;
		total += level;
		side += level * (away[0] * axes[0] + away[1] * axes[3] + away[2] * axes[6]) / AERON_OPT_UNITS_PER_METER;
		static const float no_color[3] = { 0.0f, 0.0f, 0.0f };
		AeronSceneLight light;
		if (level <= strongest || !TieRemasteredBolts_Light(shot, away, no_color, &light))
			continue;
		strongest = level;
		const float peak = fmaxf(light.color[0], fmaxf(light.color[1], light.color[2]));
		for (int c = 0; c < 3; ++c)
			color[c] = light.color[c] / peak;
	}
	if (strongest <= 0.0f)
		return;
	side = fmaxf(-TIE_COCKPIT3D_SHOT_SIDE_M, fminf(TIE_COCKPIT3D_SHOT_SIDE_M, side / total));
	const float offset[3] = { side, -1.0f, -0.7f }; /* the model's y axis points backward */
	TieFlightCockpit3d_AddCabinLight(scene, s, transform, offset, color,
									 TIE_COCKPIT3D_SHOT_POWER_W * strongest * strongest);
}

void TieFlightCockpit3d_Submit(AeronScene3D* scene, const TieSnapshot* snap, const TieSnapshot* prev,
							   const AeronSceneCamera* camera, double animation_seconds) {
	const bool drawn_before = g_cockpit3d.drawn;
	g_cockpit3d.drawn = false;
	if (!scene)
		return;
	AeronScene_SetMotionBlurStill(scene, 0.0f);
	/* Set on every frame, even when there is no atlas, so the scene never keeps a destroyed one. */
	AeronScene_SetEffectAtlas(scene, g_cockpit3d.atlas);
	AeronScene_SetAnimationTime(scene, animation_seconds);
	g_cockpit3d.scene = scene;
	g_cockpit3d.seconds = (float)animation_seconds;
	if (!TieFlightCockpit3d_Active(snap))
		return;
	const int index = TieFlightCockpit3d_FindEntry(snap);
	if (index < 0)
		return;
	const TieCockpit3dSlot* s = &g_cockpit3d.slots[index];
	if (!s->ready)
		return;

	/* The cockpit rides on the player's craft. */
	const TieFlightObjectState* fl = TieFlightCockpit3d_PlayerCraft(snap);
	if (!fl)
		return;

	AeronSceneMeshInstance in;
	memset(&in, 0, sizeof in);
	in.mesh = s->mesh;
	if (s->mesh->all_materials_single_sided)
		in.cull_mode = AERON_CULL_BACK;
	/* Fixed to the camera: no camera-induced velocity, and it must not
	 * shadow the world outside. */
	in.zero_velocity = 1;
	/* So that motion blur doesn't smear the holograms and the see-through screens with the sky behind them. */
	in.velocity_stamp_screens = 1;
	in.shadow_flags = AERON_SCENE_INSTANCE_NO_CAST_SHADOW;
	in.anim = TieFlightCockpit3d_MaterialAnim(snap, animation_seconds);
	/* The cracks in the glass are part of the cabin: motion blur skips them too. */
	in.velocity_stamp = (in.anim->state_mask & (1u << STATE_HULL_25 | 1u << STATE_HULL_50 | 1u << STATE_HULL_75)) != 0;

	const float origin[3] = { 0.0f, 0.0f, 0.0f };
	if (s->has_eye) {
		/* The craft's own axes, from the quaternion before the renderer flips its forward axis. */
		float axes[9];
		TieRenderMath_QuaternionToMat3(fl->ori, axes);
		const float right[3] = { axes[0], axes[3], axes[6] };
		const float forward[3] = { axes[1], axes[4], axes[7] };
		const float up[3] = { axes[2], axes[5], axes[8] };
		float sway[3] = { 0.0f, 0.0f, 0.0f };
		if (g_head_sway && snap->hyperspace.phase == 0)
			TieFlightCockpit3d_Sway(right, forward, up, (float)fl->current_speed, fl->id, animation_seconds, sway);
		else
			g_sway.valid = false;
		/* The camera is at the pilot's eye plus the sway, in the craft's frame; the cockpit stays on the craft. */
		const float eye[3] = { s->eye[0] + sway[0], s->eye[1] + sway[1], s->eye[2] + sway[2] };
		TieFlightCockpit3d_Place(fl->ori, eye, origin, in.transform);
		memcpy(in.prev_transform, in.transform, sizeof in.prev_transform);
		/* The sway moves the cockpit on the screen, and FSR leaves a trail behind what moves without saying so. The
		 * last frame's camera is relative to this one's, like the matrix that the scene projects it with. */
		const TieFlightObjectState* before = prev && drawn_before ? TieFlightCockpit3d_PlayerCraft(prev) : NULL;
		if (before && before->id == fl->id) {
			float camera_before[3];
			AeronWorld_LocalI32(snap->camera.world_pos, prev->camera.world_pos, camera_before);
			TieFlightCockpit3d_Place(before->ori, g_cockpit3d.eye, camera_before, in.prev_transform);
			in.zero_velocity = 0;
			/* Motion blur still has to take it as fixed to the camera, or the sky smears over the cracks and the holograms.
			 * A move sideways or up shifts the whole picture; one back or forth moves its corners the most. */
			const float across = hypotf(eye[0] - g_cockpit3d.eye[0], eye[2] - g_cockpit3d.eye[2]);
			const float along = fabsf(eye[1] - g_cockpit3d.eye[1]);
			const float corner = hypotf(tanf(camera->h_half_rad) * (1.0f + fabsf(camera->proj_x_offset)),
										tanf(camera->v_half_rad) * (1.0f + fabsf(camera->proj_y_offset)));
			AeronScene_SetMotionBlurStill(scene, (across + along * corner) / TIE_COCKPIT3D_NEAREST_SCREEN_M);
		}
		memcpy(g_cockpit3d.eye, eye, sizeof g_cockpit3d.eye);
		g_cockpit3d.drawn = true;
	} else {
		float position[3];
		AeronWorld_LocalI32(snap->camera.world_pos, fl->world_pos, position);
		TieRenderMath_Mat4FromQuaternionTranslation(in.transform, fl->ori, position, AERON_OPT_UNITS_PER_METER);
		memcpy(in.prev_transform, in.transform, sizeof in.prev_transform);
	}
	/* The game's stick changes once per game tick; the drawn stick eases toward it every video frame. */
	static double last_seconds = -1.0;
	static float shown[3];
	const double dt = last_seconds < 0.0 ? 1.0 : animation_seconds - last_seconds;
	last_seconds = animation_seconds;
	const float ease = TIE_COCKPIT3D_STICK_EASE_S;
	const float follow = dt <= 0.0 ? 0.0f : dt >= 1.0 ? 1.0f : 1.0f - expf(-(float)dt / ease);
	float stick[3];
	for (int i = 0; i < 3; ++i) {
		const float v = (float)snap->cockpit.stick[i] / 127.0f;
		const float target = v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
		shown[i] += (target - shown[i]) * follow;
		stick[i] = shown[i];
	}
	const float throttle = (float)snap->hud.throttle_speed / 65535.0f;
	g_cockpit3d.table ^= 1;
	AeronSceneMeshTable* table = &g_cockpit3d.tables[g_cockpit3d.table];
	if (TieFlightCockpit3d_BuildTable(s->mesh, k_entries[index].hidden_parts, stick, throttle, table)) {
		in.mesh_table = table;
		if (!in.zero_velocity)
			in.prev_mesh_table = &g_cockpit3d.tables[g_cockpit3d.table ^ 1];
	}
	const bool baked_light = TieFlightCockpit3d_BakedLight(scene, s, &in);
	AeronScene_AddMeshInstance(scene, &in);
	if (!s->has_eye)
		return;
	TieFlightCockpit3d_AddCabinLight(scene, s, in.transform, k_lamp_offset_m, k_lamp_color,
									 baked_light ? TIE_COCKPIT3D_LAMP_POWER_W : TIE_COCKPIT3D_LAMP_ALONE_POWER_W);
	if (TieFlightCockpit3d_HullCritical(&snap->hud))
		TieFlightCockpit3d_AddWarningLight(scene, s, in.transform, &k_hull_critical, animation_seconds);
	if (TieFlightCockpit3d_WarningLamp(snap, TIE_HUDI_WARN_IMPACT))
		TieFlightCockpit3d_AddWarningLight(scene, s, in.transform, &k_missile_lock, animation_seconds);
	TieFlightCockpit3d_AddShotLight(scene, s, in.transform, snap, fl);
}
