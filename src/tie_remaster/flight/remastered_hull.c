#include "tie_remaster/flight/remastered_hull.h"

#include "aeron/asset/flight_model.h"
#include "aeron/asset/opt_model.h"
#include "aeron/log.h"
#include "aeron/vfs.h"
#include "tie_remaster/flight/remastered_fit.h"
#include "tie_remaster/flight/remastered_sky.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HULL_MAX_BYTES ((size_t)512 * 1024 * 1024)

/* The original part that each part of the drawn model stands for. */
static void RemasteredHull_Parts(const TieShipFit* fit, uint8_t out[AERON_MAX_MESH_COMPONENTS]) {
	memset(out, TIE_DRAWN_HULL_NO_PART, AERON_MAX_MESH_COMPONENTS);
	for (uint32_t p = 0; p < fit->part_count; ++p)
		out[fit->parts[p].part] = fit->parts[p].original;
}

static bool RemasteredHull_Faces(const TieShipFit* fit, TieDrawnModel* drawn) {
	const AeronFlightModel* model = fit->model;
	uint8_t originals[AERON_MAX_MESH_COMPONENTS];
	RemasteredHull_Parts(fit, originals);
	const AeronFlightComponentSet* hidden = TieShipFit_HiddenParts(model);

	size_t count = 0;
	for (uint32_t c = 0; c < model->component_count; ++c)
		count += model->components[c].topology.face_count;
	TieDrawnFace* out = malloc((count + 1u) * sizeof *out);
	if (!out)
		return false;
	uint32_t written = 0;
	for (uint32_t c = 0; c < model->component_count; ++c) {
		if (hidden && hidden->members[c >> 5] >> (c & 31u) & 1u)
			continue;
		const AeronFlightTopology* topology = &model->components[c].topology;
		for (uint32_t f = 0; f < topology->face_count; ++f) {
			TieDrawnFace* face = &out[written++];
			face->part = originals[c];
			face->piece = (uint8_t)c;
			/* The loader mirrors the model into the game's axes, which turns every face inside out. In the opposite
			 * order the corners face the drawn side again. */
			for (int corner = 0; corner < 3; ++corner)
				face->corners[corner] =
					TieShipFit_Point(fit, c, topology->positions[topology->faces[f].indices[2 - corner]]);
		}
	}
	drawn->faces = out;
	drawn->face_count = written;
	return true;
}

static bool RemasteredHull_Turns(const TieShipFit* fit, const TieFlightModelView* original, TieDrawnModel* drawn) {
	TieShipTurn turns[TIE_SHIP_MAX_TURNS];
	const uint32_t count = TieShipFit_Turns(fit, original, turns);
	drawn->turns = malloc((count + 1u) * sizeof *drawn->turns);
	if (!drawn->turns)
		return false;
	for (uint32_t t = 0; t < count; ++t)
		drawn->turns[t] = turns[t].turn;
	drawn->turn_count = count;
	return true;
}

bool TieRemasteredHull_Load(const TieFlightModelView* original, TieDrawnModel* drawn) {
	const TieRemasteredShipEntry* entry = TieShipFit_Find(original->model_type);
	if (!entry)
		return false;
	char file[96]; /* relative to the TFRemastered folder */
	snprintf(file, sizeof file, "ships/%s.glb", entry->model);
	AeronVfs* vfs = TieRemasteredSky_Vfs();
	uint8_t* bytes = NULL;
	size_t size = 0;
	AeronFlightModel model = { 0 };
	if (!vfs || !AeronVfs_ReadAll(vfs, AERON_VFS_ROOT_ASSET, file, HULL_MAX_BYTES, &bytes, &size)) {
		Aeron_LogWarn("tie.remastered", "cannot read %s from the Remastered folder; shots hit the original hull",
					  file);
		return false;
	}
	const bool built = Aeron_FlightModelBuildSemanticsMemory(bytes, size, file, &model);
	free(bytes);
	if (!built) {
		Aeron_LogWarn("tie.remastered", "%s is not a valid flight model; shots hit the original hull", file);
		return false;
	}
	TieShipFit fit;
	TieShipFit_Init(&fit, entry, &model, file);
	*drawn = (TieDrawnModel) { 0 };
	const bool loaded = RemasteredHull_Faces(&fit, drawn) && RemasteredHull_Turns(&fit, original, drawn);
	Aeron_FlightModelFreeSemantics(&model);
	if (!loaded) {
		Aeron_LogWarn("tie.remastered", "out of memory for the hull of %s; shots hit the original one", file);
		free(drawn->faces);
	}
	return loaded;
}
