#ifndef EMBROIDERY_OPS_H
#define EMBROIDERY_OPS_H

#include "model.h"

constexpr size_t MAX_HISTORY_STATES = 32U;
constexpr size_t MAX_HISTORY_BYTES = 128U * 1024U * 1024U;

typedef struct {
    StitchDesign states[MAX_HISTORY_STATES];
    size_t state_count;
    size_t current_index;
} EditHistory;

typedef struct {
    int32_t pitch_units;
    size_t cluster_count;
    size_t total_segments;
    int32_t *cluster_center_x;
    int32_t *cluster_center_y;
    uint8_t *cluster_keep_flags;
    int32_t *segment_cluster_id;
    uint64_t built_revision;
    bool valid;
} CrossClusterCache;

typedef struct {
    double applied_scale;
    int32_t target_cross_pitch_units;
    size_t filtered_micro_stitches;
    size_t subdivided_long_stitches;
    size_t preserved_lock_ends;
    bool cross_grid_quantized;
    bool density_warning;
} ScaleDesignReport;

typedef struct {
    size_t optimized_cross_count;
    size_t chains_before;
    size_t chains_after;
    size_t stitches_before;
    size_t stitches_after;
    size_t jumps_before;
    size_t jumps_after;
    size_t preserved_non_cross_chains;
} RouteOptimizeReport;

CrossGridInfo detect_cross_stitch_grid(const StitchDesign *design);
bool detect_cross_profile_at_point(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    int32_t world_x,
    int32_t world_y,
    CrossGridInfo fallback_grid,
    CrossGridInfo *profile_out,
    size_t *block_index_out,
    bool *matched_cross_out
);
const char *cross_top_diagonal_label(CrossTopDiagonal top_diagonal);
const char *cross_stitch_style_label(CrossStitchStyle cross_style);
const char *cross_route_mode_label(CrossRouteMode route_mode);

bool is_cross_diagonal_for_pitch(
    StitchPoint start_point,
    StitchPoint end_point,
    int32_t pitch_units
);
bool is_cross_center_connector(
    StitchPoint start_point,
    StitchPoint end_point,
    int32_t pitch_units
);

void cross_cluster_cache_init(CrossClusterCache *cache);
void cross_cluster_cache_free(CrossClusterCache *cache);
void cross_cluster_cache_invalidate(CrossClusterCache *cache);
bool cross_cluster_cache_build(
    CrossClusterCache *cache,
    const StitchDesign *design,
    int32_t pitch_units,
    ScratchArena *scratch
);

bool build_edit_segment_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    EditOperationKind operation,
    CutRectangle rectangle,
    int32_t split_coordinate,
    bool keep_second_half,
    uint8_t *keep_mask,
    size_t mask_length
);
bool build_edit_segment_mask_cached(
    CrossClusterCache *cache,
    const StitchDesign *design,
    CrossGridInfo grid,
    EditOperationKind operation,
    CutRectangle rectangle,
    int32_t split_coordinate,
    bool keep_second_half,
    uint8_t *keep_mask,
    size_t mask_length,
    ScratchArena *scratch
);
bool append_locked_subchain(
    StitchDesign *destination,
    const StitchPoint *source_points,
    size_t run_start_index,
    size_t run_point_count,
    size_t color_block_index,
    bool cut_at_start,
    bool cut_at_end
);
bool reorder_cutout_chains_by_side(StitchDesign *design, CutRectangle cutout_rectangle);
bool apply_edit_operation(
    const StitchDesign *source,
    CrossGridInfo grid,
    EditOperationKind operation,
    CutRectangle rectangle,
    int32_t split_coordinate,
    bool keep_second_half,
    StitchDesign *result
);

void world_to_grid_cell(
    int32_t world_x,
    int32_t world_y,
    CrossGridInfo grid,
    int32_t *cell_column_out,
    int32_t *cell_row_out
);
CutRectangle resolve_cross_box_at_point(
    const StitchDesign *design,
    CrossGridInfo grid,
    int32_t world_x,
    int32_t world_y,
    bool *snapped_to_stitch_out
);
CutRectangle resolve_cross_box_at_point_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    CrossGridInfo grid,
    int32_t world_x,
    int32_t world_y,
    bool *snapped_to_stitch_out
);
size_t select_cross_box_in_mask(
    const StitchDesign *design,
    CutRectangle cross_box,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode
);
size_t select_cross_box_in_mask_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    CutRectangle cross_box,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode
);
size_t select_cross_at_point_in_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    int32_t world_x,
    int32_t world_y,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode,
    CutRectangle *resolved_box_out
);
size_t select_crosses_in_rectangle_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    CutRectangle selection_rectangle,
    uint8_t *segment_mask,
    size_t mask_length
);
size_t select_segments_in_rectangle_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    CutRectangle selection_rectangle,
    uint8_t *segment_mask,
    size_t mask_length
);
bool point_hits_selected_segment_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    const uint8_t *segment_mask,
    size_t mask_length,
    int32_t world_x,
    int32_t world_y,
    int32_t maximum_distance_units
);
bool collect_masked_segment_spans(
    const StitchDesign *design,
    const uint8_t *segment_mask,
    size_t mask_length,
    DragSegmentSpan **spans_io,
    size_t *span_count_out,
    size_t *span_capacity_io,
    CutRectangle *bounds_out,
    size_t *selected_segments_out
);
int32_t compute_drag_step_offset(int32_t raw_delta, int32_t pitch_units, bool free_mode);
bool find_nearest_chain_at_point(
    const StitchDesign *design,
    int32_t world_x,
    int32_t world_y,
    int32_t maximum_distance_units,
    size_t *out_chain_index
);
bool find_nearest_chain_at_point_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    int32_t world_x,
    int32_t world_y,
    int32_t maximum_distance_units,
    size_t *out_chain_index
);
size_t select_connected_element_in_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    size_t seed_chain_index,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode
);
size_t select_connected_element_in_mask_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    size_t seed_chain_index,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode
);

bool delete_masked_segments(
    const StitchDesign *source,
    int32_t cross_pitch_units,
    const uint8_t *segment_mask,
    size_t mask_length,
    StitchDesign *result
);
bool recolor_masked_segments(
    const StitchDesign *source,
    const uint8_t *segment_mask,
    size_t mask_length,
    uint8_t new_janome_index,
    StitchDesign *result
);
bool shift_masked_segments(
    const StitchDesign *source,
    const uint8_t *segment_mask,
    size_t mask_length,
    int32_t delta_x,
    int32_t delta_y,
    StitchDesign *result,
    uint8_t **updated_mask_out,
    size_t *updated_mask_length_out
);

bool move_color_block_order(StitchDesign *design, size_t block_index, int32_t direction);
bool remove_color_block_at(StitchDesign *design, size_t target_block_index);
bool merge_duplicate_color_blocks(StitchDesign *design);

bool draw_single_cross_into_design(
    StitchDesign *design,
    CrossGridInfo grid,
    int32_t cell_column,
    int32_t cell_row,
    size_t color_block_index
);
bool optimize_masked_cross_routing(
    const StitchDesign *source,
    CrossGridInfo grid,
    const uint8_t *segment_mask,
    size_t mask_length,
    StitchDesign *result,
    RouteOptimizeReport *report_out
);
bool build_strip_design(const StripPattern *pattern, StitchDesign *result);
bool insert_design_fragment(
    const StitchDesign *base_design,
    const StitchDesign *fragment,
    int32_t offset_x,
    int32_t offset_y,
    StitchDesign *result
);

void rotate_design_90_clockwise(StitchDesign *design);
void mirror_design_horizontal(StitchDesign *design);
void mirror_design_vertical(StitchDesign *design);
void shift_design_center(StitchDesign *design, int32_t delta_x, int32_t delta_y);
bool preview_design_scale_metrics(
    const StitchDesign *source,
    CrossGridInfo grid,
    double requested_scale,
    bool floor_pitch_for_fit,
    double *effective_scale_out,
    int32_t *target_pitch_out,
    int32_t *result_width_units_out,
    int32_t *result_height_units_out,
    bool *cross_grid_quantized_out,
    bool *density_warning_out
);
bool scale_stitch_design(
    const StitchDesign *source,
    CrossGridInfo grid,
    double requested_scale,
    bool floor_pitch_for_fit,
    bool recenter_at_origin,
    StitchDesign *result,
    ScaleDesignReport *report_out
);
bool fit_design_to_hoop(
    const StitchDesign *source,
    CrossGridInfo grid,
    int32_t hoop_width_units,
    int32_t hoop_height_units,
    int32_t margin_units,
    StitchDesign *result,
    ScaleDesignReport *report_out
);

void history_init(EditHistory *history);
void history_clear(EditHistory *history);
size_t history_estimated_bytes(const EditHistory *history);
bool history_push(EditHistory *history, const StitchDesign *design);
bool history_can_undo(const EditHistory *history);
bool history_can_redo(const EditHistory *history);
bool history_undo(EditHistory *history, StitchDesign *design);
bool history_redo(EditHistory *history, StitchDesign *design);

#endif
