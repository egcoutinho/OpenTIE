# Modern renderer for the game application.
add_library(tie_remaster STATIC
    briefing_map.c
    remaster.c
    flight/cockpit/renderer.c
    flight/cockpit/messages.c
    flight/cockpit/reticle.c
    flight/cockpit/screen_text.c
    flight/cockpit/screens.c
    flight/cockpit/target_screen.c
    flight/cockpit/text_screens.c
    flight/cockpit/layout.c
    flight/cockpit/text.c
    flight/backdrops.c
    flight/billboards.c
    flight/classic_lighting.c
    flight/cockpit3d.c
    flight/engine_glows.c
    flight/hull_arcs.c
    flight/hull_decal.c
    flight/hull_marks.c
    flight/inflight_map.c
    flight/map_art.c
    flight/remastered_bolts.c
    flight/remastered_dust.c
    flight/remastered_effects.c
    flight/remastered_explosions.c
    flight/remastered_fit.c
    flight/remastered_hull.c
    flight/remastered_mode.c
    flight/remastered_ships.c
    flight/remastered_sky.c
    flight/remastered_split.c
    flight/remastered_suns.c
    flight/remastered_turns.c
    flight/renderer.c
    flight/classic_draw.c
    flight/mesh_draw.c
    flight/scene_mesh.c
    flight/line_draw.c
    flight/render_math.c
    flight/mesh_common.c
    flight/passes.c
    flight/pipelines.c
    flight/classic_mesh.c
    flight/hyperspace.c
    flight/hyperstars.c
    flight/pbr.c
    flight/point_lights.c
    flight/sprite_cache.c
    flight/stars.c
    flight/target_display.c
    flight/world_ambient.c
    integration/snapshot_adapter.c
)
if(TIE_ENABLE_DEBUG_UI)
    target_sources(tie_remaster PRIVATE
        debug/debug_tools.cpp
        debug/camera_inspector.cpp
        debug/world_ambient_editor.cpp
        debug/gltf_mesh_inspector.cpp
        debug/motion_blur_inspector.cpp
        debug/hdr_inspector.cpp
        debug/cockpit_inspector.cpp)
endif()
target_include_directories(tie_remaster PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tie_remaster
    PUBLIC aeron aeron_scene aeron_asset tie_formats
    PRIVATE tie_core tie_remaster_scene2d aeron_opt PkgConfig::ZSTD tie_libm)
target_compile_definitions(tie_remaster PRIVATE TIE_SHADER_DIR="${TIE_SHADER_BINARY_DIR}")
if(TIE_GPU_DEBUG_LABELS)
    target_compile_definitions(tie_remaster PRIVATE TIE_GPU_DEBUG_LABELS=1)
else()
    target_compile_definitions(tie_remaster PRIVATE TIE_GPU_DEBUG_LABELS=0)
endif()
tie_enable_warnings(tie_remaster)
