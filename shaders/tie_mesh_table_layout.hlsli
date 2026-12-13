#ifndef TIE_MESH_TABLE_LAYOUT_H
#define TIE_MESH_TABLE_LAYOUT_H

/* The classic renderer's mesh table: per craft, a 3x4 affine per mesh, then
 * visibility, highlight, markings and emissive, packed 4 meshes per float4.
 * Shared by the C builder (TieClassicMeshTable) and the classic vertex
 * shaders. The classic path never draws more than 50 meshes per craft. */
#define TIE_CLASSIC_MESH_SLOTS       50
#define TIE_MESH_PACKED_LANES        ((TIE_CLASSIC_MESH_SLOTS + 3) / 4)

#define TIE_MESH_TABLE_ROWS_VEC4     (TIE_CLASSIC_MESH_SLOTS * 3)
#define TIE_MESH_VISIBILITY_OFFSET   (TIE_MESH_TABLE_ROWS_VEC4)
#define TIE_MESH_HIGHLIGHT_OFFSET    (TIE_MESH_VISIBILITY_OFFSET + TIE_MESH_PACKED_LANES)
#define TIE_MESH_MARKINGS_OFFSET     (TIE_MESH_HIGHLIGHT_OFFSET + TIE_MESH_PACKED_LANES)
#define TIE_MESH_EMISSIVE_OFFSET     (TIE_MESH_MARKINGS_OFFSET + TIE_MESH_PACKED_LANES)
#define TIE_MESH_TABLE_STRIDE_VEC4   (TIE_MESH_EMISSIVE_OFFSET + TIE_MESH_PACKED_LANES)

#endif /* TIE_MESH_TABLE_LAYOUT_H */
