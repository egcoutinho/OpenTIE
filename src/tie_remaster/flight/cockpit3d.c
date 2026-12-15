#include "tie_remaster/flight/cockpit3d.h"

#include "aeron/aeron.h"
#include "aeron/asset/flight_model.h"
#include "aeron/asset/flight_names.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/scene/mesh.h"
#include "aeron/scene/scene3d.h"
#include "aeron/scene/world.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/render_math.h"
#include "tie_runtime/snapshot/snapshot.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COCKPIT3D_MAX_BYTES ((size_t)512 * 1024 * 1024)

/* The cockpit view name (TieCockpitState.view_name, for example "TIEFTR12")
 * starts with the craft's prefix. Only the TIE Fighter has a cooked cockpit
 * for now; the other craft keep their 2D cockpit. */
typedef struct TieCockpit3dEntry {
	const char* view_prefix;
	const char* file; /* relative to the TFRemastered cache folder */
} TieCockpit3dEntry;

static const TieCockpit3dEntry k_entries[] = {
	{ "TIEFTR", "cockpit3d/TieFighterCockpit.glb" },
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
	TieCockpit3dSlot slots[COCKPIT3D_ENTRY_COUNT];
} g_cockpit3d;

static int TieFlightCockpit3d_FindEntry(const TieSnapshot* snap) {
	if (!snap || snap->scene_kind != TIE_SCENE_FLIGHT || snap->cockpit.view_idx != 0 ||
		!snap->cockpit.view_name[0])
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
		Aeron_LogWarn("tie.cockpit3d", "3D cockpit requested but paths.tfremastered_cache is empty; using the 2D cockpit");
		return;
	}
	g_cockpit3d.vfs = AeronVfs_Create(&(AeronVfsConfig) { .asset_root = cache_dir });
	if (!g_cockpit3d.vfs) {
		Aeron_LogWarn("tie.cockpit3d", "could not open the TFRemastered cache folder %s; using the 2D cockpit",
					  cache_dir);
		return;
	}
	g_cockpit3d.enabled = true;
	Aeron_LogInfo("tie.cockpit3d", "3D cockpit enabled, cache folder %s", cache_dir);
}

bool TieFlightCockpit3d_Active(const TieSnapshot* snap) {
	if (!g_cockpit3d.enabled || !TieRemasteredMode_Active())
		return false;
	const int index = TieFlightCockpit3d_FindEntry(snap);
	if (index < 0)
		return false;
	const TieCockpit3dSlot* s = &g_cockpit3d.slots[index];
	return !s->tried || s->ready;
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

void TieFlightCockpit3d_Prepare(AeronCommandBuffer* cmd, const TieSnapshot* snap) {
	if (!cmd || !g_cockpit3d.enabled || !TieRemasteredMode_Active())
		return;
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
		Aeron_LogWarn("tie.cockpit3d", "cannot read %s from the TFRemastered cache; using the 2D cockpit", path);
		return;
	}
	const bool built = Aeron_FlightModelBuildMemory(bytes, size, path, &s->model);
	free(bytes);
	if (!built) {
		Aeron_LogWarn("tie.cockpit3d", "%s is not a valid flight model; using the 2D cockpit", path);
		return;
	}
	AeronSceneMeshCreateStatus status = AERON_SCENE_MESH_CREATE_SUCCESS;
	s->mesh = AeronScene_MeshCreate(cmd, &s->model, "cockpit3d", &status);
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
	s->ready = true;
	Aeron_LogInfo("tie.cockpit3d", "loaded %s: %u vertices, %u primitives, %u materials, pilot eye %s", path,
				  s->mesh->vertex_count, s->mesh->total_prim_count, s->mesh->material_count,
				  s->has_eye ? "found" : "missing (using the craft origin)");
}

void TieFlightCockpit3d_Submit(AeronScene3D* scene, const TieSnapshot* snap) {
	if (!scene || !g_cockpit3d.enabled || !TieRemasteredMode_Active())
		return;
	const int index = TieFlightCockpit3d_FindEntry(snap);
	if (index < 0)
		return;
	const TieCockpit3dSlot* s = &g_cockpit3d.slots[index];
	if (!s->ready)
		return;

	/* The cockpit rides on the player's craft. */
	const TieFlightObjectState* fl = NULL;
	for (uint16_t i = 0; i < snap->flight_count; ++i) {
		if (snap->flights[i].slot == snap->camera.target_obj_slot) {
			fl = &snap->flights[i];
			break;
		}
	}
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
	in.shadow_flags = AERON_SCENE_INSTANCE_NO_CAST_SHADOW;

	const float origin[3] = { 0.0f, 0.0f, 0.0f };
	TieRenderMath_Mat4FromQuaternionTranslation(in.transform, fl->ori, origin, AERON_OPT_UNITS_PER_METER);
	float position[3];
	if (s->has_eye) {
		/* Put the model's pilot eye on the camera, which is the local origin. */
		const float* m = in.transform;
		position[0] = -(m[0] * s->eye[0] + m[1] * s->eye[1] + m[2] * s->eye[2]);
		position[1] = -(m[4] * s->eye[0] + m[5] * s->eye[1] + m[6] * s->eye[2]);
		position[2] = -(m[8] * s->eye[0] + m[9] * s->eye[1] + m[10] * s->eye[2]);
	} else {
		AeronWorld_LocalI32(snap->camera.world_pos, fl->world_pos, position);
	}
	in.transform[3] = position[0];
	in.transform[7] = position[1];
	in.transform[11] = position[2];
	memcpy(in.prev_transform, in.transform, sizeof in.prev_transform);
	AeronScene_AddMeshInstance(scene, &in);
}
