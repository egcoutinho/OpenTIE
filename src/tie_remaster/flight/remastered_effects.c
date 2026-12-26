#include "tie_remaster/flight/remastered_effects.h"

#include "aeron/log.h"
#include "aeron/render.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/remastered_mode.h"
#include "tie_remaster/flight/remastered_sky.h"

#include <string.h>

#define EFFECTS_DIR "cockpits/effects"

static struct {
	bool tried, data_tried;
	AeronEffectAtlas* atlas;
	AeronEffectData* data;
	AeronScene3D* scene; /* the last one that was given the atlas */
} g_effects;

AeronEffectAtlas* TieRemasteredEffects_Atlas(void) {
	AeronVfs* vfs = TieRemasteredMode_Active() ? TieRemasteredSky_Vfs() : NULL;
	if (!vfs)
		return NULL;
	if (!g_effects.tried)
		g_effects.atlas = AeronEffectAtlas_Create(vfs, AERON_VFS_ROOT_ASSET, EFFECTS_DIR);
	g_effects.tried = true;
	return g_effects.atlas;
}

const AeronEffectData* TieRemasteredEffects_Data(void) {
	return TieRemasteredMode_Active() ? g_effects.data : NULL;
}

void TieRemasteredEffects_BeginFrame(void) { AeronEffectAtlas_Commit(g_effects.atlas); }

bool TieRemasteredEffects_Prepare(void) {
	AeronEffectAtlas* atlas = TieRemasteredEffects_Atlas();
	if (!atlas || g_effects.data_tried)
		return false;
	g_effects.data_tried = true;
	/* A command buffer of its own, submitted now: the ships are loaded with theirs, and when one of them makes the
	 * atlas grow, it copies what is already there. */
	AeronCommandBuffer* cmd = Aeron_AcquireCommandBuffer();
	if (!cmd)
		return false;
	g_effects.data = AeronEffectData_Load(atlas, cmd);
	if (!Aeron_SubmitCommandBuffer(cmd)) {
		AeronEffectData_Destroy(g_effects.data);
		g_effects.data = NULL;
	}
	if (!g_effects.data)
		Aeron_LogWarn("tie.remastered", "cannot load the pictures of " EFFECTS_DIR "; no blast marks on the hulls");
	return g_effects.data != NULL;
}

void TieRemasteredEffects_SetScene(AeronScene3D* scene) {
	g_effects.scene = scene;
	AeronScene_SetEffectAtlas(scene, g_effects.atlas);
}

void TieRemasteredEffects_Release(void) {
	if (g_effects.scene)
		AeronScene_SetEffectAtlas(g_effects.scene, NULL);
	AeronEffectData_Destroy(g_effects.data);
	AeronEffectAtlas_Destroy(g_effects.atlas);
	memset(&g_effects, 0, sizeof g_effects);
}
