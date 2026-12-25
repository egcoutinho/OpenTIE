#include "tie_runtime/hooks/laser_hull.h"

#include "tie/fview.h"
#include "tie/laser.h"
#include "tie/tie.h"
#include "tie_runtime/flight_assets/model_access.h"
#include "tie_runtime/runtime/profile.h"
#include "tie_runtime/timing/flight_timing.h"

#include <math.h>

/* Half a metre, at 40.96 model units per metre. */
#define LASER_HULL_MARGIN 20.0
/* collide_lasercraftcollide tests bigger craft against their own shape. */
#define LASER_HULL_MAX_CUBE_BOUND 1400
/* A step this long gives the direction of a shot well enough: it is rounded
 * by a unit or two. The first step of every shot is longer than this. */
#define LASER_HULL_LONG_STEP 500.0

typedef struct TieLaserLine {
	double point[3];
	double dir[3]; /* unit length */
} TieLaserLine;

static double TieLaserHull_Dot(const double a[3], const double b[3]) {
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* Turns v around a unit axis. */
static void TieLaserHull_Rotate(double v[3], const double axis[3], double cosine, double sine) {
	const double along = TieLaserHull_Dot(axis, v) * (1.0 - cosine);
	const double cross[3] = { axis[1] * v[2] - axis[2] * v[1], axis[2] * v[0] - axis[0] * v[2],
							  axis[0] * v[1] - axis[1] * v[0] };
	for (int i = 0; i < 3; ++i)
		v[i] = v[i] * cosine + cross[i] * sine + axis[i] * along;
}

/* Moves the line into the frame of a mesh that is turned on its pivot, the
 * way collide_testsweepagainstoptnode does. */
static void TieLaserHull_EnterMesh(TieLaserLine* line, const TieModelRotationScale* mesh, uint8_t rotation) {
	const double axis[3] = { mesh->rotation_axis.x / 32768.0, mesh->rotation_axis.y / 32768.0,
							 mesh->rotation_axis.z / 32768.0 };
	const double pivot[3] = { mesh->pivot.x, mesh->pivot.y, mesh->pivot.z };
	const double angle = rotation * (2.0 * 3.14159265358979323846 / 256.0);
	const double cosine = cos(angle);
	const double sine = sin(angle);
	for (int i = 0; i < 3; ++i)
		line->point[i] -= pivot[i];
	TieLaserHull_Rotate(line->point, axis, cosine, sine);
	TieLaserHull_Rotate(line->dir, axis, cosine, sine);
	for (int i = 0; i < 3; ++i)
		line->point[i] += pivot[i];
}

/* True when the triangle p, seen along the shot with the shot at the origin,
 * covers the origin or has an edge within the margin. */
static bool TieLaserHull_TriangleNear(double p[3][2]) {
	int left = 0;
	int right = 0;
	for (int i = 0; i < 3; ++i) {
		const double* a = p[i];
		const double* b = p[(i + 1) % 3];
		const double edge[2] = { b[0] - a[0], b[1] - a[1] };
		const double length2 = edge[0] * edge[0] + edge[1] * edge[1];
		double t = length2 > 0.0 ? -(a[0] * edge[0] + a[1] * edge[1]) / length2 : 0.0;
		t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
		const double x = a[0] + edge[0] * t;
		const double y = a[1] + edge[1] * t;
		if (x * x + y * y <= LASER_HULL_MARGIN * LASER_HULL_MARGIN)
			return true;
		const double side = a[0] * b[1] - a[1] * b[0];
		left += side > 0.0;
		right += side < 0.0;
	}
	return left == 3 || right == 3;
}

/* Tests the faces of one mesh; *tested is set when it has any. */
static bool TieLaserHull_MeshNear(const TieFlightModelView* model, const TieModelMeshView* mesh,
								  const TieLaserLine* line, bool* tested) {
	/* Two axes across the shot: the plane in which it is a point. */
	const double* d = line->dir;
	const double size[3] = { fabs(d[0]), fabs(d[1]), fabs(d[2]) };
	const int smallest = size[0] <= size[1] && size[0] <= size[2] ? 0 : size[1] <= size[2] ? 1 : 2;
	double u[3];
	for (int i = 0; i < 3; ++i)
		u[i] = (i == smallest ? 1.0 : 0.0) - d[smallest] * d[i];
	const double scale = 1.0 / sqrt(TieLaserHull_Dot(u, u));
	for (int i = 0; i < 3; ++i)
		u[i] *= scale;
	const double v[3] = { d[1] * u[2] - d[2] * u[1], d[2] * u[0] - d[0] * u[2], d[0] * u[1] - d[1] * u[0] };

	const TieModelCollisionNode* root = &model->collision_nodes[mesh->collision_root];
	for (uint16_t child = 0; child < root->child_count; ++child) {
		const TieModelCollisionNode* node = &model->collision_nodes[root->first_child + child];
		if (node->kind != TIE98_OPT_NODE_FACE_DATA)
			continue;
		for (uint32_t i = 0; i < node->face_count; ++i) {
			const int32_t* indices = model->collision_faces[node->first_face + i].vertex_indices;
			double corners[3][2];
			for (int k = 0; k < 3; ++k) {
				const TieModelVec3f* vertex = &mesh->vertices[indices[k]];
				const double from_line[3] = { vertex->x - line->point[0], vertex->y - line->point[1],
											  vertex->z - line->point[2] };
				corners[k][0] = TieLaserHull_Dot(from_line, u);
				corners[k][1] = TieLaserHull_Dot(from_line, v);
			}
			*tested = true;
			if (TieLaserHull_TriangleNear(corners))
				return true;
		}
	}
	return false;
}

/* The whole line of the shot counts, not only this frame's step of it. The
 * answer then does not depend on the length of the step, and a hit lands at
 * the moment the original game gives it. */
static bool TieLaserHull_LineNearModel(const TieFlightModelView* model, const CraftData* craft,
									   const TieLaserLine* line) {
	bool tested = false;
	for (uint16_t i = 0; i < model->mesh_count; ++i) {
		const TieModelMeshView* mesh = &model->meshes[i];
		if (craft->mesh_state[i] != MESH_STATE_VISIBLE)
			continue;
		TieLaserLine local = *line;
		if (craft->mesh_rotation[i] && mesh->has_rotation_scale)
			TieLaserHull_EnterMesh(&local, &mesh->rotation_scale, craft->mesh_rotation[i]);
		if (TieLaserHull_MeshNear(model, mesh, &local, &tested))
			return true;
	}
	return !tested; /* nothing to test against: keep the original hit */
}

static bool TieLaserHull_Applies(uint16_t target_obj_idx) {
	return TieFlightTiming_LaserHits() == TIE_LASER_HITS_HULL && TieProfile_UsesTie98Logic() &&
		   target_obj_idx < NUM_CRAFTS &&
		   species_table[objects[target_obj_idx].ship_idx].bound_hwidth <= LASER_HULL_MAX_CUBE_BOUND;
}

/* The motion of a shot as the target sees it, from the two speeds. The steps
 * in world units are rounded, and at a high update rate that turns the line
 * by metres at long range. */
static void TieLaserHull_MotionFromSpeeds(FlightObject* from, int32_t shot_speed, FlightObject* target,
										  double motion[3]) {
	if (from->move_dirty)
		fview_calcrotatemove(from->pitch, from->heading, from);
	if (target->move_dirty)
		fview_calcrotatemove(target->pitch, target->heading, target);
	const double speed = target->current_speed;
	motion[0] = (double)shot_speed * from->moveX - speed * target->moveX;
	motion[1] = (double)shot_speed * from->moveY - speed * target->moveY;
	motion[2] = (double)shot_speed * from->moveZ - speed * target->moveZ;
}

/* start and motion are relative to the target, in world axes. */
static bool TieLaserHull_LineMisses(const double start[3], const double motion[3], FlightObject* target) {
	const double length = sqrt(TieLaserHull_Dot(motion, motion));
	if (length < 1.0)
		return false; /* no direction to look along */
	if (target->orient_dirty) {
		fview_calcrotatemove(target->pitch, target->heading, target);
		fview_calcrotateorient(target->roll, 0, target);
	}
	/* Model axes: side, back, up. */
	const double axes[3][3] = { { target->side_x, target->side_y, target->side_z },
								{ -target->fwd_x, -target->fwd_y, -target->fwd_z },
								{ target->up_x, target->up_y, target->up_z } };
	TieLaserLine line;
	for (int i = 0; i < 3; ++i) {
		line.point[i] = TieLaserHull_Dot(axes[i], start) / 32768.0;
		line.dir[i] = TieLaserHull_Dot(axes[i], motion) / (32768.0 * length);
	}
	const double scale = 1.0 / sqrt(TieLaserHull_Dot(line.dir, line.dir));
	for (int i = 0; i < 3; ++i)
		line.dir[i] *= scale;
	return !TieLaserHull_LineNearModel(modelmesh_require_model(target->ship_idx), target->craft_ptr, &line);
}

bool TieLaserHull_ShotMisses(uint16_t shot_obj_idx, uint16_t target_obj_idx) {
	FlightObject* shot = &objects[shot_obj_idx];
	if (!TieLaserHull_Applies(target_obj_idx) || shot->genus != GENUS_PROJECTILE_PLAYER ||
		projectile_is_warhead_type[shot->ship_idx - WEAPON_SPECIES_BASE])
		return false;
	FlightObject* target = &objects[target_obj_idx];
	const double start[3] = { laserxold - craftxold, laseryold - craftyold, laserzold - craftzold };
	double motion[3] = { (laserx - craftx) - start[0], (lasery - crafty) - start[1],
						 (laserz - craftz) - start[2] };
	if (TieLaserHull_Dot(motion, motion) < LASER_HULL_LONG_STEP * LASER_HULL_LONG_STEP)
		TieLaserHull_MotionFromSpeeds(shot, shot->current_speed, target, motion);
	return TieLaserHull_LineMisses(start, motion, target);
}

bool TieLaserHull_AimMisses(uint16_t shooter_obj_idx, int32_t shot_speed, int32_t shot_length,
							uint16_t target_obj_idx) {
	if (!TieLaserHull_Applies(target_obj_idx))
		return false;
	FlightObject* shooter = &objects[shooter_obj_idx];
	FlightObject* target = &objects[target_obj_idx];
	double motion[3];
	TieLaserHull_MotionFromSpeeds(shooter, shot_speed, target, motion);
	const double ahead = shot_length / 32768.0;
	const double start[3] = { laserxold - craftxold + ahead * shooter->moveX,
							  laseryold - craftyold + ahead * shooter->moveY,
							  laserzold - craftzold + ahead * shooter->moveZ };
	return TieLaserHull_LineMisses(start, motion, target);
}
