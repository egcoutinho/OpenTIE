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

/* A point of the model file, in metres, in the game's place and units. */
static TieModelVec3f RemasteredHull_Point(const TieShipFit* fit, const float matrix[16], uint32_t part,
										  AeronFlightVec3 point) {
	float p[3] = { point.x, point.y, point.z };
	TieShipFit_Vertex(fit, part, p, NULL, NULL);
	float out[3];
	for (int axis = 0; axis < 3; ++axis) {
		const float* row = &matrix[axis * 4];
		out[axis] = (row[0] * p[0] + row[1] * p[1] + row[2] * p[2] + row[3]) * AERON_OPT_UNITS_PER_METER;
	}
	return (TieModelVec3f) { out[0], out[1], out[2] };
}

static bool RemasteredHull_Faces(const TieRemasteredShipEntry* entry, const AeronFlightModel* model, const char* file,
								 TieDrawnFace** faces, uint32_t* face_count) {
	TieShipFit fit;
	uint8_t originals[AERON_MAX_MESH_COMPONENTS];
	float matrix[16];
	TieShipFit_Init(&fit, entry, model, file);
	TieShipFit_Matrix(entry, matrix);
	RemasteredHull_Parts(&fit, originals);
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
				face->corners[corner] = RemasteredHull_Point(
					&fit, matrix, c, topology->positions[topology->faces[f].indices[2 - corner]]);
		}
	}
	*faces = out;
	*face_count = written;
	return true;
}

bool TieRemasteredHull_Load(uint16_t species, TieDrawnFace** faces, uint32_t* face_count) {
	const TieRemasteredShipEntry* entry = TieShipFit_Find(species);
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
	const bool loaded = RemasteredHull_Faces(entry, &model, file, faces, face_count);
	Aeron_FlightModelFreeSemantics(&model);
	if (!loaded)
		Aeron_LogWarn("tie.remastered", "out of memory for the hull of %s; shots hit the original one", file);
	return loaded;
}
