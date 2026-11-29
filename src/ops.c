#include "ops.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    size_t color_block_index;
    int32_t cell_col;
    int32_t cell_row;
    uint16_t slash_count;
    uint16_t backslash_count;
    uint8_t last_slope;
    uint8_t slope_switches;
    bool has_center_connector;
    bool is_occupied;
} CrossCellStat;

static int64_t point_distance_squared_i64(StitchPoint first, StitchPoint second);
static void detect_chain_lock_bounds(
    const StitchPoint *chain_points,
    size_t point_count,
    bool start_was_cut,
    bool end_was_cut,
    size_t *body_start_out,
    size_t *body_end_out,
    bool *has_start_lock_out,
    bool *has_end_lock_out
);

typedef struct {
    int32_t position_x;
    int32_t position_y;
    size_t local_chain_index;
    int32_t next_node_index;
} SpatialVertexNode;

typedef struct {
    uint8_t color_index;
    int64_t sum_center_x;
    int64_t sum_center_y;
    int32_t canonical_center_x;
    int32_t canonical_center_y;
    uint32_t diagonal_count;
    bool keep_cluster;
} CrossCluster;

typedef struct {
    size_t cluster_index;
    int32_t next_node_index;
} CrossClusterNode;

static uint64_t hash_block_and_cell(size_t block_index, int32_t cell_x, int32_t cell_y) {
    uint64_t hash_value = 14695981039346656037ULL;
    hash_value ^= (uint64_t)block_index;
    hash_value *= 1099511628211ULL;
    hash_value ^= (uint64_t)(uint32_t)cell_x;
    hash_value *= 1099511628211ULL;
    hash_value ^= (uint64_t)(uint32_t)cell_y;
    hash_value *= 1099511628211ULL;
    return hash_value;
}

static uint64_t hash_color_and_cell(uint8_t color_index, int32_t cell_x, int32_t cell_y) {
    uint64_t hash_value = 14695981039346656037ULL;
    hash_value ^= (uint64_t)color_index;
    hash_value *= 1099511628211ULL;
    hash_value ^= (uint64_t)(uint32_t)cell_x;
    hash_value *= 1099511628211ULL;
    hash_value ^= (uint64_t)(uint32_t)cell_y;
    hash_value *= 1099511628211ULL;
    return hash_value;
}

static uint64_t hash_two_int32(int32_t cell_x, int32_t cell_y) {
    uint64_t hash_value = 14695981039346656037ULL;
    hash_value ^= (uint64_t)(uint32_t)cell_x;
    hash_value *= 1099511628211ULL;
    hash_value ^= (uint64_t)(uint32_t)cell_y;
    hash_value *= 1099511628211ULL;
    return hash_value;
}

static size_t compute_power_of_two_buckets(size_t target_entries, size_t max_buckets) {
    size_t bucket_count = 1024U;
    size_t desired_buckets = 0U;
    if (ckd_mul(&desired_buckets, target_entries, (size_t)2U)) {
        return max_buckets;
    }
    while (bucket_count < desired_buckets && bucket_count < max_buckets) {
        size_t doubled_buckets = 0U;
        if (ckd_mul(&doubled_buckets, bucket_count, (size_t)2U) || doubled_buckets > max_buckets) {
            return max_buckets;
        }
        bucket_count = doubled_buckets;
    }
    return bucket_count;
}

static CrossCellStat *find_or_insert_cross_cell_stat(
    CrossCellStat *table,
    size_t table_mask,
    size_t *occupied_slots,
    size_t maximum_occupied_slots,
    size_t color_block_index,
    int32_t cell_col,
    int32_t cell_row
) {
    size_t slot_index = (size_t)hash_block_and_cell(color_block_index, cell_col, cell_row) & table_mask;
    for (size_t probe_step = 0U; probe_step <= table_mask; probe_step += 1U) {
        CrossCellStat *slot = &table[slot_index];
        if (!slot->is_occupied) {
            if (*occupied_slots >= maximum_occupied_slots) {
                return nullptr;
            }
            *slot = (CrossCellStat){
                .color_block_index = color_block_index,
                .cell_col = cell_col,
                .cell_row = cell_row,
                .is_occupied = true
            };
            *occupied_slots += 1U;
            return slot;
        }
        if (slot->color_block_index == color_block_index &&
            slot->cell_col == cell_col &&
            slot->cell_row == cell_row) {
            return slot;
        }
        slot_index = (slot_index + 1U) & table_mask;
    }
    return nullptr;
}

static uint8_t diagonal_slope_code(StitchPoint start_point, StitchPoint end_point) {
    const int64_t delta_x = (int64_t)end_point.position_x - (int64_t)start_point.position_x;
    const int64_t delta_y = (int64_t)end_point.position_y - (int64_t)start_point.position_y;
    if ((delta_x > 0LL && delta_y > 0LL) || (delta_x < 0LL && delta_y < 0LL)) {
        return 2U; /* '\' diagonal in screen coordinates (+X right, +Y down) */
    }
    return 1U; /* '/' diagonal */
}

static bool measure_diagonal_pitch(
    StitchPoint start_point,
    StitchPoint end_point,
    int32_t *pitch_out
) {
    int64_t delta_x = (int64_t)end_point.position_x - (int64_t)start_point.position_x;
    if (delta_x < 0LL) {
        delta_x = -delta_x;
    }
    int64_t delta_y = (int64_t)end_point.position_y - (int64_t)start_point.position_y;
    if (delta_y < 0LL) {
        delta_y = -delta_y;
    }
    int64_t axis_difference = delta_x - delta_y;
    if (axis_difference < 0LL) {
        axis_difference = -axis_difference;
    }
    if (axis_difference > 2LL ||
        delta_x < MIN_CROSS_PITCH_UNITS || delta_x > MAX_CROSS_PITCH_UNITS ||
        delta_y < MIN_CROSS_PITCH_UNITS || delta_y > MAX_CROSS_PITCH_UNITS) {
        return false;
    }
    *pitch_out = (int32_t)((delta_x + delta_y) / 2LL);
    return true;
}

static bool measure_paired_half_diagonal_pitch(
    StitchPoint first_point,
    StitchPoint middle_point,
    StitchPoint end_point,
    int32_t *pitch_out
) {
    const int64_t dx1 = (int64_t)middle_point.position_x - (int64_t)first_point.position_x;
    const int64_t dy1 = (int64_t)middle_point.position_y - (int64_t)first_point.position_y;
    const int64_t dx2 = (int64_t)end_point.position_x - (int64_t)middle_point.position_x;
    const int64_t dy2 = (int64_t)end_point.position_y - (int64_t)middle_point.position_y;
    if ((dx1 > 0LL) != (dx2 > 0LL) || (dy1 > 0LL) != (dy2 > 0LL) ||
        dx1 == 0LL || dy1 == 0LL || dx2 == 0LL || dy2 == 0LL) {
        return false;
    }
    int64_t diff_x = dx1 - dx2;
    if (diff_x < 0LL) {
        diff_x = -diff_x;
    }
    int64_t diff_y = dy1 - dy2;
    if (diff_y < 0LL) {
        diff_y = -diff_y;
    }
    if (diff_x > 2LL || diff_y > 2LL) {
        return false;
    }
    return measure_diagonal_pitch(first_point, end_point, pitch_out);
}

const char *cross_top_diagonal_label(CrossTopDiagonal top_diagonal) {
    if (top_diagonal == CROSS_TOP_SLASH) {
        return "/";
    }
    return "\\";
}

const char *cross_stitch_style_label(CrossStitchStyle cross_style) {
    if (cross_style == CROSS_STYLE_CENTER) {
        return "Center";
    }
    if (cross_style == CROSS_STYLE_LAYERED) {
        return "Layered";
    }
    return "Edge";
}

const char *cross_route_mode_label(CrossRouteMode route_mode) {
    if (route_mode == CROSS_ROUTE_ZIGZAG) {
        return "Zig";
    }
    return "Row";
}

static bool detect_grid_edge_segment(StitchPoint first_point, StitchPoint second_point, int32_t pitch) {
    int64_t abs_x = (int64_t)second_point.position_x - (int64_t)first_point.position_x;
    if (abs_x < 0LL) {
        abs_x = -abs_x;
    }
    int64_t abs_y = (int64_t)second_point.position_y - (int64_t)first_point.position_y;
    if (abs_y < 0LL) {
        abs_y = -abs_y;
    }
    int64_t err_x = abs_x - (int64_t)pitch;
    if (err_x < 0LL) {
        err_x = -err_x;
    }
    int64_t err_y = abs_y - (int64_t)pitch;
    if (err_y < 0LL) {
        err_y = -err_y;
    }
    return (abs_x <= 2LL && err_y <= 2LL) || (abs_y <= 2LL && err_x <= 2LL);
}

static bool cells_are_adjacent_8(int32_t col_a, int32_t row_a, int32_t col_b, int32_t row_b) {
    int64_t delta_col = (int64_t)col_a - (int64_t)col_b;
    if (delta_col < 0LL) {
        delta_col = -delta_col;
    }
    int64_t delta_row = (int64_t)row_a - (int64_t)row_b;
    if (delta_row < 0LL) {
        delta_row = -delta_row;
    }
    return delta_col <= 1LL && delta_row <= 1LL && !(delta_col == 0LL && delta_row == 0LL);
}

static bool point_is_near_cell_corner(
    StitchPoint point,
    int32_t cell_x,
    int32_t cell_y,
    int32_t pitch
) {
    const int64_t rel_x = (int64_t)point.position_x - (int64_t)cell_x;
    const int64_t rel_y = (int64_t)point.position_y - (int64_t)cell_y;
    int64_t err_x0 = rel_x;
    if (err_x0 < 0LL) {
        err_x0 = -err_x0;
    }
    int64_t err_x1 = rel_x - (int64_t)pitch;
    if (err_x1 < 0LL) {
        err_x1 = -err_x1;
    }
    int64_t err_y0 = rel_y;
    if (err_y0 < 0LL) {
        err_y0 = -err_y0;
    }
    int64_t err_y1 = rel_y - (int64_t)pitch;
    if (err_y1 < 0LL) {
        err_y1 = -err_y1;
    }
    return (err_x0 <= 2LL || err_x1 <= 2LL) && (err_y0 <= 2LL || err_y1 <= 2LL);
}

static bool point_is_near_cell_center(
    StitchPoint point,
    int32_t cell_x,
    int32_t cell_y,
    int32_t pitch
) {
    int64_t err_x = ((int64_t)point.position_x - (int64_t)cell_x) * 2LL - (int64_t)pitch;
    if (err_x < 0LL) {
        err_x = -err_x;
    }
    int64_t err_y = ((int64_t)point.position_y - (int64_t)cell_y) * 2LL - (int64_t)pitch;
    if (err_y < 0LL) {
        err_y = -err_y;
    }
    return err_x <= 4LL && err_y <= 4LL;
}

static bool segment_is_cell_center_connector(
    StitchPoint first_point,
    StitchPoint second_point,
    int32_t cell_x,
    int32_t cell_y,
    int32_t pitch
) {
    if (!is_cross_center_connector(first_point, second_point, pitch)) {
        return false;
    }
    const bool first_to_center =
        point_is_near_cell_corner(first_point, cell_x, cell_y, pitch) &&
        point_is_near_cell_center(second_point, cell_x, cell_y, pitch);
    const bool center_to_second =
        point_is_near_cell_center(first_point, cell_x, cell_y, pitch) &&
        point_is_near_cell_corner(second_point, cell_x, cell_y, pitch);
    return first_to_center || center_to_second;
}

static bool segments_form_half_diag_v_turn(
    StitchPoint p0,
    StitchPoint p1,
    StitchPoint p2,
    int32_t half_pitch
) {
    const int64_t dx1 = (int64_t)p1.position_x - (int64_t)p0.position_x;
    const int64_t dy1 = (int64_t)p1.position_y - (int64_t)p0.position_y;
    const int64_t dx2 = (int64_t)p2.position_x - (int64_t)p1.position_x;
    const int64_t dy2 = (int64_t)p2.position_y - (int64_t)p1.position_y;
    int64_t ax1 = dx1;
    if (ax1 < 0LL) {
        ax1 = -ax1;
    }
    int64_t ay1 = dy1;
    if (ay1 < 0LL) {
        ay1 = -ay1;
    }
    int64_t ax2 = dx2;
    if (ax2 < 0LL) {
        ax2 = -ax2;
    }
    int64_t ay2 = dy2;
    if (ay2 < 0LL) {
        ay2 = -ay2;
    }
    int64_t e1x = ax1 - (int64_t)half_pitch;
    if (e1x < 0LL) {
        e1x = -e1x;
    }
    int64_t e1y = ay1 - (int64_t)half_pitch;
    if (e1y < 0LL) {
        e1y = -e1y;
    }
    int64_t e2x = ax2 - (int64_t)half_pitch;
    if (e2x < 0LL) {
        e2x = -e2x;
    }
    int64_t e2y = ay2 - (int64_t)half_pitch;
    if (e2y < 0LL) {
        e2y = -e2y;
    }
    if (e1x > 2LL || e1y > 2LL || e2x > 2LL || e2y > 2LL) {
        return false;
    }
    /* Exactly one axis flips sign for a 90-degree Center-V turn. */
    const bool flip_x = ((dx1 > 0LL) != (dx2 > 0LL));
    const bool flip_y = ((dy1 > 0LL) != (dy2 > 0LL));
    return flip_x != flip_y;
}

CrossGridInfo detect_cross_stitch_grid(const StitchDesign *design) {
    CrossGridInfo grid = {};
    grid.cross_pitch_units = DEFAULT_CROSS_PITCH_UNITS;
    grid.cross_passes = DEFAULT_CROSS_PASSES;
    grid.raw_detected_passes = DEFAULT_CROSS_PASSES;
    grid.top_diagonal = CROSS_TOP_BACKSLASH;
    grid.cross_style = DEFAULT_CROSS_STYLE;
    grid.route_mode = DEFAULT_CROSS_ROUTE_MODE;

    CrossCellStat *cell_table = nullptr;
    size_t pitch_histogram[MAX_CROSS_PITCH_UNITS + 1] = {};
    size_t paired_pitch_histogram[MAX_CROSS_PITCH_UNITS + 1] = {};
    bool use_paired_half_diagonals = false;

    size_t diagonal_count = 0U;
    size_t paired_diagonal_count = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        for (size_t local_index = 0U; local_index + 1U < chain.point_count; local_index += 1U) {
            const StitchPoint first_pt = design->points[chain.point_offset + local_index];
            const StitchPoint second_pt = design->points[chain.point_offset + local_index + 1U];
            int32_t pitch_value = 0;
            if (measure_diagonal_pitch(first_pt, second_pt, &pitch_value)) {
                int64_t abs_dx = (int64_t)second_pt.position_x - (int64_t)first_pt.position_x;
                if (abs_dx < 0LL) {
                    abs_dx = -abs_dx;
                }
                int64_t abs_dy = (int64_t)second_pt.position_y - (int64_t)first_pt.position_y;
                if (abs_dy < 0LL) {
                    abs_dy = -abs_dy;
                }
                pitch_histogram[abs_dx] += 1U;
                pitch_histogram[abs_dy] += 1U;
                diagonal_count += 1U;
            }
        }
        for (size_t local_index = 0U; local_index + 2U < chain.point_count; local_index += 1U) {
            const StitchPoint first_pt = design->points[chain.point_offset + local_index];
            const StitchPoint mid_pt = design->points[chain.point_offset + local_index + 1U];
            const StitchPoint end_pt = design->points[chain.point_offset + local_index + 2U];
            int32_t paired_pitch = 0;
            if (measure_paired_half_diagonal_pitch(first_pt, mid_pt, end_pt, &paired_pitch)) {
                int64_t abs_dx = (int64_t)end_pt.position_x - (int64_t)first_pt.position_x;
                if (abs_dx < 0LL) {
                    abs_dx = -abs_dx;
                }
                int64_t abs_dy = (int64_t)end_pt.position_y - (int64_t)first_pt.position_y;
                if (abs_dy < 0LL) {
                    abs_dy = -abs_dy;
                }
                paired_pitch_histogram[abs_dx] += 1U;
                paired_pitch_histogram[abs_dy] += 1U;
                paired_diagonal_count += 1U;
                local_index += 1U;
            }
        }
    }

    int32_t best_pitch = DEFAULT_CROSS_PITCH_UNITS;
    size_t best_pitch_votes = 0U;
    for (int32_t candidate = MIN_CROSS_PITCH_UNITS; candidate <= MAX_CROSS_PITCH_UNITS; candidate += 1) {
        if (pitch_histogram[candidate] > best_pitch_votes) {
            best_pitch_votes = pitch_histogram[candidate];
            best_pitch = candidate;
        }
    }
    size_t best_pitch_hits = (best_pitch_votes + 1U) / 2U;

    int32_t best_paired_pitch = DEFAULT_CROSS_PITCH_UNITS;
    size_t best_paired_votes = 0U;
    for (int32_t candidate = MIN_CROSS_PITCH_UNITS; candidate <= MAX_CROSS_PITCH_UNITS; candidate += 1) {
        if (paired_pitch_histogram[candidate] > best_paired_votes) {
            best_paired_votes = paired_pitch_histogram[candidate];
            best_paired_pitch = candidate;
        }
    }
    const size_t best_paired_hits = (best_paired_votes + 1U) / 2U;

    int32_t double_diff = best_paired_pitch - best_pitch * 2;
    if (double_diff < 0) {
        double_diff = -double_diff;
    }
    const bool paired_explains_split_halves =
        best_paired_hits >= 8U &&
        (best_pitch_hits < 8U || (double_diff <= 2 && best_paired_hits * 3U >= best_pitch_hits));
    if (paired_explains_split_halves) {
        best_pitch = best_paired_pitch;
        best_pitch_hits = best_paired_hits;
        diagonal_count = paired_diagonal_count;
        use_paired_half_diagonals = true;
    } else if (best_pitch * 2 <= MAX_CROSS_PITCH_UNITS) {
        /* Guard against >= 2.0 mm 1x/2x Embird Center-V half-diagonals outvoting full diagonals. */
        int32_t double_peak_pitch = best_pitch * 2;
        size_t double_peak_votes = 0U;
        size_t double_window_votes = 0U;
        int32_t double_lo = best_pitch * 2 - 1;
        int32_t double_hi = best_pitch * 2 + 1;
        if (double_hi > MAX_CROSS_PITCH_UNITS) {
            double_hi = MAX_CROSS_PITCH_UNITS;
        }
        for (int32_t cand = double_lo; cand <= double_hi; cand += 1) {
            double_window_votes += pitch_histogram[cand];
            if (pitch_histogram[cand] > double_peak_votes) {
                double_peak_votes = pitch_histogram[cand];
                double_peak_pitch = cand;
            }
        }
        if (double_window_votes >= 16U && double_window_votes * 3U >= best_pitch_votes) {
            size_t half_v_pairs = 0U;
            for (size_t c_idx = 0U; c_idx < design->chain_count; c_idx += 1U) {
                const StitchChain chain = design->chains[c_idx];
                const StitchPoint *pts = &design->points[chain.point_offset];
                for (size_t loc = 0U; loc + 2U < chain.point_count; loc += 1U) {
                    if (segments_form_half_diag_v_turn(pts[loc], pts[loc + 1U], pts[loc + 2U], best_pitch)) {
                        half_v_pairs += 1U;
                        loc += 1U;
                    }
                }
            }
            if (half_v_pairs * 4U >= best_pitch_hits) {
                best_pitch = double_peak_pitch;
                best_pitch_hits = (double_window_votes + 1U) / 2U;
            }
        }
    }

    grid.diagonal_stitch_count = diagonal_count;
    if (best_pitch_hits < 8U) {
        goto cleanup;
    }

    grid.cross_pitch_units = best_pitch;
    grid.detected_from_design = true;

    size_t origin_x_histogram[MAX_CROSS_PITCH_UNITS + 1] = {};
    size_t origin_y_histogram[MAX_CROSS_PITCH_UNITS + 1] = {};
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        for (size_t local_index = 0U; local_index + 1U < chain.point_count; local_index += 1U) {
            const StitchPoint start_point = design->points[chain.point_offset + local_index];
            StitchPoint end_point = design->points[chain.point_offset + local_index + 1U];
            int32_t pitch_value = 0;
            bool matched = false;
            if (!use_paired_half_diagonals) {
                matched = measure_diagonal_pitch(start_point, end_point, &pitch_value);
            } else if (local_index + 2U < chain.point_count) {
                end_point = design->points[chain.point_offset + local_index + 2U];
                matched = measure_paired_half_diagonal_pitch(
                    start_point,
                    design->points[chain.point_offset + local_index + 1U],
                    end_point,
                    &pitch_value
                );
                if (matched) {
                    local_index += 1U;
                }
            }
            if (!matched) {
                continue;
            }
            int32_t pitch_error = pitch_value - best_pitch;
            if (pitch_error < 0) {
                pitch_error = -pitch_error;
            }
            if (pitch_error > 2) {
                continue;
            }
            origin_x_histogram[positive_modulo_int32(start_point.position_x, best_pitch)] += 1U;
            origin_y_histogram[positive_modulo_int32(start_point.position_y, best_pitch)] += 1U;
            origin_x_histogram[positive_modulo_int32(end_point.position_x, best_pitch)] += 1U;
            origin_y_histogram[positive_modulo_int32(end_point.position_y, best_pitch)] += 1U;
        }
    }

    size_t best_origin_x_hits = 0U;
    size_t best_origin_y_hits = 0U;
    for (int32_t phase = 0; phase < best_pitch; phase += 1) {
        if (origin_x_histogram[phase] > best_origin_x_hits) {
            best_origin_x_hits = origin_x_histogram[phase];
            grid.grid_origin_x = phase;
        }
        if (origin_y_histogram[phase] > best_origin_y_hits) {
            best_origin_y_hits = origin_y_histogram[phase];
            grid.grid_origin_y = phase;
        }
    }

    size_t padded_hits = best_pitch_hits;
    if (ckd_add(&padded_hits, best_pitch_hits, (size_t)32U)) {
        padded_hits = 524288U;
    }
    const size_t table_capacity = compute_power_of_two_buckets(padded_hits, 1048576U);
    size_t table_bytes = 0U;
    if (!ckd_mul(&table_bytes, table_capacity, sizeof(CrossCellStat))) {
        cell_table = (CrossCellStat *)calloc(table_capacity, sizeof(CrossCellStat));
    }
    if (cell_table == nullptr) {
        goto cleanup;
    }

    const size_t table_mask = table_capacity - 1U;
    const size_t maximum_occupied_slots = table_capacity / 2U;
    size_t occupied_slots = 0U;
    size_t zigzag_transition_votes = 0U;
    size_t row_transition_votes = 0U;
    bool has_three_cell_zigzag_chain = false;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const StitchPoint *chain_pts = &design->points[chain.point_offset];
        size_t body_start = 0U;
        size_t body_end = chain.point_count;
        bool has_start_lock = false;
        bool has_end_lock = false;
        detect_chain_lock_bounds(
            chain_pts,
            chain.point_count,
            chain.start_was_cut,
            chain.end_was_cut,
            &body_start,
            &body_end,
            &has_start_lock,
            &has_end_lock
        );
        if (body_end <= body_start + 1U) {
            body_start = 0U;
            body_end = chain.point_count;
        }

        bool has_prev_diag = false;
        int32_t prev_diag_col = 0;
        int32_t prev_diag_row = 0;
        uint8_t prev_diag_slope = 0U;
        size_t edges_since_prev_diag = 0U;
        size_t consecutive_zigzag_steps = 0U;

        for (size_t local_index = body_start; local_index + 1U < body_end; local_index += 1U) {
            const StitchPoint start_point = chain_pts[local_index];
            StitchPoint end_point = chain_pts[local_index + 1U];
            int32_t pitch_value = 0;
            bool matched_diagonal = false;
            if (!use_paired_half_diagonals) {
                matched_diagonal = measure_diagonal_pitch(start_point, end_point, &pitch_value);
            } else if (local_index + 2U < body_end) {
                end_point = chain_pts[local_index + 2U];
                matched_diagonal = measure_paired_half_diagonal_pitch(
                    start_point,
                    chain_pts[local_index + 1U],
                    end_point,
                    &pitch_value
                );
                if (matched_diagonal) {
                    local_index += 1U;
                } else {
                    end_point = chain_pts[local_index + 1U];
                }
            }

            if (matched_diagonal) {
                int32_t pitch_error = pitch_value - best_pitch;
                if (pitch_error < 0) {
                    pitch_error = -pitch_error;
                }
                if (pitch_error <= 2) {
                    const int32_t mid_x =
                        (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
                    const int32_t mid_y =
                        (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
                    const int32_t cell_col = floor_divide_int32(mid_x - grid.grid_origin_x, best_pitch);
                    const int32_t cell_row = floor_divide_int32(mid_y - grid.grid_origin_y, best_pitch);
                    const uint8_t slope = diagonal_slope_code(start_point, end_point);

                    const bool same_cell_repeat =
                        has_prev_diag &&
                        cell_col == prev_diag_col &&
                        cell_row == prev_diag_row &&
                        slope == prev_diag_slope &&
                        edges_since_prev_diag == 0U;
                    if (!same_cell_repeat) {
                        if (has_prev_diag &&
                            cells_are_adjacent_8(prev_diag_col, prev_diag_row, cell_col, cell_row)) {
                            if (edges_since_prev_diag == 0U && slope != prev_diag_slope) {
                                zigzag_transition_votes += 1U;
                                consecutive_zigzag_steps += 1U;
                                if (consecutive_zigzag_steps >= 2U) {
                                    has_three_cell_zigzag_chain = true;
                                }
                            } else if (edges_since_prev_diag == 1U && slope == prev_diag_slope) {
                                row_transition_votes += 1U;
                                consecutive_zigzag_steps = 0U;
                            } else {
                                consecutive_zigzag_steps = 0U;
                            }
                        } else {
                            consecutive_zigzag_steps = 0U;
                        }
                    }
                    has_prev_diag = true;
                    prev_diag_col = cell_col;
                    prev_diag_row = cell_row;
                    prev_diag_slope = slope;
                    edges_since_prev_diag = 0U;

                    CrossCellStat *slot = find_or_insert_cross_cell_stat(
                        cell_table,
                        table_mask,
                        &occupied_slots,
                        maximum_occupied_slots,
                        chain.color_block_index,
                        cell_col,
                        cell_row
                    );
                    if (slot != nullptr) {
                        if (slope == 1U) {
                            if (slot->slash_count < UINT16_MAX) {
                                slot->slash_count += 1U;
                            }
                        } else if (slot->backslash_count < UINT16_MAX) {
                            slot->backslash_count += 1U;
                        }
                        if (slot->last_slope != 0U && slot->last_slope != slope &&
                            slot->slope_switches < 255U) {
                            slot->slope_switches += 1U;
                        }
                        slot->last_slope = slope;
                    }
                    continue;
                }
            }

            if (detect_grid_edge_segment(start_point, end_point, best_pitch)) {
                edges_since_prev_diag += 1U;
                consecutive_zigzag_steps = 0U;
            } else {
                has_prev_diag = false;
                edges_since_prev_diag = 0U;
                consecutive_zigzag_steps = 0U;
            }

            if (!use_paired_half_diagonals &&
                is_cross_center_connector(start_point, end_point, best_pitch)) {
                bool linked_to_cross = false;
                if (local_index > body_start) {
                    const StitchPoint prev_pt = chain_pts[local_index - 1U];
                    int32_t prev_p = 0;
                    if (is_cross_center_connector(prev_pt, start_point, best_pitch)) {
                        linked_to_cross = true;
                    } else if (measure_diagonal_pitch(prev_pt, start_point, &prev_p)) {
                        int32_t perr = prev_p - best_pitch;
                        if (perr < 0) {
                            perr = -perr;
                        }
                        if (perr <= 2) {
                            linked_to_cross = true;
                        }
                    }
                }
                if (!linked_to_cross && local_index + 2U < body_end) {
                    const StitchPoint next_pt = chain_pts[local_index + 2U];
                    int32_t next_p = 0;
                    if (is_cross_center_connector(end_point, next_pt, best_pitch)) {
                        linked_to_cross = true;
                    } else if (measure_diagonal_pitch(end_point, next_pt, &next_p)) {
                        int32_t nerr = next_p - best_pitch;
                        if (nerr < 0) {
                            nerr = -nerr;
                        }
                        if (nerr <= 2) {
                            linked_to_cross = true;
                        }
                    }
                }
                if (linked_to_cross) {
                    const int32_t mid_x =
                        (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
                    const int32_t mid_y =
                        (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
                    const int32_t cell_col = floor_divide_int32(mid_x - grid.grid_origin_x, best_pitch);
                    const int32_t cell_row = floor_divide_int32(mid_y - grid.grid_origin_y, best_pitch);
                    CrossCellStat *slot = find_or_insert_cross_cell_stat(
                        cell_table,
                        table_mask,
                        &occupied_slots,
                        maximum_occupied_slots,
                        chain.color_block_index,
                        cell_col,
                        cell_row
                    );
                    if (slot != nullptr) {
                        slot->has_center_connector = true;
                    }
                }
            }
        }
    }

    size_t pass_histogram[16] = {};
    size_t fallback_pass_histogram[16] = {};
    size_t complete_cells = 0U;
    size_t top_slash_votes = 0U;
    size_t top_backslash_votes = 0U;
    size_t layered_cells = 0U;
    size_t center_cells = 0U;

    for (size_t slot_index = 0U; slot_index < table_capacity; slot_index += 1U) {
        const CrossCellStat slot = cell_table[slot_index];
        if (!slot.is_occupied) {
            continue;
        }
        if (slot.slash_count > 0U && slot.backslash_count > 0U) {
            complete_cells += 1U;
            uint32_t cell_passes =
                ((uint32_t)slot.slash_count + (uint32_t)slot.backslash_count + 1U) / 2U;
            if (cell_passes > 15U) {
                cell_passes = 15U;
            }
            pass_histogram[cell_passes] += 1U;
            if (slot.last_slope == 1U) {
                top_slash_votes += 1U;
            } else if (slot.last_slope == 2U) {
                top_backslash_votes += 1U;
            }
            if (slot.slope_switches >= 2U) {
                layered_cells += 1U;
            } else if (slot.has_center_connector) {
                center_cells += 1U;
            }
        } else if (slot.slash_count > 0U || slot.backslash_count > 0U) {
            uint32_t single_passes = slot.slash_count;
            if (slot.backslash_count > single_passes) {
                single_passes = slot.backslash_count;
            }
            if (single_passes > 15U) {
                single_passes = 15U;
            }
            fallback_pass_histogram[single_passes] += 1U;
        }
    }

    const size_t *active_histogram = pass_histogram;
    if (complete_cells == 0U) {
        active_histogram = fallback_pass_histogram;
    }

    int32_t best_passes = 3;
    size_t best_pass_hits = 0U;
    for (int32_t pass_value = 1; pass_value <= 15; pass_value += 1) {
        if (active_histogram[pass_value] > best_pass_hits) {
            best_pass_hits = active_histogram[pass_value];
            best_passes = pass_value;
        }
    }
    grid.raw_detected_passes = best_passes;
    if (best_passes < MIN_CROSS_PASSES) {
        grid.cross_passes = MIN_CROSS_PASSES;
    } else if (best_passes > MAX_CROSS_PASSES) {
        grid.cross_passes = MAX_CROSS_PASSES;
    } else {
        grid.cross_passes = best_passes;
    }

    if (top_slash_votes > top_backslash_votes) {
        grid.top_diagonal = CROSS_TOP_SLASH;
    } else {
        grid.top_diagonal = CROSS_TOP_BACKSLASH;
    }

    if (complete_cells > 0U) {
        if (layered_cells * 2U >= complete_cells) {
            grid.cross_style = CROSS_STYLE_LAYERED;
        } else if (center_cells * 3U >= complete_cells) {
            grid.cross_style = CROSS_STYLE_CENTER;
        } else {
            grid.cross_style = CROSS_STYLE_EDGE;
        }
    }

    size_t minority_top_votes = top_slash_votes;
    if (top_backslash_votes < minority_top_votes) {
        minority_top_votes = top_backslash_votes;
    }
    const bool alternating_top_legs =
        complete_cells >= 2U &&
        minority_top_votes > 0U &&
        minority_top_votes * 3U >= complete_cells;
    if (zigzag_transition_votes > row_transition_votes &&
        zigzag_transition_votes >= 2U &&
        (has_three_cell_zigzag_chain || alternating_top_legs)) {
        grid.route_mode = CROSS_ROUTE_ZIGZAG;
    } else {
        grid.route_mode = CROSS_ROUTE_DANISH;
    }

cleanup:
    free(cell_table);
    return grid;
}

static bool point_is_strictly_inside_cell_box(
    int32_t point_x,
    int32_t point_y,
    int32_t cell_x,
    int32_t cell_y,
    int32_t pitch
) {
    return point_x > cell_x + 1 &&
           point_x < cell_x + pitch - 1 &&
           point_y > cell_y + 1 &&
           point_y < cell_y + pitch - 1;
}

static bool point_within_cell_margin(
    StitchPoint point,
    int32_t cell_x,
    int32_t cell_y,
    int32_t pitch,
    int32_t margin
) {
    return point.position_x >= cell_x - margin &&
           point.position_x <= cell_x + pitch + margin &&
           point.position_y >= cell_y - margin &&
           point.position_y <= cell_y + pitch + margin;
}

static int16_t clamp_relative_cell_coord(int32_t coord, int32_t pitch) {
    int32_t clamped = coord;
    if (clamped < 0) {
        clamped = 0;
    }
    if (clamped > pitch) {
        clamped = pitch;
    }
    return (int16_t)clamped;
}

static bool extract_cell_template_from_chain(
    const StitchDesign *design,
    size_t chain_index,
    int32_t cell_col,
    int32_t cell_row,
    int32_t pitch,
    int32_t origin_x,
    int32_t origin_y,
    SampledCellTemplate *template_out,
    bool *touches_chain_boundary_out
) {
    constexpr int64_t MIN_SAMPLE_STEP_SQ =
        (int64_t)MIN_SAFE_STITCH_UNITS * (int64_t)MIN_SAFE_STITCH_UNITS;

    *template_out = (SampledCellTemplate){};
    if (touches_chain_boundary_out != nullptr) {
        *touches_chain_boundary_out = false;
    }
    if (design == nullptr || chain_index >= design->chain_count || pitch < MIN_CROSS_PITCH_UNITS) {
        return false;
    }

    const StitchChain chain = design->chains[chain_index];
    if (chain.point_count < 3U) {
        return false;
    }
    const StitchPoint *pts = &design->points[chain.point_offset];
    size_t body_start = 0U;
    size_t body_end = chain.point_count;
    bool has_start_lock = false;
    bool has_end_lock = false;
    detect_chain_lock_bounds(
        pts,
        chain.point_count,
        chain.start_was_cut,
        chain.end_was_cut,
        &body_start,
        &body_end,
        &has_start_lock,
        &has_end_lock
    );
    if (body_end <= body_start + 2U) {
        return false;
    }

    const int32_t cell_x = origin_x + cell_col * pitch;
    const int32_t cell_y = origin_y + cell_row * pitch;
    const size_t body_segments = body_end - body_start - 1U;

    /* Classify body segments into strict-inside-cell (2), border-of-cell (1), or outside (0). */
    bool succeeded = false;
    uint8_t *seg_class = (uint8_t *)calloc(body_segments, sizeof(uint8_t));
    if (seg_class == nullptr) {
        return false;
    }

    size_t strict_count = 0U;
    for (size_t seg_idx = 0U; seg_idx < body_segments; seg_idx += 1U) {
        const StitchPoint p0 = pts[body_start + seg_idx];
        const StitchPoint p1 = pts[body_start + seg_idx + 1U];
        if (!point_within_cell_margin(p0, cell_x, cell_y, pitch, 2) ||
            !point_within_cell_margin(p1, cell_x, cell_y, pitch, 2)) {
            continue;
        }
        const int32_t mid_x = (int32_t)(((int64_t)p0.position_x + (int64_t)p1.position_x) / 2LL);
        const int32_t mid_y = (int32_t)(((int64_t)p0.position_y + (int64_t)p1.position_y) / 2LL);
        if (point_is_strictly_inside_cell_box(mid_x, mid_y, cell_x, cell_y, pitch)) {
            seg_class[seg_idx] = 2U;
            strict_count += 1U;
        } else {
            seg_class[seg_idx] = 1U;
        }
    }

    if (strict_count < 2U) {
        goto cleanup;
    }

    /* Promote short cell-border connectors (1..2 segments) sandwiched between strict segments of THIS cell. */
    size_t scan_idx = 0U;
    while (scan_idx < body_segments) {
        if (seg_class[scan_idx] != 1U) {
            scan_idx += 1U;
            continue;
        }
        const size_t run_start = scan_idx;
        while (scan_idx < body_segments && seg_class[scan_idx] == 1U) {
            scan_idx += 1U;
        }
        const size_t run_len = scan_idx - run_start;
        if (run_len <= 2U &&
            run_start > 0U && seg_class[run_start - 1U] == 2U &&
            scan_idx < body_segments && seg_class[scan_idx] == 2U) {
            for (size_t fill_idx = run_start; fill_idx < scan_idx; fill_idx += 1U) {
                seg_class[fill_idx] = 2U;
            }
        }
    }

    SampledCellTemplate sampled = {};
    sampled.cell_pitch_units = pitch;
    int32_t min_rel_x = INT32_MAX;
    int32_t max_rel_x = INT32_MIN;
    int32_t min_rel_y = INT32_MAX;
    int32_t max_rel_y = INT32_MIN;
    size_t valid_segment_count = 0U;
    bool touches_boundary = false;
    bool has_pos_diag = false;
    bool has_neg_diag = false;
    bool has_horiz = false;
    bool has_vert = false;

    scan_idx = 0U;
    while (scan_idx < body_segments) {
        if (seg_class[scan_idx] != 2U) {
            scan_idx += 1U;
            continue;
        }
        const size_t visit_start = scan_idx;
        while (scan_idx < body_segments && seg_class[scan_idx] == 2U) {
            scan_idx += 1U;
        }
        if (visit_start == 0U || scan_idx == body_segments) {
            touches_boundary = true;
        }
        if ((size_t)sampled.visit_count >= MAX_SAMPLED_VISITS) {
            goto cleanup;
        }

        const uint16_t point_offset = sampled.total_point_count;
        uint16_t visit_points = 0U;
        for (size_t pt_idx = visit_start; pt_idx <= scan_idx; pt_idx += 1U) {
            const StitchPoint world_pt = pts[body_start + pt_idx];
            const int16_t rel_x = clamp_relative_cell_coord(world_pt.position_x - cell_x, pitch);
            const int16_t rel_y = clamp_relative_cell_coord(world_pt.position_y - cell_y, pitch);

            if (visit_points > 0U) {
                const SampledRelPoint prev_rel = sampled.points[sampled.total_point_count - 1U];
                const int64_t dx = (int64_t)rel_x - (int64_t)prev_rel.rel_x;
                const int64_t dy = (int64_t)rel_y - (int64_t)prev_rel.rel_y;
                if (dx * dx + dy * dy < MIN_SAMPLE_STEP_SQ) {
                    continue;
                }
                int64_t abs_dx = dx;
                if (abs_dx < 0LL) {
                    abs_dx = -abs_dx;
                }
                int64_t abs_dy = dy;
                if (abs_dy < 0LL) {
                    abs_dy = -abs_dy;
                }
                if (abs_dx * 3LL >= abs_dy * 2LL && abs_dy * 3LL >= abs_dx * 2LL) {
                    if ((dx > 0LL && dy > 0LL) || (dx < 0LL && dy < 0LL)) {
                        has_pos_diag = true;
                    } else {
                        has_neg_diag = true;
                    }
                } else if (abs_dx > abs_dy * 2LL && abs_dx >= (int64_t)pitch / 2LL) {
                    has_horiz = true;
                } else if (abs_dy > abs_dx * 2LL && abs_dy >= (int64_t)pitch / 2LL) {
                    has_vert = true;
                }
            }
            if ((size_t)sampled.total_point_count >= MAX_SAMPLED_POINTS) {
                goto cleanup;
            }
            sampled.points[sampled.total_point_count] = (SampledRelPoint){
                .rel_x = rel_x,
                .rel_y = rel_y
            };
            sampled.total_point_count += 1U;
            visit_points += 1U;
            if ((int32_t)rel_x < min_rel_x) {
                min_rel_x = (int32_t)rel_x;
            }
            if ((int32_t)rel_x > max_rel_x) {
                max_rel_x = (int32_t)rel_x;
            }
            if ((int32_t)rel_y < min_rel_y) {
                min_rel_y = (int32_t)rel_y;
            }
            if ((int32_t)rel_y > max_rel_y) {
                max_rel_y = (int32_t)rel_y;
            }
        }

        if (visit_points >= 2U) {
            sampled.visits[sampled.visit_count] = (SampledCellVisit){
                .point_offset = point_offset,
                .point_count = visit_points
            };
            sampled.visit_count += 1U;
            valid_segment_count += (size_t)visit_points - 1U;
        } else {
            sampled.total_point_count = point_offset;
        }
    }

    const bool has_crossing_structure =
        (has_pos_diag && has_neg_diag) || (has_horiz && has_vert);
    if (sampled.visit_count == 0U ||
        valid_segment_count < 2U ||
        !has_crossing_structure ||
        max_rel_x - min_rel_x < pitch / 2 ||
        max_rel_y - min_rel_y < pitch / 2) {
        goto cleanup;
    }

    sampled.valid = true;
    *template_out = sampled;
    if (touches_chain_boundary_out != nullptr) {
        *touches_chain_boundary_out = touches_boundary;
    }
    succeeded = true;

cleanup:
    free(seg_class);
    return succeeded;
}

static bool extract_clean_sampled_template_near_cell(
    const StitchDesign *design,
    size_t chain_index,
    int32_t target_col,
    int32_t target_row,
    int32_t pitch,
    int32_t origin_x,
    int32_t origin_y,
    SampledCellTemplate *template_out
) {
    static const int32_t neighbor_offsets[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};

    SampledCellTemplate clicked_template = {};
    bool clicked_on_boundary = false;
    const bool clicked_valid = extract_cell_template_from_chain(
        design,
        chain_index,
        target_col,
        target_row,
        pitch,
        origin_x,
        origin_y,
        &clicked_template,
        &clicked_on_boundary
    );

    SampledCellTemplate best_interior = {};
    bool have_interior = false;
    SampledCellTemplate best_multi_visit = {};
    bool have_multi_visit = false;
    bool multi_visit_is_interior = false;

    for (size_t nbr_idx = 0U; nbr_idx < 4U; nbr_idx += 1U) {
        SampledCellTemplate candidate = {};
        bool cand_boundary = false;
        if (!extract_cell_template_from_chain(
                design,
                chain_index,
                target_col + neighbor_offsets[nbr_idx][0],
                target_row + neighbor_offsets[nbr_idx][1],
                pitch,
                origin_x,
                origin_y,
                &candidate,
                &cand_boundary
            )) {
            continue;
        }
        if (candidate.visit_count >= 2U) {
            if (!have_multi_visit || (!cand_boundary && !multi_visit_is_interior)) {
                best_multi_visit = candidate;
                have_multi_visit = true;
                multi_visit_is_interior = !cand_boundary;
            }
        }
        if (!cand_boundary) {
            if (!have_interior ||
                candidate.visit_count > best_interior.visit_count ||
                (clicked_valid &&
                 candidate.visit_count == clicked_template.visit_count &&
                 candidate.total_point_count == clicked_template.total_point_count)) {
                best_interior = candidate;
                have_interior = true;
            }
        }
    }

    if (clicked_valid) {
        /* If clicked cell sits at a turnaround end where 2 visits got bridged, prefer the clean multi-visit cell. */
        if (clicked_template.visit_count == 1U &&
            have_multi_visit &&
            best_multi_visit.total_point_count == clicked_template.total_point_count) {
            *template_out = best_multi_visit;
            return true;
        }
        /* If clicked cell sits at a chain start/end with edge effects, prefer an interior cell of equal or richer visits. */
        if (clicked_on_boundary &&
            have_interior &&
            best_interior.visit_count >= clicked_template.visit_count &&
            (best_interior.visit_count != clicked_template.visit_count ||
             best_interior.total_point_count != clicked_template.total_point_count)) {
            *template_out = best_interior;
            return true;
        }
        *template_out = clicked_template;
        return true;
    }

    if (have_interior) {
        *template_out = best_interior;
        return true;
    }
    if (have_multi_visit) {
        *template_out = best_multi_visit;
        return true;
    }
    return false;
}

static CrossRouteMode detect_chain_route_mode(
    const StitchDesign *design,
    size_t chain_index,
    int32_t pitch,
    int32_t origin_x,
    int32_t origin_y
) {
    if (design == nullptr || chain_index >= design->chain_count || pitch < MIN_CROSS_PITCH_UNITS) {
        return CROSS_ROUTE_DANISH;
    }
    const StitchChain chain = design->chains[chain_index];
    if (chain.point_count < 4U) {
        return CROSS_ROUTE_DANISH;
    }
    const StitchPoint *pts = &design->points[chain.point_offset];
    size_t body_start = 0U;
    size_t body_end = chain.point_count;
    bool has_start_lock = false;
    bool has_end_lock = false;
    detect_chain_lock_bounds(
        pts,
        chain.point_count,
        chain.start_was_cut,
        chain.end_was_cut,
        &body_start,
        &body_end,
        &has_start_lock,
        &has_end_lock
    );
    if (body_end <= body_start + 3U) {
        body_start = 0U;
        body_end = chain.point_count;
    }

    const size_t body_segs = body_end - body_start;
    const size_t table_cap = compute_power_of_two_buckets(body_segs / 2U + 16U, 65536U);
    const size_t table_mask = table_cap - 1U;
    const size_t max_occupied = table_cap / 2U;
    size_t occupied = 0U;
    CrossCellStat *cell_table = (CrossCellStat *)calloc(table_cap, sizeof(CrossCellStat));

    size_t zigzag_votes = 0U;
    size_t row_votes = 0U;
    bool has_prev = false;
    int32_t prev_col = 0;
    int32_t prev_row = 0;
    uint8_t prev_slope = 0U;
    size_t edges_since_prev = 0U;
    size_t consecutive_zigzag = 0U;
    bool has_three_cell_zigzag = false;

    for (size_t local_idx = body_start; local_idx + 1U < body_end; local_idx += 1U) {
        const StitchPoint p0 = pts[local_idx];
        StitchPoint p1 = pts[local_idx + 1U];
        int32_t seg_pitch = 0;
        bool is_diag = measure_diagonal_pitch(p0, p1, &seg_pitch);
        if (!is_diag && local_idx + 2U < body_end) {
            const StitchPoint p2 = pts[local_idx + 2U];
            if (measure_paired_half_diagonal_pitch(p0, p1, p2, &seg_pitch)) {
                p1 = p2;
                is_diag = true;
                local_idx += 1U;
            }
        }
        if (is_diag) {
            int32_t pitch_err = seg_pitch - pitch;
            if (pitch_err < 0) {
                pitch_err = -pitch_err;
            }
            if (pitch_err <= 2) {
                const int32_t mid_x = (int32_t)(((int64_t)p0.position_x + (int64_t)p1.position_x) / 2LL);
                const int32_t mid_y = (int32_t)(((int64_t)p0.position_y + (int64_t)p1.position_y) / 2LL);
                const int32_t col = floor_divide_int32(mid_x - origin_x, pitch);
                const int32_t row = floor_divide_int32(mid_y - origin_y, pitch);
                const uint8_t slope = diagonal_slope_code(p0, p1);
                const bool same_cell_repeat =
                    has_prev && col == prev_col && row == prev_row &&
                    slope == prev_slope && edges_since_prev == 0U;
                if (!same_cell_repeat) {
                    if (has_prev && cells_are_adjacent_8(prev_col, prev_row, col, row)) {
                        if (edges_since_prev == 0U && slope != prev_slope) {
                            zigzag_votes += 1U;
                            consecutive_zigzag += 1U;
                            if (consecutive_zigzag >= 2U) {
                                has_three_cell_zigzag = true;
                            }
                        } else if (edges_since_prev == 1U && slope == prev_slope) {
                            row_votes += 1U;
                            consecutive_zigzag = 0U;
                        } else {
                            consecutive_zigzag = 0U;
                        }
                    } else {
                        consecutive_zigzag = 0U;
                    }
                }
                if (cell_table != nullptr) {
                    CrossCellStat *slot = find_or_insert_cross_cell_stat(
                        cell_table,
                        table_mask,
                        &occupied,
                        max_occupied,
                        chain.color_block_index,
                        col,
                        row
                    );
                    if (slot != nullptr) {
                        if (slope == 1U && slot->slash_count < UINT16_MAX) {
                            slot->slash_count += 1U;
                        } else if (slope == 2U && slot->backslash_count < UINT16_MAX) {
                            slot->backslash_count += 1U;
                        }
                        slot->last_slope = slope;
                    }
                }
                has_prev = true;
                prev_col = col;
                prev_row = row;
                prev_slope = slope;
                edges_since_prev = 0U;
                continue;
            }
        }
        if (detect_grid_edge_segment(p0, p1, pitch)) {
            edges_since_prev += 1U;
            consecutive_zigzag = 0U;
        } else {
            has_prev = false;
            edges_since_prev = 0U;
            consecutive_zigzag = 0U;
        }
    }

    size_t complete_cells = 0U;
    size_t top_slash_votes = 0U;
    size_t top_backslash_votes = 0U;
    if (cell_table != nullptr) {
        for (size_t s = 0U; s < table_cap; s += 1U) {
            if (!cell_table[s].is_occupied ||
                cell_table[s].slash_count == 0U ||
                cell_table[s].backslash_count == 0U) {
                continue;
            }
            complete_cells += 1U;
            if (cell_table[s].last_slope == 1U) {
                top_slash_votes += 1U;
            } else if (cell_table[s].last_slope == 2U) {
                top_backslash_votes += 1U;
            }
        }
        free(cell_table);
    }

    size_t minority_top = top_slash_votes;
    if (top_backslash_votes < minority_top) {
        minority_top = top_backslash_votes;
    }
    const bool alternating_top_legs =
        complete_cells >= 2U &&
        minority_top > 0U &&
        minority_top * 3U >= complete_cells;

    if (zigzag_votes > row_votes &&
        zigzag_votes >= 2U &&
        (has_three_cell_zigzag || alternating_top_legs)) {
        return CROSS_ROUTE_ZIGZAG;
    }
    return CROSS_ROUTE_DANISH;
}

static bool pitch_is_half_of_chain_full_pitch(
    const size_t chain_pitch_hist[MAX_CROSS_PITCH_UNITS + 1],
    int32_t candidate_pitch
) {
    if (candidate_pitch * 2 > MAX_CROSS_PITCH_UNITS) {
        return false;
    }
    int32_t lo = candidate_pitch * 2 - 2;
    int32_t hi = candidate_pitch * 2 + 2;
    if (lo < MIN_CROSS_PITCH_UNITS) {
        lo = MIN_CROSS_PITCH_UNITS;
    }
    if (hi > MAX_CROSS_PITCH_UNITS) {
        hi = MAX_CROSS_PITCH_UNITS;
    }
    size_t double_votes = 0U;
    for (int32_t p = lo; p <= hi; p += 1) {
        double_votes += chain_pitch_hist[p];
    }
    return double_votes >= 4U;
}

bool detect_cross_profile_at_point(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    int32_t world_x,
    int32_t world_y,
    CrossGridInfo fallback_grid,
    CrossGridInfo *profile_out,
    size_t *block_index_out,
    bool *matched_cross_out
) {
    if (profile_out != nullptr) {
        *profile_out = fallback_grid;
        profile_out->use_sampled_template = false;
    }
    if (matched_cross_out != nullptr) {
        *matched_cross_out = false;
    }
    if (design == nullptr || design->chain_count == 0U || block_index_out == nullptr) {
        return false;
    }

    int32_t search_radius = fallback_grid.cross_pitch_units * 2;
    if (search_radius < 36) {
        search_radius = 36;
    }
    size_t picked_chain = 0U;
    if (!find_nearest_chain_at_point_indexed(
            design,
            index,
            world_x,
            world_y,
            search_radius,
            &picked_chain
        )) {
        return false;
    }

    const size_t picked_block = design->chains[picked_chain].color_block_index;
    if (picked_block >= design->block_count) {
        return false;
    }
    *block_index_out = picked_block;

    /* Collect diagonal pitch histogram of picked_chain so >= 2.0 mm half-diagonals are not mistaken for cell pitch. */
    size_t picked_chain_pitch_hist[MAX_CROSS_PITCH_UNITS + 1] = {};
    const StitchChain clicked_chain = design->chains[picked_chain];
    if (clicked_chain.point_count >= 2U) {
        const StitchPoint *c_pts = &design->points[clicked_chain.point_offset];
        for (size_t loc = 0U; loc + 1U < clicked_chain.point_count; loc += 1U) {
            int32_t cp = 0;
            if (measure_diagonal_pitch(c_pts[loc], c_pts[loc + 1U], &cp)) {
                picked_chain_pitch_hist[cp] += 1U;
            }
        }
    }

    /* Find the nearest cross diagonal in the picked color block to lock pitch and cell box. */
    const int64_t max_diag_dist_sq = (int64_t)search_radius * (int64_t)search_radius;
    int64_t best_dist_sq = max_diag_dist_sq + 1LL;
    int32_t local_pitch = 0;
    int32_t best_mid_x = 0;
    int32_t best_mid_y = 0;
    int32_t best_corner_min_x = 0;
    int32_t best_corner_min_y = 0;
    size_t best_diag_chain = picked_chain;
    bool found_diagonal = false;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index != picked_block || chain.point_count < 2U) {
            continue;
        }
        const StitchPoint *pts = &design->points[chain.point_offset];
        size_t b_start = 0U;
        size_t b_end = chain.point_count;
        bool has_s_lock = false;
        bool has_e_lock = false;
        detect_chain_lock_bounds(pts, chain.point_count, chain.start_was_cut, chain.end_was_cut,
                                 &b_start, &b_end, &has_s_lock, &has_e_lock);
        if (b_end <= b_start + 1U) {
            b_start = 0U;
            b_end = chain.point_count;
        }
        for (size_t local_index = b_start; local_index + 1U < b_end; local_index += 1U) {
            int32_t candidate_pitch = 0;
            if (!measure_diagonal_pitch(pts[local_index], pts[local_index + 1U], &candidate_pitch)) {
                continue;
            }
            if (chain_index == picked_chain &&
                pitch_is_half_of_chain_full_pitch(picked_chain_pitch_hist, candidate_pitch)) {
                continue;
            }
            const int32_t mid_x =
                (int32_t)(((int64_t)pts[local_index].position_x + (int64_t)pts[local_index + 1U].position_x) / 2LL);
            const int32_t mid_y =
                (int32_t)(((int64_t)pts[local_index].position_y + (int64_t)pts[local_index + 1U].position_y) / 2LL);
            const int64_t delta_x = (int64_t)mid_x - (int64_t)world_x;
            const int64_t delta_y = (int64_t)mid_y - (int64_t)world_y;
            const int64_t dist_sq = delta_x * delta_x + delta_y * delta_y;
            if (dist_sq < best_dist_sq) {
                best_dist_sq = dist_sq;
                local_pitch = candidate_pitch;
                best_mid_x = mid_x;
                best_mid_y = mid_y;
                best_corner_min_x = pts[local_index].position_x;
                if (pts[local_index + 1U].position_x < best_corner_min_x) {
                    best_corner_min_x = pts[local_index + 1U].position_x;
                }
                best_corner_min_y = pts[local_index].position_y;
                if (pts[local_index + 1U].position_y < best_corner_min_y) {
                    best_corner_min_y = pts[local_index + 1U].position_y;
                }
                best_diag_chain = chain_index;
                found_diagonal = true;
            }
        }
    }

    CrossGridInfo profile = fallback_grid;
    profile.sampled = (SampledCellTemplate){};
    profile.use_sampled_template = false;

    /* Check macro-cell template first for non-standard motifs (e.g. 4 mini-crosses, stars, Bulgarian crosses). */
    const int32_t macro_pitch = fallback_grid.cross_pitch_units;
    const bool check_macro_cell =
        macro_pitch >= MIN_CROSS_PITCH_UNITS &&
        macro_pitch <= MAX_CROSS_PITCH_UNITS &&
        (!found_diagonal || local_pitch * 2 <= macro_pitch + 2);
    if (check_macro_cell) {
        const int32_t macro_col = floor_divide_int32(world_x - fallback_grid.grid_origin_x, macro_pitch);
        const int32_t macro_row = floor_divide_int32(world_y - fallback_grid.grid_origin_y, macro_pitch);
        SampledCellTemplate macro_template = {};
        if (extract_clean_sampled_template_near_cell(
                design,
                picked_chain,
                macro_col,
                macro_row,
                macro_pitch,
                fallback_grid.grid_origin_x,
                fallback_grid.grid_origin_y,
                &macro_template
            )) {
            const bool is_rich_macro_motif = !found_diagonal || macro_template.total_point_count >= 10U;
            if (is_rich_macro_motif) {
                profile.cross_pitch_units = macro_pitch;
                profile.grid_origin_x = fallback_grid.grid_origin_x;
                profile.grid_origin_y = fallback_grid.grid_origin_y;
                profile.route_mode = detect_chain_route_mode(
                    design,
                    picked_chain,
                    macro_pitch,
                    fallback_grid.grid_origin_x,
                    fallback_grid.grid_origin_y
                );
                profile.sampled = macro_template;
                profile.use_sampled_template = true;
                profile.detected_from_design = true;
                if (profile_out != nullptr) {
                    *profile_out = profile;
                }
                if (matched_cross_out != nullptr) {
                    *matched_cross_out = true;
                }
                return true;
            }
        }
    }

    if (!found_diagonal || local_pitch < MIN_CROSS_PITCH_UNITS) {
        if (profile_out != nullptr) {
            *profile_out = profile;
        }
        return true;
    }

    /* Stabilize local_pitch against +/-1 unit JEF quantization jitter using the modal pitch of best_diag_chain. */
    const StitchChain diag_chain = design->chains[best_diag_chain];
    size_t local_pitch_votes[MAX_CROSS_PITCH_UNITS + 1] = {};
    int32_t lo_p = local_pitch - 2;
    int32_t hi_p = local_pitch + 2;
    if (lo_p < MIN_CROSS_PITCH_UNITS) {
        lo_p = MIN_CROSS_PITCH_UNITS;
    }
    if (hi_p > MAX_CROSS_PITCH_UNITS) {
        hi_p = MAX_CROSS_PITCH_UNITS;
    }
    if (diag_chain.point_count >= 2U) {
        const StitchPoint *d_pts = &design->points[diag_chain.point_offset];
        for (size_t loc = 0U; loc + 1U < diag_chain.point_count; loc += 1U) {
            int32_t sp = 0;
            if (measure_diagonal_pitch(d_pts[loc], d_pts[loc + 1U], &sp) && sp >= lo_p && sp <= hi_p) {
                local_pitch_votes[sp] += 1U;
            }
        }
    }
    int32_t modal_pitch = local_pitch;
    size_t modal_votes = 0U;
    for (int32_t p = lo_p; p <= hi_p; p += 1) {
        if (local_pitch_votes[p] > modal_votes) {
            modal_votes = local_pitch_votes[p];
            modal_pitch = p;
        }
    }
    if (modal_votes >= 4U) {
        local_pitch = modal_pitch;
    }
    if (fallback_grid.detected_from_design) {
        int32_t fb_diff = local_pitch - fallback_grid.cross_pitch_units;
        if (fb_diff < 0) {
            fb_diff = -fb_diff;
        }
        if (fb_diff <= 1) {
            local_pitch = fallback_grid.cross_pitch_units;
        }
    }

    profile.cross_pitch_units = local_pitch;
    profile.grid_origin_x = positive_modulo_int32(best_corner_min_x, local_pitch);
    profile.grid_origin_y = positive_modulo_int32(best_corner_min_y, local_pitch);
    if (fallback_grid.detected_from_design && local_pitch == fallback_grid.cross_pitch_units) {
        int32_t ox_diff = profile.grid_origin_x - fallback_grid.grid_origin_x;
        if (ox_diff < 0) {
            ox_diff = -ox_diff;
        }
        if (ox_diff > local_pitch / 2) {
            ox_diff = local_pitch - ox_diff;
        }
        int32_t oy_diff = profile.grid_origin_y - fallback_grid.grid_origin_y;
        if (oy_diff < 0) {
            oy_diff = -oy_diff;
        }
        if (oy_diff > local_pitch / 2) {
            oy_diff = local_pitch - oy_diff;
        }
        if (ox_diff <= 1) {
            profile.grid_origin_x = fallback_grid.grid_origin_x;
        }
        if (oy_diff <= 1) {
            profile.grid_origin_y = fallback_grid.grid_origin_y;
        }
    }
    profile.detected_from_design = true;

    const int32_t target_col = floor_divide_int32(best_mid_x - profile.grid_origin_x, local_pitch);
    const int32_t target_row = floor_divide_int32(best_mid_y - profile.grid_origin_y, local_pitch);
    const int32_t target_cell_x = profile.grid_origin_x + target_col * local_pitch;
    const int32_t target_cell_y = profile.grid_origin_y + target_row * local_pitch;

    uint32_t slash_count = 0U;
    uint32_t backslash_count = 0U;
    uint8_t last_slope = 0U;
    uint32_t slope_switches = 0U;
    bool has_center_connector = false;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index != picked_block || chain.point_count < 2U) {
            continue;
        }
        const StitchPoint *pts = &design->points[chain.point_offset];
        size_t b_start = 0U;
        size_t b_end = chain.point_count;
        bool has_s_lock = false;
        bool has_e_lock = false;
        detect_chain_lock_bounds(pts, chain.point_count, chain.start_was_cut, chain.end_was_cut,
                                 &b_start, &b_end, &has_s_lock, &has_e_lock);
        if (b_end <= b_start + 1U) {
            b_start = 0U;
            b_end = chain.point_count;
        }
        for (size_t local_index = b_start; local_index + 1U < b_end; local_index += 1U) {
            const StitchPoint start_point = pts[local_index];
            const StitchPoint end_point = pts[local_index + 1U];
            const int32_t mid_x =
                (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
            const int32_t mid_y =
                (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
            const int32_t seg_col = floor_divide_int32(mid_x - profile.grid_origin_x, local_pitch);
            const int32_t seg_row = floor_divide_int32(mid_y - profile.grid_origin_y, local_pitch);
            if (seg_col != target_col || seg_row != target_row) {
                continue;
            }

            int32_t seg_pitch = 0;
            if (measure_diagonal_pitch(start_point, end_point, &seg_pitch)) {
                int32_t pitch_error = seg_pitch - local_pitch;
                if (pitch_error < 0) {
                    pitch_error = -pitch_error;
                }
                if (pitch_error <= 2) {
                    const uint8_t slope = diagonal_slope_code(start_point, end_point);
                    if (slope == 1U) {
                        slash_count += 1U;
                    } else {
                        backslash_count += 1U;
                    }
                    if (last_slope != 0U && last_slope != slope) {
                        slope_switches += 1U;
                    }
                    last_slope = slope;
                    continue;
                }
            }
            if (segment_is_cell_center_connector(start_point, end_point, target_cell_x, target_cell_y, local_pitch)) {
                has_center_connector = true;
            }
        }
    }

    uint32_t detected_passes = 0U;
    if (slash_count > 0U && backslash_count > 0U) {
        detected_passes = (slash_count + backslash_count + 1U) / 2U;
    } else if (slash_count > backslash_count) {
        detected_passes = slash_count;
    } else {
        detected_passes = backslash_count;
    }
    if (detected_passes > 0U) {
        profile.raw_detected_passes = (int32_t)detected_passes;
        int32_t clamped_passes = (int32_t)detected_passes;
        if (clamped_passes < MIN_CROSS_PASSES) {
            clamped_passes = MIN_CROSS_PASSES;
        }
        if (clamped_passes > MAX_CROSS_PASSES) {
            clamped_passes = MAX_CROSS_PASSES;
        }
        profile.cross_passes = clamped_passes;
    }

    if (last_slope == 1U) {
        profile.top_diagonal = CROSS_TOP_SLASH;
    } else if (last_slope == 2U) {
        profile.top_diagonal = CROSS_TOP_BACKSLASH;
    }

    if (slope_switches >= 2U) {
        profile.cross_style = CROSS_STYLE_LAYERED;
    } else if (has_center_connector) {
        profile.cross_style = CROSS_STYLE_CENTER;
    } else {
        profile.cross_style = CROSS_STYLE_EDGE;
    }

    profile.route_mode = detect_chain_route_mode(
        design,
        best_diag_chain,
        local_pitch,
        profile.grid_origin_x,
        profile.grid_origin_y
    );

    SampledCellTemplate cell_template = {};
    if (extract_clean_sampled_template_near_cell(
            design,
            best_diag_chain,
            target_col,
            target_row,
            local_pitch,
            profile.grid_origin_x,
            profile.grid_origin_y,
            &cell_template
        )) {
        profile.sampled = cell_template;
        profile.use_sampled_template = true;
    }

    if (profile_out != nullptr) {
        *profile_out = profile;
    }
    if (matched_cross_out != nullptr) {
        *matched_cross_out = true;
    }
    return true;
}

static bool point_kept_by_edit(
    EditOperationKind operation,
    int32_t point_x,
    int32_t point_y,
    CutRectangle rectangle,
    int32_t split_coordinate,
    bool keep_second_half
) {
    if (operation == EDIT_CROP_KEEP) {
        return point_is_strictly_inside_rectangle(point_x, point_y, rectangle);
    }
    if (operation == EDIT_CUT_OUT) {
        return !point_is_strictly_inside_rectangle(point_x, point_y, rectangle);
    }
    if (operation == EDIT_SPLIT_VERTICAL) {
        if (keep_second_half) {
            return point_x >= split_coordinate;
        }
        return point_x < split_coordinate;
    }
    if (keep_second_half) {
        return point_y >= split_coordinate;
    }
    return point_y < split_coordinate;
}

/* Pure integer squared-length check equivalent to 0.80 <= len / (pitch * sqrt(2)) <= 1.20. */
bool is_cross_diagonal_for_pitch(
    StitchPoint start_point,
    StitchPoint end_point,
    int32_t pitch_units
) {
    if (pitch_units < MIN_CROSS_PITCH_UNITS) {
        pitch_units = DEFAULT_CROSS_PITCH_UNITS;
    }
    if (pitch_units > MAX_CROSS_PITCH_UNITS) {
        pitch_units = MAX_CROSS_PITCH_UNITS;
    }

    int64_t delta_x = (int64_t)end_point.position_x - (int64_t)start_point.position_x;
    if (delta_x < 0LL) {
        delta_x = -delta_x;
    }
    int64_t delta_y = (int64_t)end_point.position_y - (int64_t)start_point.position_y;
    if (delta_y < 0LL) {
        delta_y = -delta_y;
    }
    int64_t axis_difference = delta_x - delta_y;
    if (axis_difference < 0LL) {
        axis_difference = -axis_difference;
    }
    const int64_t max_axis_span = (int64_t)pitch_units * 2LL;
    if (axis_difference > 3LL || delta_x > max_axis_span || delta_y > max_axis_span) {
        return false;
    }

    const int64_t length_squared = delta_x * delta_x + delta_y * delta_y;
    const int64_t expected_squared = 2LL * (int64_t)pitch_units * (int64_t)pitch_units;
    return length_squared * 100LL >= expected_squared * 64LL &&
           length_squared * 100LL <= expected_squared * 144LL;
}

bool is_cross_center_connector(
    StitchPoint start_point,
    StitchPoint end_point,
    int32_t pitch_units
) {
    if (pitch_units < MIN_CROSS_PITCH_UNITS) {
        pitch_units = DEFAULT_CROSS_PITCH_UNITS;
    }
    if (pitch_units > MAX_CROSS_PITCH_UNITS) {
        pitch_units = MAX_CROSS_PITCH_UNITS;
    }

    int64_t delta_x = (int64_t)end_point.position_x - (int64_t)start_point.position_x;
    if (delta_x < 0LL) {
        delta_x = -delta_x;
    }
    int64_t delta_y = (int64_t)end_point.position_y - (int64_t)start_point.position_y;
    if (delta_y < 0LL) {
        delta_y = -delta_y;
    }
    if (delta_x < 4LL || delta_y < 4LL) {
        return false;
    }
    int64_t axis_diff = delta_x - delta_y;
    if (axis_diff < 0LL) {
        axis_diff = -axis_diff;
    }
    if (axis_diff > 2LL) {
        return false;
    }

    int64_t error_x = delta_x * 2LL - (int64_t)pitch_units;
    if (error_x < 0LL) {
        error_x = -error_x;
    }
    int64_t error_y = delta_y * 2LL - (int64_t)pitch_units;
    if (error_y < 0LL) {
        error_y = -error_y;
    }
    int64_t max_error = 3LL;
    if (pitch_units >= 17) {
        max_error = 4LL;
    }
    return error_x <= max_error && error_y <= max_error;
}

static bool run_is_cut_artifact(
    const StitchPoint *chain_points,
    size_t run_start_segment,
    size_t run_segment_count,
    int32_t pitch_units
) {
    if (run_segment_count == 1U) {
        return !is_cross_diagonal_for_pitch(
            chain_points[run_start_segment],
            chain_points[run_start_segment + 1U],
            pitch_units
        );
    }
    if (run_segment_count <= 6U) {
        for (size_t offset = 0U; offset < run_segment_count; offset += 1U) {
            const StitchPoint first = chain_points[run_start_segment + offset];
            const StitchPoint second = chain_points[run_start_segment + offset + 1U];
            int64_t delta_x = (int64_t)second.position_x - (int64_t)first.position_x;
            if (delta_x < 0LL) {
                delta_x = -delta_x;
            }
            int64_t delta_y = (int64_t)second.position_y - (int64_t)first.position_y;
            if (delta_y < 0LL) {
                delta_y = -delta_y;
            }
            if (delta_x > 5LL || delta_y > 5LL) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static size_t lookup_cross_cluster(
    uint8_t color_index,
    int32_t target_x,
    int32_t target_y,
    size_t bucket_mask,
    const int32_t *bucket_heads,
    const CrossClusterNode *nodes,
    const CrossCluster *clusters,
    size_t cluster_capacity
) {
    constexpr int32_t CLUSTER_TOLERANCE_UNITS = 3;
    const int32_t base_cell_x = floor_divide_int32(target_x, CLUSTER_TOLERANCE_UNITS);
    const int32_t base_cell_y = floor_divide_int32(target_y, CLUSTER_TOLERANCE_UNITS);

    for (int32_t neighbor_offset = 0; neighbor_offset < 9; neighbor_offset += 1) {
        const int32_t offset_x = (neighbor_offset % 3) - 1;
        const int32_t offset_y = (neighbor_offset / 3) - 1;
        const size_t bucket_index =
            (size_t)hash_color_and_cell(color_index, base_cell_x + offset_x, base_cell_y + offset_y) &
            bucket_mask;

        int32_t node_index = bucket_heads[bucket_index];
        while (node_index >= 0 && (size_t)node_index < cluster_capacity) {
            const CrossClusterNode node = nodes[node_index];
            node_index = node.next_node_index;
            if (node.cluster_index >= cluster_capacity) {
                continue;
            }
            const CrossCluster cluster = clusters[node.cluster_index];
            if (cluster.color_index != color_index) {
                continue;
            }
            int32_t diff_x = target_x - cluster.canonical_center_x;
            if (diff_x < 0) {
                diff_x = -diff_x;
            }
            int32_t diff_y = target_y - cluster.canonical_center_y;
            if (diff_y < 0) {
                diff_y = -diff_y;
            }
            if (diff_x <= CLUSTER_TOLERANCE_UNITS && diff_y <= CLUSTER_TOLERANCE_UNITS) {
                return node.cluster_index;
            }
        }
    }
    return SIZE_MAX;
}

static bool evaluate_segment_keep_with_clusters(
    StitchPoint start_point,
    StitchPoint end_point,
    uint8_t color_index,
    int32_t pitch,
    EditOperationKind operation,
    CutRectangle rectangle,
    int32_t split_coordinate,
    bool keep_second_half,
    size_t cluster_count,
    size_t cluster_capacity,
    size_t bucket_mask,
    const int32_t *bucket_heads,
    const CrossClusterNode *cluster_nodes,
    const CrossCluster *clusters
) {
    const int32_t midpoint_x =
        (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
    const int32_t midpoint_y =
        (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);

    if (cluster_count > 0U && is_cross_diagonal_for_pitch(start_point, end_point, pitch)) {
        const size_t cluster_index = lookup_cross_cluster(
            color_index,
            midpoint_x,
            midpoint_y,
            bucket_mask,
            bucket_heads,
            cluster_nodes,
            clusters,
            cluster_capacity
        );
        if (cluster_index != SIZE_MAX) {
            return clusters[cluster_index].keep_cluster;
        }
    }

    if (cluster_count > 0U && is_cross_center_connector(start_point, end_point, pitch)) {
        size_t cluster_index = lookup_cross_cluster(
            color_index,
            start_point.position_x,
            start_point.position_y,
            bucket_mask,
            bucket_heads,
            cluster_nodes,
            clusters,
            cluster_capacity
        );
        if (cluster_index == SIZE_MAX) {
            cluster_index = lookup_cross_cluster(
                color_index,
                end_point.position_x,
                end_point.position_y,
                bucket_mask,
                bucket_heads,
                cluster_nodes,
                clusters,
                cluster_capacity
            );
        }
        if (cluster_index != SIZE_MAX) {
            return clusters[cluster_index].keep_cluster;
        }
    }

    return point_kept_by_edit(
        operation,
        midpoint_x,
        midpoint_y,
        rectangle,
        split_coordinate,
        keep_second_half
    );
}

static void insert_chain_diagonals_into_clusters(
    const StitchPoint *chain_points,
    size_t point_count,
    uint8_t color_index,
    int32_t pitch,
    size_t bucket_mask,
    int32_t *bucket_heads,
    CrossClusterNode *cluster_nodes,
    CrossCluster *clusters,
    size_t cluster_capacity,
    size_t *cluster_count
) {
    constexpr int32_t CLUSTER_TOLERANCE_UNITS = 3;
    for (size_t local_index = 0U; local_index + 1U < point_count; local_index += 1U) {
        const StitchPoint start_point = chain_points[local_index];
        const StitchPoint end_point = chain_points[local_index + 1U];
        if (!is_cross_diagonal_for_pitch(start_point, end_point, pitch)) {
            continue;
        }
        const int32_t midpoint_x =
            (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
        const int32_t midpoint_y =
            (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);

        const size_t existing_index = lookup_cross_cluster(
            color_index,
            midpoint_x,
            midpoint_y,
            bucket_mask,
            bucket_heads,
            cluster_nodes,
            clusters,
            cluster_capacity
        );
        if (existing_index != SIZE_MAX) {
            clusters[existing_index].sum_center_x += (int64_t)midpoint_x;
            clusters[existing_index].sum_center_y += (int64_t)midpoint_y;
            clusters[existing_index].diagonal_count += 1U;
            clusters[existing_index].canonical_center_x =
                (int32_t)(clusters[existing_index].sum_center_x /
                          (int64_t)clusters[existing_index].diagonal_count);
            clusters[existing_index].canonical_center_y =
                (int32_t)(clusters[existing_index].sum_center_y /
                          (int64_t)clusters[existing_index].diagonal_count);
            continue;
        }

        const size_t new_cluster_index = *cluster_count;
        if (new_cluster_index >= cluster_capacity) {
            return;
        }
        clusters[new_cluster_index] = (CrossCluster){
            .color_index = color_index,
            .sum_center_x = (int64_t)midpoint_x,
            .sum_center_y = (int64_t)midpoint_y,
            .canonical_center_x = midpoint_x,
            .canonical_center_y = midpoint_y,
            .diagonal_count = 1U,
            .keep_cluster = false
        };
        const int32_t cell_x = floor_divide_int32(midpoint_x, CLUSTER_TOLERANCE_UNITS);
        const int32_t cell_y = floor_divide_int32(midpoint_y, CLUSTER_TOLERANCE_UNITS);
        const size_t bucket_index =
            (size_t)hash_color_and_cell(color_index, cell_x, cell_y) & bucket_mask;
        cluster_nodes[new_cluster_index].cluster_index = new_cluster_index;
        cluster_nodes[new_cluster_index].next_node_index = bucket_heads[bucket_index];
        bucket_heads[bucket_index] = (int32_t)new_cluster_index;
        *cluster_count += 1U;
    }
}

void cross_cluster_cache_init(CrossClusterCache *cache) {
    *cache = (CrossClusterCache){};
}

void cross_cluster_cache_free(CrossClusterCache *cache) {
    free(cache->cluster_center_x);
    free(cache->cluster_center_y);
    free(cache->cluster_keep_flags);
    free(cache->segment_cluster_id);
    *cache = (CrossClusterCache){};
}

void cross_cluster_cache_invalidate(CrossClusterCache *cache) {
    cache->valid = false;
}

bool cross_cluster_cache_build(
    CrossClusterCache *cache,
    const StitchDesign *design,
    int32_t pitch_units,
    ScratchArena *scratch
) {
    bool succeeded = false;
    ScratchArena local_scratch = {};
    ScratchArena *active_scratch = scratch;
    if (active_scratch == nullptr) {
        scratch_arena_init(&local_scratch);
        active_scratch = &local_scratch;
    }

    cross_cluster_cache_free(cache);

    int32_t pitch = pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    cache->pitch_units = pitch;
    cache->built_revision = design->geometry_revision;

    size_t total_segments = 0U;
    size_t diagonal_count = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t chain_segments = chain.point_count - 1U;
        total_segments += chain_segments;
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled) {
            continue;
        }
        const StitchPoint *chain_points = &design->points[chain.point_offset];
        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            if (is_cross_diagonal_for_pitch(chain_points[local_index], chain_points[local_index + 1U], pitch)) {
                diagonal_count += 1U;
            }
        }
    }

    cache->total_segments = total_segments;
    if (total_segments == 0U) {
        cache->valid = true;
        succeeded = true;
        goto cleanup;
    }

    size_t seg_id_bytes = 0U;
    if (ckd_mul(&seg_id_bytes, total_segments, sizeof(int32_t))) {
        goto cleanup;
    }
    cache->segment_cluster_id = (int32_t *)malloc(seg_id_bytes);
    if (cache->segment_cluster_id == nullptr) {
        goto cleanup;
    }
    for (size_t segment_index = 0U; segment_index < total_segments; segment_index += 1U) {
        cache->segment_cluster_id[segment_index] = -1;
    }

    if (diagonal_count == 0U) {
        cache->valid = true;
        succeeded = true;
        goto cleanup;
    }

    const size_t bucket_count = compute_power_of_two_buckets(diagonal_count, 1048576U);
    const size_t bucket_mask = bucket_count - 1U;
    size_t scratch_bytes = 0U;
    if (!scratch_arena_add_slice_bytes(&scratch_bytes, diagonal_count, sizeof(CrossCluster)) ||
        !scratch_arena_add_slice_bytes(&scratch_bytes, diagonal_count, sizeof(CrossClusterNode)) ||
        !scratch_arena_add_slice_bytes(&scratch_bytes, bucket_count, sizeof(int32_t)) ||
        !scratch_arena_prepare(active_scratch, scratch_bytes)) {
        goto cleanup;
    }

    CrossCluster *clusters =
        (CrossCluster *)scratch_arena_push(active_scratch, diagonal_count, sizeof(CrossCluster));
    CrossClusterNode *cluster_nodes =
        (CrossClusterNode *)scratch_arena_push(active_scratch, diagonal_count, sizeof(CrossClusterNode));
    int32_t *bucket_heads =
        (int32_t *)scratch_arena_push(active_scratch, bucket_count, sizeof(int32_t));
    if (clusters == nullptr || cluster_nodes == nullptr || bucket_heads == nullptr) {
        goto cleanup;
    }
    memset(clusters, 0, diagonal_count * sizeof(CrossCluster));
    memset(cluster_nodes, 0, diagonal_count * sizeof(CrossClusterNode));
    for (size_t bucket_index = 0U; bucket_index < bucket_count; bucket_index += 1U) {
        bucket_heads[bucket_index] = -1;
    }

    size_t cluster_count = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled ||
            chain.point_count < 2U) {
            continue;
        }
        insert_chain_diagonals_into_clusters(
            &design->points[chain.point_offset],
            chain.point_count,
            design->blocks[chain.color_block_index].janome_color_index,
            pitch,
            bucket_mask,
            bucket_heads,
            cluster_nodes,
            clusters,
            diagonal_count,
            &cluster_count
        );
    }

    if (cluster_count > 0U) {
        size_t coord_bytes = 0U;
        if (ckd_mul(&coord_bytes, cluster_count, sizeof(int32_t))) {
            goto cleanup;
        }
        cache->cluster_center_x = (int32_t *)malloc(coord_bytes);
        cache->cluster_center_y = (int32_t *)malloc(coord_bytes);
        cache->cluster_keep_flags = (uint8_t *)calloc(cluster_count, sizeof(uint8_t));
        if (cache->cluster_center_x == nullptr ||
            cache->cluster_center_y == nullptr ||
            cache->cluster_keep_flags == nullptr) {
            goto cleanup;
        }
        for (size_t cluster_index = 0U; cluster_index < cluster_count; cluster_index += 1U) {
            cache->cluster_center_x[cluster_index] = clusters[cluster_index].canonical_center_x;
            cache->cluster_center_y[cluster_index] = clusters[cluster_index].canonical_center_y;
        }
        cache->cluster_count = cluster_count;

        size_t flat_segment = 0U;
        for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
            const StitchChain chain = design->chains[chain_index];
            if (chain.point_count < 2U) {
                continue;
            }
            const size_t chain_segments = chain.point_count - 1U;
            if (chain.color_block_index >= design->block_count ||
                !design->blocks[chain.color_block_index].enabled) {
                flat_segment += chain_segments;
                continue;
            }
            const uint8_t color_index = design->blocks[chain.color_block_index].janome_color_index;
            const StitchPoint *chain_points = &design->points[chain.point_offset];

            for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
                const StitchPoint start_point = chain_points[local_index];
                const StitchPoint end_point = chain_points[local_index + 1U];
                size_t found_cluster = SIZE_MAX;

                if (is_cross_diagonal_for_pitch(start_point, end_point, pitch)) {
                    const int32_t mid_x =
                        (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
                    const int32_t mid_y =
                        (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
                    found_cluster = lookup_cross_cluster(
                        color_index,
                        mid_x,
                        mid_y,
                        bucket_mask,
                        bucket_heads,
                        cluster_nodes,
                        clusters,
                        diagonal_count
                    );
                } else if (is_cross_center_connector(start_point, end_point, pitch)) {
                    found_cluster = lookup_cross_cluster(
                        color_index,
                        start_point.position_x,
                        start_point.position_y,
                        bucket_mask,
                        bucket_heads,
                        cluster_nodes,
                        clusters,
                        diagonal_count
                    );
                    if (found_cluster == SIZE_MAX) {
                        found_cluster = lookup_cross_cluster(
                            color_index,
                            end_point.position_x,
                            end_point.position_y,
                            bucket_mask,
                            bucket_heads,
                            cluster_nodes,
                            clusters,
                            diagonal_count
                        );
                    }
                }
                if (found_cluster != SIZE_MAX && flat_segment + local_index < total_segments) {
                    cache->segment_cluster_id[flat_segment + local_index] = (int32_t)found_cluster;
                }
            }
            flat_segment += chain_segments;
        }
    }

    cache->valid = true;
    succeeded = true;

cleanup:
    if (!succeeded) {
        cross_cluster_cache_free(cache);
    }
    scratch_arena_free(&local_scratch);
    return succeeded;
}

/* Zero-alloc drag preview using cached cross clusters (exact match to build_edit_segment_mask). */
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
) {
    if (mask_length == 0U || keep_mask == nullptr) {
        return true;
    }
    if (cache == nullptr) {
        return build_edit_segment_mask(
            design,
            grid,
            operation,
            rectangle,
            split_coordinate,
            keep_second_half,
            keep_mask,
            mask_length
        );
    }

    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    if (!cache->valid || cache->built_revision != design->geometry_revision || cache->pitch_units != pitch) {
        if (!cross_cluster_cache_build(cache, design, pitch, scratch)) {
            return false;
        }
    }

    if (rectangle.minimum_x > rectangle.maximum_x) {
        const int32_t swap_x = rectangle.minimum_x;
        rectangle.minimum_x = rectangle.maximum_x;
        rectangle.maximum_x = swap_x;
    }
    if (rectangle.minimum_y > rectangle.maximum_y) {
        const int32_t swap_y = rectangle.minimum_y;
        rectangle.minimum_y = rectangle.maximum_y;
        rectangle.maximum_y = swap_y;
    }

    const int32_t *cluster_x = cache->cluster_center_x;
    const int32_t *cluster_y = cache->cluster_center_y;
    uint8_t *cluster_keep = cache->cluster_keep_flags;
    const size_t cluster_count = cache->cluster_count;

    for (size_t cluster_index = 0U; cluster_index < cluster_count; cluster_index += 1U) {
        cluster_keep[cluster_index] = (uint8_t)point_kept_by_edit(
            operation,
            cluster_x[cluster_index],
            cluster_y[cluster_index],
            rectangle,
            split_coordinate,
            keep_second_half
        );
    }

    const int32_t *segment_clusters = cache->segment_cluster_id;
    const size_t cached_total = cache->total_segments;
    size_t flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        if (flat_segment_index >= mask_length) {
            break;
        }
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t chain_segments = chain.point_count - 1U;
        size_t writable_segments = chain_segments;
        if (flat_segment_index + writable_segments > mask_length) {
            writable_segments = mask_length - flat_segment_index;
        }
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled) {
            memset(keep_mask + flat_segment_index, 0, writable_segments);
            flat_segment_index += chain_segments;
            continue;
        }

        const StitchPoint *chain_points = &design->points[chain.point_offset];
        uint8_t *chain_mask = keep_mask + flat_segment_index;
        bool any_dropped = false;
        bool any_kept = false;

        for (size_t local_index = 0U; local_index < writable_segments; local_index += 1U) {
            const size_t current_flat = flat_segment_index + local_index;
            uint8_t keep_flag = 0U;
            if (current_flat < cached_total &&
                segment_clusters != nullptr &&
                segment_clusters[current_flat] >= 0) {
                const size_t cluster_index = (size_t)segment_clusters[current_flat];
                if (cluster_index < cluster_count) {
                    keep_flag = cluster_keep[cluster_index];
                }
            } else {
                const StitchPoint start_point = chain_points[local_index];
                const StitchPoint end_point = chain_points[local_index + 1U];
                const int32_t mid_x =
                    (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
                const int32_t mid_y =
                    (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
                keep_flag = (uint8_t)point_kept_by_edit(
                    operation,
                    mid_x,
                    mid_y,
                    rectangle,
                    split_coordinate,
                    keep_second_half
                );
            }
            chain_mask[local_index] = keep_flag;
            if (keep_flag != 0U) {
                any_kept = true;
            } else {
                any_dropped = true;
            }
        }

        /* Only scan for cut artifacts on chains actually split by the edit boundary. */
        if (any_kept && any_dropped) {
            size_t local_segment = 0U;
            while (local_segment < writable_segments) {
                while (local_segment < writable_segments && chain_mask[local_segment] == 0U) {
                    local_segment += 1U;
                }
                if (local_segment >= writable_segments) {
                    break;
                }
                const size_t run_start = local_segment;
                while (local_segment < writable_segments && chain_mask[local_segment] != 0U) {
                    local_segment += 1U;
                }
                const size_t run_length = local_segment - run_start;
                const bool run_was_cut = (run_start > 0U || local_segment < chain_segments);
                if (run_length > 0U && run_was_cut &&
                    run_is_cut_artifact(chain_points, run_start, run_length, pitch)) {
                    memset(chain_mask + run_start, 0, run_length);
                }
            }
        }

        flat_segment_index += chain_segments;
    }

    if (flat_segment_index < mask_length) {
        memset(keep_mask + flat_segment_index, 0, mask_length - flat_segment_index);
    }

    return true;
}

/* Unified keep-mask builder used identically by both live preview and edit commit. */
bool build_edit_segment_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    EditOperationKind operation,
    CutRectangle rectangle,
    int32_t split_coordinate,
    bool keep_second_half,
    uint8_t *keep_mask,
    size_t mask_length
) {
    bool succeeded = false;
    CrossCluster *clusters = nullptr;
    CrossClusterNode *cluster_nodes = nullptr;
    int32_t *bucket_heads = nullptr;

    if (mask_length == 0U || keep_mask == nullptr) {
        return true;
    }
    memset(keep_mask, 0, mask_length);

    if (rectangle.minimum_x > rectangle.maximum_x) {
        const int32_t swap_x = rectangle.minimum_x;
        rectangle.minimum_x = rectangle.maximum_x;
        rectangle.maximum_x = swap_x;
    }
    if (rectangle.minimum_y > rectangle.maximum_y) {
        const int32_t swap_y = rectangle.minimum_y;
        rectangle.minimum_y = rectangle.maximum_y;
        rectangle.maximum_y = swap_y;
    }

    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }

    size_t diagonal_count = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled ||
            chain.point_count < 2U) {
            continue;
        }
        const StitchPoint *chain_points = &design->points[chain.point_offset];
        for (size_t local_index = 0U; local_index + 1U < chain.point_count; local_index += 1U) {
            if (is_cross_diagonal_for_pitch(chain_points[local_index], chain_points[local_index + 1U], pitch)) {
                diagonal_count += 1U;
            }
        }
    }

    size_t cluster_count = 0U;
    size_t bucket_mask = 0U;

    if (diagonal_count > 0U) {
        const size_t bucket_count = compute_power_of_two_buckets(diagonal_count, 1048576U);
        bucket_mask = bucket_count - 1U;

        size_t cluster_bytes = 0U;
        size_t node_bytes = 0U;
        size_t bucket_bytes = 0U;
        if (ckd_mul(&cluster_bytes, diagonal_count, sizeof(CrossCluster)) ||
            ckd_mul(&node_bytes, diagonal_count, sizeof(CrossClusterNode)) ||
            ckd_mul(&bucket_bytes, bucket_count, sizeof(int32_t))) {
            goto cleanup;
        }

        clusters = (CrossCluster *)calloc(diagonal_count, sizeof(CrossCluster));
        cluster_nodes = (CrossClusterNode *)calloc(diagonal_count, sizeof(CrossClusterNode));
        bucket_heads = (int32_t *)malloc(bucket_bytes);
        if (clusters == nullptr || cluster_nodes == nullptr || bucket_heads == nullptr) {
            (void)fprintf(stderr, "Failed to allocate cross cluster buffers\n");
            goto cleanup;
        }
        for (size_t bucket_index = 0U; bucket_index < bucket_count; bucket_index += 1U) {
            bucket_heads[bucket_index] = -1;
        }

        for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
            const StitchChain chain = design->chains[chain_index];
            if (chain.color_block_index >= design->block_count ||
                !design->blocks[chain.color_block_index].enabled ||
                chain.point_count < 2U) {
                continue;
            }
            insert_chain_diagonals_into_clusters(
                &design->points[chain.point_offset],
                chain.point_count,
                design->blocks[chain.color_block_index].janome_color_index,
                pitch,
                bucket_mask,
                bucket_heads,
                cluster_nodes,
                clusters,
                diagonal_count,
                &cluster_count
            );
        }

        for (size_t cluster_index = 0U; cluster_index < cluster_count; cluster_index += 1U) {
            clusters[cluster_index].keep_cluster = point_kept_by_edit(
                operation,
                clusters[cluster_index].canonical_center_x,
                clusters[cluster_index].canonical_center_y,
                rectangle,
                split_coordinate,
                keep_second_half
            );
        }
    }

    size_t flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        if (flat_segment_index >= mask_length) {
            break;
        }
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t chain_segments = chain.point_count - 1U;
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled) {
            flat_segment_index += chain_segments;
            continue;
        }

        const uint8_t color_index = design->blocks[chain.color_block_index].janome_color_index;
        const StitchPoint *chain_points = &design->points[chain.point_offset];

        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            if (flat_segment_index + local_index >= mask_length) {
                break;
            }
            if (evaluate_segment_keep_with_clusters(
                    chain_points[local_index],
                    chain_points[local_index + 1U],
                    color_index,
                    pitch,
                    operation,
                    rectangle,
                    split_coordinate,
                    keep_second_half,
                    cluster_count,
                    diagonal_count,
                    bucket_mask,
                    bucket_heads,
                    cluster_nodes,
                    clusters
                )) {
                keep_mask[flat_segment_index + local_index] = 1U;
            }
        }

        /* Remove only isolated cut artifacts without touching whole crosses or external stitches. */
        size_t local_segment = 0U;
        while (local_segment < chain_segments &&
               flat_segment_index + local_segment < mask_length) {
            while (local_segment < chain_segments &&
                   flat_segment_index + local_segment < mask_length &&
                   keep_mask[flat_segment_index + local_segment] == 0U) {
                local_segment += 1U;
            }
            if (local_segment >= chain_segments ||
                flat_segment_index + local_segment >= mask_length) {
                break;
            }
            const size_t run_start = local_segment;
            while (local_segment < chain_segments &&
                   flat_segment_index + local_segment < mask_length &&
                   keep_mask[flat_segment_index + local_segment] != 0U) {
                local_segment += 1U;
            }
            const size_t run_length = local_segment - run_start;
            const bool run_was_cut = (run_start > 0U || local_segment < chain_segments);
            if (run_length > 0U && run_was_cut &&
                run_is_cut_artifact(chain_points, run_start, run_length, pitch)) {
                memset(keep_mask + flat_segment_index + run_start, 0, run_length);
            }
        }

        flat_segment_index += chain_segments;
    }

    succeeded = true;

cleanup:
    free(bucket_heads);
    free(cluster_nodes);
    free(clusters);
    return succeeded;
}

static void compute_lock_step(
    StitchPoint anchor_point,
    StitchPoint neighbor_point,
    int32_t *step_x_out,
    int32_t *step_y_out
) {
    const double delta_x =
        (double)((int64_t)neighbor_point.position_x - (int64_t)anchor_point.position_x);
    const double delta_y =
        (double)((int64_t)neighbor_point.position_y - (int64_t)anchor_point.position_y);
    const double segment_length = sqrt(delta_x * delta_x + delta_y * delta_y);

    if (segment_length < 0.001) {
        *step_x_out = LOCK_STITCH_UNITS;
        *step_y_out = 0;
        return;
    }

    const double scale = (double)LOCK_STITCH_UNITS / segment_length;
    int32_t step_x = (int32_t)llround(delta_x * scale);
    int32_t step_y = (int32_t)llround(delta_y * scale);
    if (step_x == 0 && step_y == 0) {
        if (fabs(delta_x) >= fabs(delta_y)) {
            if (delta_x < 0.0) {
                step_x = -LOCK_STITCH_UNITS;
            } else {
                step_x = LOCK_STITCH_UNITS;
            }
        } else {
            if (delta_y < 0.0) {
                step_y = -LOCK_STITCH_UNITS;
            } else {
                step_y = LOCK_STITCH_UNITS;
            }
        }
    }
    *step_x_out = step_x;
    *step_y_out = step_y;
}

bool append_locked_subchain(
    StitchDesign *destination,
    const StitchPoint *source_points,
    size_t run_start_index,
    size_t run_point_count,
    size_t color_block_index,
    bool cut_at_start,
    bool cut_at_end
) {
    if (destination == nullptr || source_points == nullptr || run_point_count < 2U) {
        return false;
    }

    const size_t output_point_offset = destination->point_count;
    size_t extra_lock_points = 0U;
    if (cut_at_start) {
        extra_lock_points += 3U;
    }
    if (cut_at_end) {
        extra_lock_points += 3U;
    }

    size_t required_points = 0U;
    if (ckd_add(&required_points, destination->point_count, run_point_count) ||
        ckd_add(&required_points, required_points, extra_lock_points) ||
        !design_reserve_points(destination, required_points)) {
        return false;
    }

    if (cut_at_start) {
        const StitchPoint anchor_point = source_points[run_start_index];
        StitchPoint neighbor_point = source_points[run_start_index + 1U];
        for (size_t offset_index = 1U; offset_index < run_point_count; offset_index += 1U) {
            const StitchPoint candidate = source_points[run_start_index + offset_index];
            if (candidate.position_x != anchor_point.position_x ||
                candidate.position_y != anchor_point.position_y) {
                neighbor_point = candidate;
                break;
            }
        }

        int32_t lock_step_x = 0;
        int32_t lock_step_y = 0;
        compute_lock_step(anchor_point, neighbor_point, &lock_step_x, &lock_step_y);
        const int32_t forward_x = anchor_point.position_x + lock_step_x;
        const int32_t forward_y = anchor_point.position_y + lock_step_y;

        if (!design_append_point(destination, forward_x, forward_y) ||
            !design_append_point(destination, anchor_point.position_x, anchor_point.position_y) ||
            !design_append_point(destination, forward_x, forward_y)) {
            return false;
        }
    }

    for (size_t local_index = 0U; local_index < run_point_count; local_index += 1U) {
        const StitchPoint current_point = source_points[run_start_index + local_index];
        if (!design_append_point(destination, current_point.position_x, current_point.position_y)) {
            return false;
        }
    }

    if (cut_at_end) {
        const StitchPoint anchor_point = source_points[run_start_index + run_point_count - 1U];
        StitchPoint neighbor_point = source_points[run_start_index + run_point_count - 2U];
        for (size_t reverse_step = 2U; reverse_step <= run_point_count; reverse_step += 1U) {
            const StitchPoint candidate =
                source_points[run_start_index + run_point_count - reverse_step];
            if (candidate.position_x != anchor_point.position_x ||
                candidate.position_y != anchor_point.position_y) {
                neighbor_point = candidate;
                break;
            }
        }

        int32_t lock_step_x = 0;
        int32_t lock_step_y = 0;
        compute_lock_step(anchor_point, neighbor_point, &lock_step_x, &lock_step_y);
        const int32_t inward_x = anchor_point.position_x + lock_step_x;
        const int32_t inward_y = anchor_point.position_y + lock_step_y;

        if (!design_append_point(destination, inward_x, inward_y) ||
            !design_append_point(destination, anchor_point.position_x, anchor_point.position_y) ||
            !design_append_point(destination, inward_x, inward_y)) {
            return false;
        }
    }

    const size_t output_point_count = destination->point_count - output_point_offset;
    return design_append_chain(
        destination,
        output_point_offset,
        output_point_count,
        color_block_index,
        cut_at_start,
        cut_at_end
    );
}

bool reorder_cutout_chains_by_side(StitchDesign *design, CutRectangle cutout_rectangle) {
    bool succeeded = false;
    uint8_t *chain_sides = nullptr;
    StitchChain *reordered_chains = nullptr;

    if (design->chain_count < 2U) {
        return true;
    }

    size_t left_or_right_chains = 0U;
    size_t top_or_bottom_chains = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count == 0U) {
            continue;
        }
        bool has_chain_bounds = false;
        int64_t chain_min_x = 0LL;
        int64_t chain_max_x = 0LL;
        int64_t chain_min_y = 0LL;
        int64_t chain_max_y = 0LL;
        expand_bounds_from_chain(
            design,
            chain,
            &has_chain_bounds,
            &chain_min_x,
            &chain_max_x,
            &chain_min_y,
            &chain_max_y
        );
        if (!has_chain_bounds) {
            continue;
        }
        if (chain_max_x <= (int64_t)cutout_rectangle.minimum_x ||
            chain_min_x >= (int64_t)cutout_rectangle.maximum_x) {
            left_or_right_chains += 1U;
        }
        if (chain_max_y <= (int64_t)cutout_rectangle.minimum_y ||
            chain_min_y >= (int64_t)cutout_rectangle.maximum_y) {
            top_or_bottom_chains += 1U;
        }
    }

    const int64_t rectangle_width =
        (int64_t)cutout_rectangle.maximum_x - (int64_t)cutout_rectangle.minimum_x;
    const int64_t rectangle_height =
        (int64_t)cutout_rectangle.maximum_y - (int64_t)cutout_rectangle.minimum_y;
    bool split_along_x = (rectangle_height >= rectangle_width);
    if (left_or_right_chains > 0U && top_or_bottom_chains == 0U) {
        split_along_x = true;
    } else if (top_or_bottom_chains > 0U && left_or_right_chains == 0U) {
        split_along_x = false;
    }

    const int64_t rectangle_center_x =
        ((int64_t)cutout_rectangle.minimum_x + (int64_t)cutout_rectangle.maximum_x) / 2LL;
    const int64_t rectangle_center_y =
        ((int64_t)cutout_rectangle.minimum_y + (int64_t)cutout_rectangle.maximum_y) / 2LL;

    size_t side_bytes = 0U;
    size_t chain_bytes = 0U;
    if (ckd_mul(&side_bytes, design->chain_count, sizeof(uint8_t)) ||
        ckd_mul(&chain_bytes, design->chain_count, sizeof(StitchChain))) {
        goto cleanup;
    }

    chain_sides = (uint8_t *)malloc(side_bytes);
    reordered_chains = (StitchChain *)malloc(chain_bytes);
    if (chain_sides == nullptr || reordered_chains == nullptr) {
        (void)fprintf(stderr, "Failed to allocate cutout reorder buffers\n");
        goto cleanup;
    }

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        chain_sides[chain_index] = 0U;
        if (chain.point_count == 0U) {
            continue;
        }
        int64_t sum_x = 0LL;
        int64_t sum_y = 0LL;
        for (size_t local_index = 0U; local_index < chain.point_count; local_index += 1U) {
            const StitchPoint point = design->points[chain.point_offset + local_index];
            sum_x += (int64_t)point.position_x;
            sum_y += (int64_t)point.position_y;
        }
        const int64_t average_x = sum_x / (int64_t)chain.point_count;
        const int64_t average_y = sum_y / (int64_t)chain.point_count;

        if (split_along_x) {
            if (average_x >= rectangle_center_x) {
                chain_sides[chain_index] = 1U;
            }
        } else if (average_y >= rectangle_center_y) {
            chain_sides[chain_index] = 1U;
        }
    }

    size_t write_index = 0U;
    size_t range_start = 0U;
    while (range_start < design->chain_count) {
        const size_t block_index = design->chains[range_start].color_block_index;
        size_t range_end = range_start + 1U;
        while (range_end < design->chain_count &&
               design->chains[range_end].color_block_index == block_index) {
            range_end += 1U;
        }

        for (size_t chain_index = range_start; chain_index < range_end; chain_index += 1U) {
            if (chain_sides[chain_index] == 0U) {
                reordered_chains[write_index] = design->chains[chain_index];
                write_index += 1U;
            }
        }
        for (size_t chain_index = range_start; chain_index < range_end; chain_index += 1U) {
            if (chain_sides[chain_index] != 0U) {
                reordered_chains[write_index] = design->chains[chain_index];
                write_index += 1U;
            }
        }

        range_start = range_end;
    }

    memcpy(design->chains, reordered_chains, chain_bytes);
    succeeded = true;

cleanup:
    free(reordered_chains);
    free(chain_sides);
    return succeeded;
}

bool apply_edit_operation(
    const StitchDesign *source,
    CrossGridInfo grid,
    EditOperationKind operation,
    CutRectangle rectangle,
    int32_t split_coordinate,
    bool keep_second_half,
    StitchDesign *result
) {
    bool succeeded = false;
    uint8_t *keep_mask = nullptr;
    init_stitch_design(result);

    if (rectangle.minimum_x > rectangle.maximum_x) {
        const int32_t swap_x = rectangle.minimum_x;
        rectangle.minimum_x = rectangle.maximum_x;
        rectangle.maximum_x = swap_x;
    }
    if (rectangle.minimum_y > rectangle.maximum_y) {
        const int32_t swap_y = rectangle.minimum_y;
        rectangle.minimum_y = rectangle.maximum_y;
        rectangle.maximum_y = swap_y;
    }

    const size_t total_design_segments = count_design_segments(source);
    if (total_design_segments == 0U) {
        succeeded = true;
        goto cleanup;
    }

    keep_mask = (uint8_t *)calloc(total_design_segments, sizeof(uint8_t));
    if (keep_mask == nullptr) {
        (void)fprintf(stderr, "Failed to allocate edit keep mask\n");
        goto cleanup;
    }

    if (!build_edit_segment_mask(
            source,
            grid,
            operation,
            rectangle,
            split_coordinate,
            keep_second_half,
            keep_mask,
            total_design_segments
        )) {
        goto cleanup;
    }

    if (source->block_count > 0U) {
        size_t block_bytes = 0U;
        if (ckd_mul(&block_bytes, source->block_count, sizeof(ColorBlock)) ||
            !design_reserve_blocks(result, source->block_count)) {
            goto cleanup;
        }
        memcpy(result->blocks, source->blocks, block_bytes);
        result->block_count = source->block_count;
    }
    size_t reserve_points = 0U;
    size_t reserve_chains = 0U;
    if (ckd_add(&reserve_points, source->point_count, (size_t)1024U) ||
        ckd_add(&reserve_chains, source->chain_count, (size_t)128U) ||
        !design_reserve_points(result, reserve_points) ||
        !design_reserve_chains(result, reserve_chains)) {
        goto cleanup;
    }

    size_t flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < source->chain_count; chain_index += 1U) {
        const StitchChain chain = source->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t total_segments = chain.point_count - 1U;
        if (chain.color_block_index >= source->block_count ||
            !source->blocks[chain.color_block_index].enabled) {
            flat_segment_index += total_segments;
            continue;
        }

        const StitchPoint *chain_points = &source->points[chain.point_offset];
        size_t segment_index = 0U;

        while (segment_index < total_segments &&
               flat_segment_index + segment_index < total_design_segments) {
            while (segment_index < total_segments &&
                   flat_segment_index + segment_index < total_design_segments &&
                   keep_mask[flat_segment_index + segment_index] == 0U) {
                segment_index += 1U;
            }
            if (segment_index >= total_segments ||
                flat_segment_index + segment_index >= total_design_segments) {
                break;
            }

            const size_t run_start_segment = segment_index;
            while (segment_index < total_segments &&
                   flat_segment_index + segment_index < total_design_segments &&
                   keep_mask[flat_segment_index + segment_index] != 0U) {
                segment_index += 1U;
            }

            const size_t run_segment_count = segment_index - run_start_segment;
            const bool cut_at_start = (run_start_segment > 0U);
            const bool cut_at_end = (segment_index < total_segments);

            if (!append_locked_subchain(
                    result,
                    chain_points,
                    run_start_segment,
                    run_segment_count + 1U,
                    chain.color_block_index,
                    cut_at_start,
                    cut_at_end
                )) {
                goto cleanup;
            }
        }
        flat_segment_index += total_segments;
    }

    if (!compact_non_empty_blocks(result)) {
        goto cleanup;
    }
    if (operation == EDIT_CUT_OUT && !reorder_cutout_chains_by_side(result, rectangle)) {
        goto cleanup;
    }

    recompute_design_bounds(result);
    succeeded = true;

cleanup:
    free(keep_mask);
    if (!succeeded) {
        free_stitch_design(result);
    }
    return succeeded;
}

void world_to_grid_cell(
    int32_t world_x,
    int32_t world_y,
    CrossGridInfo grid,
    int32_t *cell_column_out,
    int32_t *cell_row_out
) {
    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    *cell_column_out = floor_divide_int32(world_x - grid.grid_origin_x, pitch);
    *cell_row_out = floor_divide_int32(world_y - grid.grid_origin_y, pitch);
}

CutRectangle resolve_cross_box_at_point(
    const StitchDesign *design,
    CrossGridInfo grid,
    int32_t world_x,
    int32_t world_y,
    bool *snapped_to_stitch_out
) {
    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }

    const int64_t maximum_search_radius = ((int64_t)pitch * 65LL) / 100LL + 2LL;
    const int64_t maximum_radius_squared = maximum_search_radius * maximum_search_radius;
    int64_t best_distance_squared = maximum_radius_squared + 1LL;
    int32_t best_center_x = 0;
    int32_t best_center_y = 0;
    bool snapped = false;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled ||
            chain.point_count < 2U) {
            continue;
        }
        for (size_t local_index = 0U; local_index + 1U < chain.point_count; local_index += 1U) {
            const StitchPoint start_point = design->points[chain.point_offset + local_index];
            const StitchPoint end_point = design->points[chain.point_offset + local_index + 1U];
            int32_t diagonal_pitch = 0;
            if (!measure_diagonal_pitch(start_point, end_point, &diagonal_pitch)) {
                continue;
            }
            int32_t pitch_error = diagonal_pitch - pitch;
            if (pitch_error < 0) {
                pitch_error = -pitch_error;
            }
            if (pitch_error > 2) {
                continue;
            }
            const int32_t midpoint_x =
                (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
            const int32_t midpoint_y =
                (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
            const int64_t delta_x = (int64_t)midpoint_x - (int64_t)world_x;
            const int64_t delta_y = (int64_t)midpoint_y - (int64_t)world_y;
            const int64_t distance_squared = delta_x * delta_x + delta_y * delta_y;
            if (distance_squared < best_distance_squared) {
                best_distance_squared = distance_squared;
                best_center_x = midpoint_x;
                best_center_y = midpoint_y;
                snapped = true;
            }
        }
    }

    if (snapped_to_stitch_out != nullptr) {
        *snapped_to_stitch_out = snapped;
    }

    CutRectangle box = {};
    if (snapped) {
        const int32_t half_pitch = pitch / 2;
        box.minimum_x = best_center_x - half_pitch;
        box.maximum_x = box.minimum_x + pitch;
        box.minimum_y = best_center_y - half_pitch;
        box.maximum_y = box.minimum_y + pitch;
        return box;
    }

    int32_t cell_column = 0;
    int32_t cell_row = 0;
    world_to_grid_cell(world_x, world_y, grid, &cell_column, &cell_row);
    box.minimum_x = grid.grid_origin_x + cell_column * pitch;
    box.maximum_x = box.minimum_x + pitch;
    box.minimum_y = grid.grid_origin_y + cell_row * pitch;
    box.maximum_y = box.minimum_y + pitch;
    return box;
}

static void check_cross_box_candidate_entry(
    const StitchDesign *design,
    SpatialSegmentEntry entry,
    int32_t pitch,
    int32_t world_x,
    int32_t world_y,
    int64_t *best_distance_squared,
    int32_t *best_center_x,
    int32_t *best_center_y,
    bool *snapped
) {
    if ((size_t)entry.chain_index >= design->chain_count) {
        return;
    }
    const StitchChain chain = design->chains[entry.chain_index];
    if (chain.color_block_index >= design->block_count ||
        !design->blocks[chain.color_block_index].enabled ||
        (size_t)entry.local_index + 1U >= chain.point_count) {
        return;
    }
    const StitchPoint start_point = design->points[chain.point_offset + (size_t)entry.local_index];
    const StitchPoint end_point = design->points[chain.point_offset + (size_t)entry.local_index + 1U];
    int32_t diagonal_pitch = 0;
    if (!measure_diagonal_pitch(start_point, end_point, &diagonal_pitch)) {
        return;
    }
    int32_t pitch_error = diagonal_pitch - pitch;
    if (pitch_error < 0) {
        pitch_error = -pitch_error;
    }
    if (pitch_error > 2) {
        return;
    }
    const int32_t midpoint_x =
        (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
    const int32_t midpoint_y =
        (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
    const int64_t delta_x = (int64_t)midpoint_x - (int64_t)world_x;
    const int64_t delta_y = (int64_t)midpoint_y - (int64_t)world_y;
    const int64_t distance_squared = delta_x * delta_x + delta_y * delta_y;
    if (distance_squared < *best_distance_squared) {
        *best_distance_squared = distance_squared;
        *best_center_x = midpoint_x;
        *best_center_y = midpoint_y;
        *snapped = true;
    }
}

CutRectangle resolve_cross_box_at_point_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    CrossGridInfo grid,
    int32_t world_x,
    int32_t world_y,
    bool *snapped_to_stitch_out
) {
    if (index == nullptr || !index->valid || index->cell_offsets == nullptr || index->cell_size <= 0) {
        return resolve_cross_box_at_point(design, grid, world_x, world_y, snapped_to_stitch_out);
    }

    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }

    const int64_t maximum_search_radius = ((int64_t)pitch * 65LL) / 100LL + 2LL;
    const int64_t maximum_radius_squared = maximum_search_radius * maximum_search_radius;
    int64_t best_distance_squared = maximum_radius_squared + 1LL;
    int32_t best_center_x = 0;
    int32_t best_center_y = 0;
    bool snapped = false;

    const int32_t search_span = (int32_t)maximum_search_radius;
    int32_t min_col = floor_divide_int32(world_x - search_span - index->origin_x, index->cell_size);
    int32_t max_col = floor_divide_int32(world_x + search_span - index->origin_x, index->cell_size);
    int32_t min_row = floor_divide_int32(world_y - search_span - index->origin_y, index->cell_size);
    int32_t max_row = floor_divide_int32(world_y + search_span - index->origin_y, index->cell_size);

    if (min_col < 0) {
        min_col = 0;
    }
    if (max_col >= index->grid_cols) {
        max_col = index->grid_cols - 1;
    }
    if (min_row < 0) {
        min_row = 0;
    }
    if (max_row >= index->grid_rows) {
        max_row = index->grid_rows - 1;
    }

    if (index->entries != nullptr && min_col <= max_col && min_row <= max_row) {
        for (int32_t row = min_row; row <= max_row; row += 1) {
            for (int32_t col = min_col; col <= max_col; col += 1) {
                const size_t cell_index = (size_t)row * (size_t)index->grid_cols + (size_t)col;
                const uint32_t begin = index->cell_offsets[cell_index];
                const uint32_t end = index->cell_offsets[cell_index + 1U];
                for (uint32_t slot = begin; slot < end; slot += 1U) {
                    check_cross_box_candidate_entry(
                        design,
                        index->entries[slot],
                        pitch,
                        world_x,
                        world_y,
                        &best_distance_squared,
                        &best_center_x,
                        &best_center_y,
                        &snapped
                    );
                }
            }
        }
    }

    for (size_t overflow_index = 0U; overflow_index < index->overflow_count; overflow_index += 1U) {
        check_cross_box_candidate_entry(
            design,
            index->overflow_entries[overflow_index],
            pitch,
            world_x,
            world_y,
            &best_distance_squared,
            &best_center_x,
            &best_center_y,
            &snapped
        );
    }

    if (snapped_to_stitch_out != nullptr) {
        *snapped_to_stitch_out = snapped;
    }

    CutRectangle box = {};
    if (snapped) {
        const int32_t half_pitch = pitch / 2;
        box.minimum_x = best_center_x - half_pitch;
        box.maximum_x = box.minimum_x + pitch;
        box.minimum_y = best_center_y - half_pitch;
        box.maximum_y = box.minimum_y + pitch;
        return box;
    }

    int32_t cell_column = 0;
    int32_t cell_row = 0;
    world_to_grid_cell(world_x, world_y, grid, &cell_column, &cell_row);
    box.minimum_x = grid.grid_origin_x + cell_column * pitch;
    box.maximum_x = box.minimum_x + pitch;
    box.minimum_y = grid.grid_origin_y + cell_row * pitch;
    box.maximum_y = box.minimum_y + pitch;
    return box;
}

static bool segment_belongs_to_cross_box(
    StitchPoint start_point,
    StitchPoint end_point,
    CutRectangle cross_box
) {
    if (start_point.position_x < cross_box.minimum_x - 2 ||
        start_point.position_x > cross_box.maximum_x + 2 ||
        end_point.position_x < cross_box.minimum_x - 2 ||
        end_point.position_x > cross_box.maximum_x + 2 ||
        start_point.position_y < cross_box.minimum_y - 2 ||
        start_point.position_y > cross_box.maximum_y + 2 ||
        end_point.position_y < cross_box.minimum_y - 2 ||
        end_point.position_y > cross_box.maximum_y + 2) {
        return false;
    }

    const int32_t midpoint_x =
        (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
    const int32_t midpoint_y =
        (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
    return midpoint_x > cross_box.minimum_x &&
           midpoint_x < cross_box.maximum_x &&
           midpoint_y > cross_box.minimum_y &&
           midpoint_y < cross_box.maximum_y;
}

size_t select_cross_box_in_mask(
    const StitchDesign *design,
    CutRectangle cross_box,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode
) {
    size_t matched_count = 0U;
    size_t already_selected_count = 0U;
    size_t flat_segment_index = 0U;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const bool block_enabled =
            chain.color_block_index < design->block_count &&
            design->blocks[chain.color_block_index].enabled;
        const size_t chain_segments = chain.point_count - 1U;
        if (!block_enabled) {
            flat_segment_index += chain_segments;
            continue;
        }

        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            if (flat_segment_index < mask_length &&
                segment_belongs_to_cross_box(
                    design->points[chain.point_offset + local_index],
                    design->points[chain.point_offset + local_index + 1U],
                    cross_box
                )) {
                matched_count += 1U;
                if (segment_mask[flat_segment_index] != 0U) {
                    already_selected_count += 1U;
                }
            }
            flat_segment_index += 1U;
        }
    }

    if (matched_count == 0U) {
        return 0U;
    }

    uint8_t target_value = 1U;
    if (toggle_mode && already_selected_count == matched_count) {
        target_value = 0U;
    }

    flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const bool block_enabled =
            chain.color_block_index < design->block_count &&
            design->blocks[chain.color_block_index].enabled;
        const size_t chain_segments = chain.point_count - 1U;
        if (!block_enabled) {
            flat_segment_index += chain_segments;
            continue;
        }

        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            if (flat_segment_index < mask_length &&
                segment_belongs_to_cross_box(
                    design->points[chain.point_offset + local_index],
                    design->points[chain.point_offset + local_index + 1U],
                    cross_box
                )) {
                segment_mask[flat_segment_index] = target_value;
            }
            flat_segment_index += 1U;
        }
    }

    return matched_count;
}

static bool entry_matches_cross_box(
    const StitchDesign *design,
    SpatialSegmentEntry entry,
    CutRectangle cross_box
) {
    if ((size_t)entry.chain_index >= design->chain_count) {
        return false;
    }
    const StitchChain chain = design->chains[entry.chain_index];
    if (chain.color_block_index >= design->block_count ||
        !design->blocks[chain.color_block_index].enabled ||
        (size_t)entry.local_index + 1U >= chain.point_count) {
        return false;
    }
    return segment_belongs_to_cross_box(
        design->points[chain.point_offset + (size_t)entry.local_index],
        design->points[chain.point_offset + (size_t)entry.local_index + 1U],
        cross_box
    );
}

size_t select_cross_box_in_mask_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    CutRectangle cross_box,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode
) {
    if (index == nullptr || !index->valid || index->cell_offsets == nullptr || index->cell_size <= 0) {
        return select_cross_box_in_mask(design, cross_box, segment_mask, mask_length, toggle_mode);
    }

    int32_t min_col = floor_divide_int32(cross_box.minimum_x - 2 - index->origin_x, index->cell_size);
    int32_t max_col = floor_divide_int32(cross_box.maximum_x + 2 - index->origin_x, index->cell_size);
    int32_t min_row = floor_divide_int32(cross_box.minimum_y - 2 - index->origin_y, index->cell_size);
    int32_t max_row = floor_divide_int32(cross_box.maximum_y + 2 - index->origin_y, index->cell_size);
    if (min_col < 0) {
        min_col = 0;
    }
    if (max_col >= index->grid_cols) {
        max_col = index->grid_cols - 1;
    }
    if (min_row < 0) {
        min_row = 0;
    }
    if (max_row >= index->grid_rows) {
        max_row = index->grid_rows - 1;
    }

    size_t matched_count = 0U;
    size_t already_selected_count = 0U;

    if (index->entries != nullptr && min_col <= max_col && min_row <= max_row) {
        for (int32_t row = min_row; row <= max_row; row += 1) {
            for (int32_t col = min_col; col <= max_col; col += 1) {
                const size_t cell_index = (size_t)row * (size_t)index->grid_cols + (size_t)col;
                const uint32_t begin = index->cell_offsets[cell_index];
                const uint32_t end = index->cell_offsets[cell_index + 1U];
                for (uint32_t slot = begin; slot < end; slot += 1U) {
                    const SpatialSegmentEntry entry = index->entries[slot];
                    if ((size_t)entry.flat_index < mask_length &&
                        entry_matches_cross_box(design, entry, cross_box)) {
                        matched_count += 1U;
                        if (segment_mask[entry.flat_index] != 0U) {
                            already_selected_count += 1U;
                        }
                    }
                }
            }
        }
    }
    for (size_t overflow_index = 0U; overflow_index < index->overflow_count; overflow_index += 1U) {
        const SpatialSegmentEntry entry = index->overflow_entries[overflow_index];
        if ((size_t)entry.flat_index < mask_length &&
            entry_matches_cross_box(design, entry, cross_box)) {
            matched_count += 1U;
            if (segment_mask[entry.flat_index] != 0U) {
                already_selected_count += 1U;
            }
        }
    }

    if (matched_count == 0U) {
        return 0U;
    }

    uint8_t target_value = 1U;
    if (toggle_mode && already_selected_count == matched_count) {
        target_value = 0U;
    }

    if (index->entries != nullptr && min_col <= max_col && min_row <= max_row) {
        for (int32_t row = min_row; row <= max_row; row += 1) {
            for (int32_t col = min_col; col <= max_col; col += 1) {
                const size_t cell_index = (size_t)row * (size_t)index->grid_cols + (size_t)col;
                const uint32_t begin = index->cell_offsets[cell_index];
                const uint32_t end = index->cell_offsets[cell_index + 1U];
                for (uint32_t slot = begin; slot < end; slot += 1U) {
                    const SpatialSegmentEntry entry = index->entries[slot];
                    if ((size_t)entry.flat_index < mask_length &&
                        entry_matches_cross_box(design, entry, cross_box)) {
                        segment_mask[entry.flat_index] = target_value;
                    }
                }
            }
        }
    }
    for (size_t overflow_index = 0U; overflow_index < index->overflow_count; overflow_index += 1U) {
        const SpatialSegmentEntry entry = index->overflow_entries[overflow_index];
        if ((size_t)entry.flat_index < mask_length &&
            entry_matches_cross_box(design, entry, cross_box)) {
            segment_mask[entry.flat_index] = target_value;
        }
    }

    return matched_count;
}

size_t select_cross_at_point_in_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    int32_t world_x,
    int32_t world_y,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode,
    CutRectangle *resolved_box_out
) {
    bool snapped = false;
    const CutRectangle cross_box = resolve_cross_box_at_point(design, grid, world_x, world_y, &snapped);
    if (resolved_box_out != nullptr) {
        *resolved_box_out = cross_box;
    }
    return select_cross_box_in_mask(design, cross_box, segment_mask, mask_length, toggle_mode);
}

size_t select_crosses_in_rectangle_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    CutRectangle selection_rectangle,
    uint8_t *segment_mask,
    size_t mask_length
) {
    if (selection_rectangle.minimum_x > selection_rectangle.maximum_x) {
        const int32_t swap_x = selection_rectangle.minimum_x;
        selection_rectangle.minimum_x = selection_rectangle.maximum_x;
        selection_rectangle.maximum_x = swap_x;
    }
    if (selection_rectangle.minimum_y > selection_rectangle.maximum_y) {
        const int32_t swap_y = selection_rectangle.minimum_y;
        selection_rectangle.minimum_y = selection_rectangle.maximum_y;
        selection_rectangle.maximum_y = swap_y;
    }

    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }

    size_t selected_count = 0U;
    size_t flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const bool block_enabled =
            chain.color_block_index < design->block_count &&
            design->blocks[chain.color_block_index].enabled;
        const size_t chain_segments = chain.point_count - 1U;
        if (!block_enabled) {
            flat_segment_index += chain_segments;
            continue;
        }

        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            const StitchPoint start_point = design->points[chain.point_offset + local_index];
            const StitchPoint end_point = design->points[chain.point_offset + local_index + 1U];
            int64_t span_x = (int64_t)end_point.position_x - (int64_t)start_point.position_x;
            if (span_x < 0LL) {
                span_x = -span_x;
            }
            int64_t span_y = (int64_t)end_point.position_y - (int64_t)start_point.position_y;
            if (span_y < 0LL) {
                span_y = -span_y;
            }
            const StitchPoint midpoint = {
                (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL),
                (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL)
            };
            if (flat_segment_index < mask_length &&
                span_x <= (int64_t)pitch + 3LL &&
                span_y <= (int64_t)pitch + 3LL &&
                point_is_inside_rectangle(midpoint, selection_rectangle)) {
                segment_mask[flat_segment_index] = 1U;
                selected_count += 1U;
            }
            flat_segment_index += 1U;
        }
    }
    return selected_count;
}

size_t select_segments_in_rectangle_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    CutRectangle selection_rectangle,
    uint8_t *segment_mask,
    size_t mask_length
) {
    if (design == nullptr || segment_mask == nullptr || mask_length == 0U) {
        return 0U;
    }
    if (grid.detected_from_design) {
        const size_t cross_count = select_crosses_in_rectangle_mask(
            design,
            grid,
            selection_rectangle,
            segment_mask,
            mask_length
        );
        if (cross_count > 0U) {
            return cross_count;
        }
    }

    if (selection_rectangle.minimum_x > selection_rectangle.maximum_x) {
        const int32_t swap_x = selection_rectangle.minimum_x;
        selection_rectangle.minimum_x = selection_rectangle.maximum_x;
        selection_rectangle.maximum_x = swap_x;
    }
    if (selection_rectangle.minimum_y > selection_rectangle.maximum_y) {
        const int32_t swap_y = selection_rectangle.minimum_y;
        selection_rectangle.minimum_y = selection_rectangle.maximum_y;
        selection_rectangle.maximum_y = swap_y;
    }

    size_t selected_count = 0U;
    size_t flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const bool block_enabled =
            chain.color_block_index < design->block_count &&
            design->blocks[chain.color_block_index].enabled;
        const size_t chain_segments = chain.point_count - 1U;
        if (!block_enabled) {
            flat_segment_index += chain_segments;
            continue;
        }
        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            const StitchPoint start_point = design->points[chain.point_offset + local_index];
            const StitchPoint end_point = design->points[chain.point_offset + local_index + 1U];
            const StitchPoint midpoint = {
                (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL),
                (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL)
            };
            if (flat_segment_index < mask_length &&
                point_is_inside_rectangle(midpoint, selection_rectangle)) {
                segment_mask[flat_segment_index] = 1U;
                selected_count += 1U;
            }
            flat_segment_index += 1U;
        }
    }
    return selected_count;
}

int32_t compute_drag_step_offset(int32_t raw_delta, int32_t pitch_units, bool free_mode) {
    if (free_mode) {
        return raw_delta;
    }
    int32_t safe_pitch = pitch_units;
    if (safe_pitch < MIN_CROSS_PITCH_UNITS) {
        safe_pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    const int32_t step_count = floor_divide_int32(raw_delta + safe_pitch / 2, safe_pitch);
    const int64_t snapped_delta = (int64_t)step_count * (int64_t)safe_pitch;
    if (snapped_delta < -MAX_COORDINATE_MAGNITUDE) {
        return (int32_t)(-MAX_COORDINATE_MAGNITUDE);
    }
    if (snapped_delta > MAX_COORDINATE_MAGNITUDE) {
        return (int32_t)MAX_COORDINATE_MAGNITUDE;
    }
    return (int32_t)snapped_delta;
}

bool collect_masked_segment_spans(
    const StitchDesign *design,
    const uint8_t *segment_mask,
    size_t mask_length,
    DragSegmentSpan **spans_io,
    size_t *span_count_out,
    size_t *span_capacity_io,
    CutRectangle *bounds_out,
    size_t *selected_segments_out
) {
    if (span_count_out != nullptr) {
        *span_count_out = 0U;
    }
    if (selected_segments_out != nullptr) {
        *selected_segments_out = 0U;
    }
    if (bounds_out != nullptr) {
        *bounds_out = (CutRectangle){};
    }
    if (design == nullptr || segment_mask == nullptr || mask_length == 0U ||
        spans_io == nullptr || span_count_out == nullptr || span_capacity_io == nullptr) {
        return false;
    }

    size_t span_count = 0U;
    size_t selected_segments = 0U;
    bool has_bounds = false;
    int32_t min_x = 0;
    int32_t max_x = 0;
    int32_t min_y = 0;
    int32_t max_y = 0;
    size_t flat_segment_index = 0U;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t chain_segments = chain.point_count - 1U;
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled) {
            flat_segment_index += chain_segments;
            continue;
        }

        const StitchPoint *chain_points = &design->points[chain.point_offset];
        size_t local_segment = 0U;
        while (local_segment < chain_segments && flat_segment_index + local_segment < mask_length) {
            while (local_segment < chain_segments &&
                   flat_segment_index + local_segment < mask_length &&
                   segment_mask[flat_segment_index + local_segment] == 0U) {
                local_segment += 1U;
            }
            if (local_segment >= chain_segments || flat_segment_index + local_segment >= mask_length) {
                break;
            }
            const size_t run_start = local_segment;
            while (local_segment < chain_segments &&
                   flat_segment_index + local_segment < mask_length &&
                   segment_mask[flat_segment_index + local_segment] != 0U) {
                local_segment += 1U;
            }
            const size_t run_count = local_segment - run_start;
            if (run_count == 0U) {
                continue;
            }

            if (span_count >= *span_capacity_io) {
                size_t next_capacity = *span_capacity_io;
                if (next_capacity < 64U) {
                    next_capacity = 64U;
                } else if (ckd_mul(&next_capacity, next_capacity, (size_t)2U)) {
                    return false;
                }
                size_t alloc_bytes = 0U;
                if (ckd_mul(&alloc_bytes, next_capacity, sizeof(DragSegmentSpan))) {
                    return false;
                }
                DragSegmentSpan *grown = (DragSegmentSpan *)realloc(*spans_io, alloc_bytes);
                if (grown == nullptr) {
                    return false;
                }
                *spans_io = grown;
                *span_capacity_io = next_capacity;
            }

            (*spans_io)[span_count] = (DragSegmentSpan){
                .chain_index = (uint32_t)chain_index,
                .start_local = (uint32_t)run_start,
                .segment_count = (uint32_t)run_count
            };
            span_count += 1U;
            selected_segments += run_count;

            for (size_t point_offset = run_start; point_offset <= run_start + run_count; point_offset += 1U) {
                const StitchPoint point = chain_points[point_offset];
                if (!has_bounds) {
                    min_x = point.position_x;
                    max_x = point.position_x;
                    min_y = point.position_y;
                    max_y = point.position_y;
                    has_bounds = true;
                } else {
                    if (point.position_x < min_x) {
                        min_x = point.position_x;
                    }
                    if (point.position_x > max_x) {
                        max_x = point.position_x;
                    }
                    if (point.position_y < min_y) {
                        min_y = point.position_y;
                    }
                    if (point.position_y > max_y) {
                        max_y = point.position_y;
                    }
                }
            }
        }
        flat_segment_index += chain_segments;
    }

    *span_count_out = span_count;
    if (selected_segments_out != nullptr) {
        *selected_segments_out = selected_segments;
    }
    if (bounds_out != nullptr && has_bounds) {
        *bounds_out = (CutRectangle){
            .minimum_x = min_x,
            .minimum_y = min_y,
            .maximum_x = max_x,
            .maximum_y = max_y
        };
    }
    return span_count > 0U;
}

static int64_t point_to_segment_distance_squared(
    int32_t query_x,
    int32_t query_y,
    StitchPoint start_point,
    StitchPoint end_point
) {
    const double delta_x = (double)end_point.position_x - (double)start_point.position_x;
    const double delta_y = (double)end_point.position_y - (double)start_point.position_y;
    const double length_squared = delta_x * delta_x + delta_y * delta_y;
    double projection = 0.0;
    if (length_squared > 0.0001) {
        projection =
            (((double)query_x - (double)start_point.position_x) * delta_x +
             ((double)query_y - (double)start_point.position_y) * delta_y) /
            length_squared;
        if (projection < 0.0) {
            projection = 0.0;
        }
        if (projection > 1.0) {
            projection = 1.0;
        }
    }
    const double closest_x = (double)start_point.position_x + projection * delta_x;
    const double closest_y = (double)start_point.position_y + projection * delta_y;
    const double difference_x = (double)query_x - closest_x;
    const double difference_y = (double)query_y - closest_y;
    return (int64_t)llround(difference_x * difference_x + difference_y * difference_y);
}

bool find_nearest_chain_at_point(
    const StitchDesign *design,
    int32_t world_x,
    int32_t world_y,
    int32_t maximum_distance_units,
    size_t *out_chain_index
) {
    const int64_t maximum_distance_squared =
        (int64_t)maximum_distance_units * (int64_t)maximum_distance_units;
    int64_t best_distance_squared = maximum_distance_squared + 1LL;
    bool found = false;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled ||
            chain.point_count < 2U) {
            continue;
        }
        for (size_t local_index = 0U; local_index + 1U < chain.point_count; local_index += 1U) {
            const int64_t distance_squared = point_to_segment_distance_squared(
                world_x,
                world_y,
                design->points[chain.point_offset + local_index],
                design->points[chain.point_offset + local_index + 1U]
            );
            if (distance_squared < best_distance_squared) {
                best_distance_squared = distance_squared;
                *out_chain_index = chain_index;
                found = true;
            }
        }
    }
    return found;
}

static void check_nearest_chain_candidate(
    const StitchDesign *design,
    SpatialSegmentEntry entry,
    int32_t world_x,
    int32_t world_y,
    int64_t *best_distance_squared,
    size_t *out_chain_index,
    bool *found
) {
    if ((size_t)entry.chain_index >= design->chain_count) {
        return;
    }
    const StitchChain chain = design->chains[entry.chain_index];
    if (chain.color_block_index >= design->block_count ||
        !design->blocks[chain.color_block_index].enabled ||
        (size_t)entry.local_index + 1U >= chain.point_count) {
        return;
    }
    const int64_t distance_squared = point_to_segment_distance_squared(
        world_x,
        world_y,
        design->points[chain.point_offset + (size_t)entry.local_index],
        design->points[chain.point_offset + (size_t)entry.local_index + 1U]
    );
    if (distance_squared < *best_distance_squared) {
        *best_distance_squared = distance_squared;
        *out_chain_index = (size_t)entry.chain_index;
        *found = true;
    }
}

bool find_nearest_chain_at_point_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    int32_t world_x,
    int32_t world_y,
    int32_t maximum_distance_units,
    size_t *out_chain_index
) {
    if (index == nullptr || !index->valid || index->cell_offsets == nullptr || index->cell_size <= 0) {
        return find_nearest_chain_at_point(design, world_x, world_y, maximum_distance_units, out_chain_index);
    }

    const int64_t maximum_distance_squared =
        (int64_t)maximum_distance_units * (int64_t)maximum_distance_units;
    int64_t best_distance_squared = maximum_distance_squared + 1LL;
    bool found = false;

    const int64_t expanded_radius =
        (int64_t)maximum_distance_units + (int64_t)index->max_cell_segment_half_span;
    int32_t clamped_radius = INT32_MAX / 4;
    if (expanded_radius < (int64_t)clamped_radius) {
        clamped_radius = (int32_t)expanded_radius;
    }

    int32_t min_col = floor_divide_int32(world_x - clamped_radius - index->origin_x, index->cell_size);
    int32_t max_col = floor_divide_int32(world_x + clamped_radius - index->origin_x, index->cell_size);
    int32_t min_row = floor_divide_int32(world_y - clamped_radius - index->origin_y, index->cell_size);
    int32_t max_row = floor_divide_int32(world_y + clamped_radius - index->origin_y, index->cell_size);
    if (min_col < 0) {
        min_col = 0;
    }
    if (max_col >= index->grid_cols) {
        max_col = index->grid_cols - 1;
    }
    if (min_row < 0) {
        min_row = 0;
    }
    if (max_row >= index->grid_rows) {
        max_row = index->grid_rows - 1;
    }

    if (index->entries != nullptr && min_col <= max_col && min_row <= max_row) {
        for (int32_t row = min_row; row <= max_row; row += 1) {
            for (int32_t col = min_col; col <= max_col; col += 1) {
                const size_t cell_index = (size_t)row * (size_t)index->grid_cols + (size_t)col;
                const uint32_t begin = index->cell_offsets[cell_index];
                const uint32_t end = index->cell_offsets[cell_index + 1U];
                for (uint32_t slot = begin; slot < end; slot += 1U) {
                    check_nearest_chain_candidate(
                        design,
                        index->entries[slot],
                        world_x,
                        world_y,
                        &best_distance_squared,
                        out_chain_index,
                        &found
                    );
                }
            }
        }
    }

    for (size_t overflow_index = 0U; overflow_index < index->overflow_count; overflow_index += 1U) {
        check_nearest_chain_candidate(
            design,
            index->overflow_entries[overflow_index],
            world_x,
            world_y,
            &best_distance_squared,
            out_chain_index,
            &found
        );
    }

    return found;
}

static bool entry_hits_selected_segment(
    const StitchDesign *design,
    SpatialSegmentEntry entry,
    const uint8_t *segment_mask,
    size_t mask_length,
    int32_t world_x,
    int32_t world_y,
    int64_t max_distance_squared
) {
    if ((size_t)entry.flat_index >= mask_length || segment_mask[entry.flat_index] == 0U) {
        return false;
    }
    if ((size_t)entry.chain_index >= design->chain_count) {
        return false;
    }
    const StitchChain chain = design->chains[entry.chain_index];
    if (chain.color_block_index >= design->block_count ||
        !design->blocks[chain.color_block_index].enabled ||
        (size_t)entry.local_index + 1U >= chain.point_count) {
        return false;
    }
    const int64_t distance_squared = point_to_segment_distance_squared(
        world_x,
        world_y,
        design->points[chain.point_offset + (size_t)entry.local_index],
        design->points[chain.point_offset + (size_t)entry.local_index + 1U]
    );
    return distance_squared <= max_distance_squared;
}

bool point_hits_selected_segment_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    const uint8_t *segment_mask,
    size_t mask_length,
    int32_t world_x,
    int32_t world_y,
    int32_t maximum_distance_units
) {
    if (design == nullptr || segment_mask == nullptr || mask_length == 0U || maximum_distance_units < 0) {
        return false;
    }
    const int64_t max_distance_squared =
        (int64_t)maximum_distance_units * (int64_t)maximum_distance_units;

    if (index == nullptr || !index->valid || index->cell_offsets == nullptr || index->cell_size <= 0) {
        size_t flat_segment = 0U;
        for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
            const StitchChain chain = design->chains[chain_index];
            if (chain.point_count < 2U) {
                continue;
            }
            const size_t chain_segments = chain.point_count - 1U;
            if (chain.color_block_index >= design->block_count ||
                !design->blocks[chain.color_block_index].enabled) {
                flat_segment += chain_segments;
                continue;
            }
            for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
                if (flat_segment + local_index < mask_length &&
                    segment_mask[flat_segment + local_index] != 0U) {
                    const int64_t distance_squared = point_to_segment_distance_squared(
                        world_x,
                        world_y,
                        design->points[chain.point_offset + local_index],
                        design->points[chain.point_offset + local_index + 1U]
                    );
                    if (distance_squared <= max_distance_squared) {
                        return true;
                    }
                }
            }
            flat_segment += chain_segments;
        }
        return false;
    }

    const int64_t expanded_radius =
        (int64_t)maximum_distance_units + (int64_t)index->max_cell_segment_half_span;
    int32_t clamped_radius = INT32_MAX / 4;
    if (expanded_radius < (int64_t)clamped_radius) {
        clamped_radius = (int32_t)expanded_radius;
    }

    int32_t min_col = floor_divide_int32(world_x - clamped_radius - index->origin_x, index->cell_size);
    int32_t max_col = floor_divide_int32(world_x + clamped_radius - index->origin_x, index->cell_size);
    int32_t min_row = floor_divide_int32(world_y - clamped_radius - index->origin_y, index->cell_size);
    int32_t max_row = floor_divide_int32(world_y + clamped_radius - index->origin_y, index->cell_size);
    if (min_col < 0) {
        min_col = 0;
    }
    if (max_col >= index->grid_cols) {
        max_col = index->grid_cols - 1;
    }
    if (min_row < 0) {
        min_row = 0;
    }
    if (max_row >= index->grid_rows) {
        max_row = index->grid_rows - 1;
    }

    if (index->entries != nullptr && min_col <= max_col && min_row <= max_row) {
        for (int32_t row = min_row; row <= max_row; row += 1) {
            for (int32_t col = min_col; col <= max_col; col += 1) {
                const size_t cell_index = (size_t)row * (size_t)index->grid_cols + (size_t)col;
                const uint32_t begin = index->cell_offsets[cell_index];
                const uint32_t end = index->cell_offsets[cell_index + 1U];
                for (uint32_t slot = begin; slot < end; slot += 1U) {
                    if (entry_hits_selected_segment(
                            design,
                            index->entries[slot],
                            segment_mask,
                            mask_length,
                            world_x,
                            world_y,
                            max_distance_squared
                        )) {
                        return true;
                    }
                }
            }
        }
    }

    for (size_t overflow_index = 0U; overflow_index < index->overflow_count; overflow_index += 1U) {
        if (entry_hits_selected_segment(
                design,
                index->overflow_entries[overflow_index],
                segment_mask,
                mask_length,
                world_x,
                world_y,
                max_distance_squared
            )) {
            return true;
        }
    }
    return false;
}

static void enqueue_spatial_neighbors_for_point(
    StitchPoint point,
    int32_t threshold,
    int64_t threshold_squared,
    size_t bucket_mask,
    const int32_t *bucket_heads,
    const SpatialVertexNode *vertex_nodes,
    uint8_t *visited_flags,
    size_t *bfs_queue,
    size_t queue_capacity,
    size_t *queue_tail
) {
    const int32_t base_cell_x = floor_divide_int32(point.position_x, threshold);
    const int32_t base_cell_y = floor_divide_int32(point.position_y, threshold);

    for (int32_t neighbor_offset = 0; neighbor_offset < 9; neighbor_offset += 1) {
        const int32_t offset_x = (neighbor_offset % 3) - 1;
        const int32_t offset_y = (neighbor_offset / 3) - 1;
        const size_t bucket_index =
            (size_t)hash_two_int32(base_cell_x + offset_x, base_cell_y + offset_y) & bucket_mask;

        int32_t node_index = bucket_heads[bucket_index];
        while (node_index >= 0) {
            const SpatialVertexNode node = vertex_nodes[node_index];
            node_index = node.next_node_index;
            if (node.local_chain_index >= queue_capacity ||
                visited_flags[node.local_chain_index] != 0U) {
                continue;
            }
            const int64_t difference_x = (int64_t)node.position_x - (int64_t)point.position_x;
            const int64_t difference_y = (int64_t)node.position_y - (int64_t)point.position_y;
            if (difference_x * difference_x + difference_y * difference_y <= threshold_squared) {
                visited_flags[node.local_chain_index] = 1U;
                if (*queue_tail < queue_capacity) {
                    bfs_queue[*queue_tail] = node.local_chain_index;
                    *queue_tail += 1U;
                }
            }
        }
    }
}

/* Iterative spatial-hash BFS finding connected same-color chains within pitch * 1.25. */
size_t select_connected_element_in_mask(
    const StitchDesign *design,
    CrossGridInfo grid,
    size_t seed_chain_index,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode
) {
    size_t selected_segments = 0U;
    size_t *same_color_chains = nullptr;
    size_t *chain_segment_offsets = nullptr;
    uint8_t *visited_flags = nullptr;
    size_t *bfs_queue = nullptr;
    int32_t *bucket_heads = nullptr;
    SpatialVertexNode *vertex_nodes = nullptr;

    if (seed_chain_index >= design->chain_count) {
        return 0U;
    }
    const size_t seed_block_index = design->chains[seed_chain_index].color_block_index;
    if (seed_block_index >= design->block_count || !design->blocks[seed_block_index].enabled) {
        return 0U;
    }
    const uint8_t target_janome_index = design->blocks[seed_block_index].janome_color_index;

    int32_t threshold = (int32_t)llround((double)grid.cross_pitch_units * 1.25);
    if (threshold < 12) {
        threshold = 12;
    }
    const int64_t threshold_squared = (int64_t)threshold * (int64_t)threshold;

    size_t chain_offset_bytes = 0U;
    if (ckd_mul(&chain_offset_bytes, design->chain_count, sizeof(size_t))) {
        goto cleanup;
    }
    chain_segment_offsets = (size_t *)malloc(chain_offset_bytes);
    same_color_chains = (size_t *)malloc(chain_offset_bytes);
    if (chain_segment_offsets == nullptr || same_color_chains == nullptr) {
        goto cleanup;
    }

    size_t running_segment = 0U;
    size_t candidate_chain_count = 0U;
    size_t seed_local_index = SIZE_MAX;
    size_t total_candidate_vertices = 0U;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        chain_segment_offsets[chain_index] = running_segment;
        if (chain.point_count >= 2U) {
            running_segment += chain.point_count - 1U;
        } else {
            continue;
        }
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled) {
            continue;
        }
        if (design->blocks[chain.color_block_index].janome_color_index == target_janome_index) {
            if (chain_index == seed_chain_index) {
                seed_local_index = candidate_chain_count;
            }
            same_color_chains[candidate_chain_count] = chain_index;
            candidate_chain_count += 1U;
            if (ckd_add(&total_candidate_vertices, total_candidate_vertices, chain.point_count)) {
                goto cleanup;
            }
        }
    }

    if (seed_local_index == SIZE_MAX || candidate_chain_count == 0U || total_candidate_vertices == 0U) {
        goto cleanup;
    }

    const size_t bucket_count = compute_power_of_two_buckets(total_candidate_vertices, 1048576U);
    const size_t bucket_mask = bucket_count - 1U;

    size_t queue_bytes = 0U;
    size_t bucket_bytes = 0U;
    size_t node_bytes = 0U;
    if (ckd_mul(&queue_bytes, candidate_chain_count, sizeof(size_t)) ||
        ckd_mul(&bucket_bytes, bucket_count, sizeof(int32_t)) ||
        ckd_mul(&node_bytes, total_candidate_vertices, sizeof(SpatialVertexNode))) {
        goto cleanup;
    }

    visited_flags = (uint8_t *)calloc(candidate_chain_count, sizeof(uint8_t));
    bfs_queue = (size_t *)malloc(queue_bytes);
    bucket_heads = (int32_t *)malloc(bucket_bytes);
    vertex_nodes = (SpatialVertexNode *)malloc(node_bytes);
    if (visited_flags == nullptr || bfs_queue == nullptr || bucket_heads == nullptr || vertex_nodes == nullptr) {
        goto cleanup;
    }

    for (size_t bucket_index = 0U; bucket_index < bucket_count; bucket_index += 1U) {
        bucket_heads[bucket_index] = -1;
    }

    size_t node_write_index = 0U;
    for (size_t local_chain = 0U; local_chain < candidate_chain_count; local_chain += 1U) {
        const StitchChain chain = design->chains[same_color_chains[local_chain]];
        for (size_t local_point_index = 0U; local_point_index < chain.point_count; local_point_index += 1U) {
            const StitchPoint point = design->points[chain.point_offset + local_point_index];
            const int32_t cell_x = floor_divide_int32(point.position_x, threshold);
            const int32_t cell_y = floor_divide_int32(point.position_y, threshold);
            const size_t bucket_index = (size_t)hash_two_int32(cell_x, cell_y) & bucket_mask;

            vertex_nodes[node_write_index].position_x = point.position_x;
            vertex_nodes[node_write_index].position_y = point.position_y;
            vertex_nodes[node_write_index].local_chain_index = local_chain;
            vertex_nodes[node_write_index].next_node_index = bucket_heads[bucket_index];
            bucket_heads[bucket_index] = (int32_t)node_write_index;
            node_write_index += 1U;
        }
    }

    size_t queue_head = 0U;
    size_t queue_tail = 0U;
    visited_flags[seed_local_index] = 1U;
    bfs_queue[queue_tail] = seed_local_index;
    queue_tail += 1U;

    while (queue_head < queue_tail && queue_head < candidate_chain_count) {
        const size_t current_local = bfs_queue[queue_head];
        queue_head += 1U;
        const StitchChain current_chain = design->chains[same_color_chains[current_local]];

        for (size_t local_point_index = 0U; local_point_index < current_chain.point_count; local_point_index += 1U) {
            enqueue_spatial_neighbors_for_point(
                design->points[current_chain.point_offset + local_point_index],
                threshold,
                threshold_squared,
                bucket_mask,
                bucket_heads,
                vertex_nodes,
                visited_flags,
                bfs_queue,
                candidate_chain_count,
                &queue_tail
            );
        }
    }

    uint8_t target_mask_value = 1U;
    if (toggle_mode) {
        const size_t seed_segment_offset = chain_segment_offsets[seed_chain_index];
        if (seed_segment_offset < mask_length && segment_mask[seed_segment_offset] != 0U) {
            target_mask_value = 0U;
        }
    }

    for (size_t queue_index = 0U;
         queue_index < queue_tail && queue_index < candidate_chain_count;
         queue_index += 1U) {
        const size_t local_chain = bfs_queue[queue_index];
        if (local_chain >= candidate_chain_count) {
            continue;
        }
        const size_t chain_index = same_color_chains[local_chain];
        if (chain_index >= design->chain_count) {
            continue;
        }
        const size_t segment_offset = chain_segment_offsets[chain_index];
        const size_t segment_count = design->chains[chain_index].point_count - 1U;
        for (size_t local_segment_index = 0U; local_segment_index < segment_count; local_segment_index += 1U) {
            if (segment_offset + local_segment_index < mask_length) {
                segment_mask[segment_offset + local_segment_index] = target_mask_value;
                selected_segments += 1U;
            }
        }
    }

cleanup:
    free(vertex_nodes);
    free(bucket_heads);
    free(bfs_queue);
    free(visited_flags);
    free(same_color_chains);
    free(chain_segment_offsets);
    return selected_segments;
}

size_t select_connected_element_in_mask_indexed(
    const StitchDesign *design,
    const DesignSpatialIndex *index,
    size_t seed_chain_index,
    uint8_t *segment_mask,
    size_t mask_length,
    bool toggle_mode
) {
    if (index == nullptr || !index->valid ||
        index->chain_component_id == nullptr ||
        index->component_chain_offsets == nullptr ||
        index->component_chains == nullptr ||
        index->chain_segment_offsets == nullptr ||
        seed_chain_index >= index->chain_count ||
        seed_chain_index >= design->chain_count) {
        CrossGridInfo fallback_grid = {};
        fallback_grid.cross_pitch_units = DEFAULT_CROSS_PITCH_UNITS;
        if (index != nullptr && index->component_pitch_units >= MIN_CROSS_PITCH_UNITS) {
            fallback_grid.cross_pitch_units = index->component_pitch_units;
        }
        return select_connected_element_in_mask(
            design,
            fallback_grid,
            seed_chain_index,
            segment_mask,
            mask_length,
            toggle_mode
        );
    }

    const size_t component_id = index->chain_component_id[seed_chain_index];
    if (component_id >= index->component_count) {
        return 0U;
    }

    uint8_t target_mask_value = 1U;
    if (toggle_mode) {
        const size_t seed_offset = index->chain_segment_offsets[seed_chain_index];
        if (seed_offset < mask_length && segment_mask[seed_offset] != 0U) {
            target_mask_value = 0U;
        }
    }

    const size_t begin = index->component_chain_offsets[component_id];
    const size_t end = index->component_chain_offsets[component_id + 1U];
    size_t selected_segments = 0U;

    for (size_t slot = begin; slot < end && slot < index->chain_count; slot += 1U) {
        const size_t chain_index = index->component_chains[slot];
        if (chain_index >= design->chain_count) {
            continue;
        }
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t segment_offset = index->chain_segment_offsets[chain_index];
        const size_t segment_count = chain.point_count - 1U;
        for (size_t local_segment = 0U; local_segment < segment_count; local_segment += 1U) {
            if (segment_offset + local_segment < mask_length) {
                segment_mask[segment_offset + local_segment] = target_mask_value;
                selected_segments += 1U;
            }
        }
    }
    return selected_segments;
}

bool delete_masked_segments(
    const StitchDesign *source,
    int32_t cross_pitch_units,
    const uint8_t *segment_mask,
    size_t mask_length,
    StitchDesign *result
) {
    bool succeeded = false;
    init_stitch_design(result);

    int32_t pitch = cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }

    if (source->block_count > 0U) {
        size_t block_bytes = 0U;
        if (ckd_mul(&block_bytes, source->block_count, sizeof(ColorBlock)) ||
            !design_reserve_blocks(result, source->block_count)) {
            goto cleanup;
        }
        memcpy(result->blocks, source->blocks, block_bytes);
        result->block_count = source->block_count;
    }

    size_t reserve_points = 0U;
    size_t reserve_chains = 0U;
    if (ckd_add(&reserve_points, source->point_count, (size_t)512U) ||
        ckd_add(&reserve_chains, source->chain_count, (size_t)64U) ||
        !design_reserve_points(result, reserve_points) ||
        !design_reserve_chains(result, reserve_chains)) {
        goto cleanup;
    }

    size_t flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < source->chain_count; chain_index += 1U) {
        const StitchChain chain = source->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t total_segments = chain.point_count - 1U;
        const StitchPoint *chain_points = &source->points[chain.point_offset];
        size_t local_segment = 0U;

        while (local_segment < total_segments) {
            while (local_segment < total_segments &&
                   flat_segment_index + local_segment < mask_length &&
                   segment_mask[flat_segment_index + local_segment] != 0U) {
                local_segment += 1U;
            }
            if (local_segment >= total_segments) {
                break;
            }

            const size_t run_start = local_segment;
            while (local_segment < total_segments &&
                   (flat_segment_index + local_segment >= mask_length ||
                    segment_mask[flat_segment_index + local_segment] == 0U)) {
                local_segment += 1U;
            }

            const size_t run_length = local_segment - run_start;
            const bool cut_at_start = (run_start > 0U);
            const bool cut_at_end = (local_segment < total_segments);
            if ((cut_at_start || cut_at_end) &&
                run_is_cut_artifact(chain_points, run_start, run_length, pitch)) {
                continue;
            }

            if (!append_locked_subchain(
                    result,
                    chain_points,
                    run_start,
                    run_length + 1U,
                    chain.color_block_index,
                    cut_at_start,
                    cut_at_end
                )) {
                goto cleanup;
            }
            if (result->chain_count > 0U) {
                if (!cut_at_start && chain.start_was_cut) {
                    result->chains[result->chain_count - 1U].start_was_cut = true;
                }
                if (!cut_at_end && chain.end_was_cut) {
                    result->chains[result->chain_count - 1U].end_was_cut = true;
                }
            }
        }

        flat_segment_index += total_segments;
    }

    if (!compact_non_empty_blocks(result)) {
        goto cleanup;
    }
    recompute_design_bounds(result);
    succeeded = true;

cleanup:
    if (!succeeded) {
        free_stitch_design(result);
    }
    return succeeded;
}

bool recolor_masked_segments(
    const StitchDesign *source,
    const uint8_t *segment_mask,
    size_t mask_length,
    uint8_t new_janome_index,
    StitchDesign *result
) {
    bool succeeded = false;
    init_stitch_design(result);

    if (new_janome_index == 0U || new_janome_index >= JANOME_PALETTE_COUNT) {
        new_janome_index = 1U;
    }

    if (source->block_count > 0U) {
        size_t reserve_blocks = 0U;
        size_t block_bytes = 0U;
        if (ckd_add(&reserve_blocks, source->block_count, (size_t)1U) ||
            ckd_mul(&block_bytes, source->block_count, sizeof(ColorBlock)) ||
            !design_reserve_blocks(result, reserve_blocks)) {
            goto cleanup;
        }
        memcpy(result->blocks, source->blocks, block_bytes);
        result->block_count = source->block_count;
    }

    size_t target_block_index = SIZE_MAX;
    for (size_t block_index = 0U; block_index < result->block_count; block_index += 1U) {
        if (result->blocks[block_index].enabled &&
            result->blocks[block_index].janome_color_index == new_janome_index) {
            target_block_index = block_index;
            break;
        }
    }
    if (target_block_index == SIZE_MAX) {
        if (!design_append_block(
                result,
                janome_palette[new_janome_index],
                new_janome_index,
                true,
                &target_block_index
            )) {
            goto cleanup;
        }
    }

    size_t reserve_points = 0U;
    size_t reserve_chains = 0U;
    if (ckd_add(&reserve_points, source->point_count, (size_t)1024U) ||
        ckd_add(&reserve_chains, source->chain_count, (size_t)128U) ||
        !design_reserve_points(result, reserve_points) ||
        !design_reserve_chains(result, reserve_chains)) {
        goto cleanup;
    }

    size_t flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < source->chain_count; chain_index += 1U) {
        const StitchChain chain = source->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t total_segments = chain.point_count - 1U;
        const StitchPoint *chain_points = &source->points[chain.point_offset];
        size_t local_segment = 0U;

        while (local_segment < total_segments) {
            bool is_selected = false;
            if (flat_segment_index + local_segment < mask_length &&
                segment_mask[flat_segment_index + local_segment] != 0U) {
                is_selected = true;
            }
            const size_t run_start = local_segment;
            while (local_segment < total_segments) {
                bool next_selected = false;
                if (flat_segment_index + local_segment < mask_length &&
                    segment_mask[flat_segment_index + local_segment] != 0U) {
                    next_selected = true;
                }
                if (next_selected != is_selected) {
                    break;
                }
                local_segment += 1U;
            }

            const size_t run_length = local_segment - run_start;
            const bool cut_at_start = (run_start > 0U);
            const bool cut_at_end = (local_segment < total_segments);
            size_t destination_block = chain.color_block_index;
            if (is_selected) {
                destination_block = target_block_index;
            }

            if (!append_locked_subchain(
                    result,
                    chain_points,
                    run_start,
                    run_length + 1U,
                    destination_block,
                    cut_at_start,
                    cut_at_end
                )) {
                goto cleanup;
            }
        }
        flat_segment_index += total_segments;
    }

    if (!compact_non_empty_blocks(result)) {
        goto cleanup;
    }
    recompute_design_bounds(result);
    succeeded = true;

cleanup:
    if (!succeeded) {
        free_stitch_design(result);
    }
    return succeeded;
}

bool shift_masked_segments(
    const StitchDesign *source,
    const uint8_t *segment_mask,
    size_t mask_length,
    int32_t delta_x,
    int32_t delta_y,
    StitchDesign *result,
    uint8_t **updated_mask_out,
    size_t *updated_mask_length_out
) {
    bool succeeded = false;
    uint8_t *chain_is_selected = nullptr;
    size_t chain_flag_capacity = 0U;
    uint8_t *next_mask = nullptr;
    init_stitch_design(result);

    if (source->block_count > 0U) {
        size_t block_bytes = 0U;
        if (ckd_mul(&block_bytes, source->block_count, sizeof(ColorBlock)) ||
            !design_reserve_blocks(result, source->block_count)) {
            goto cleanup;
        }
        memcpy(result->blocks, source->blocks, block_bytes);
        result->block_count = source->block_count;
    }

    size_t reserve_points = 0U;
    size_t reserve_chains = 0U;
    if (ckd_add(&reserve_points, source->point_count, (size_t)512U) ||
        ckd_add(&reserve_chains, source->chain_count, (size_t)64U) ||
        !design_reserve_points(result, reserve_points) ||
        !design_reserve_chains(result, reserve_chains)) {
        goto cleanup;
    }

    size_t flat_segment_index = 0U;
    for (size_t chain_index = 0U; chain_index < source->chain_count; chain_index += 1U) {
        const StitchChain chain = source->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t total_segments = chain.point_count - 1U;
        const StitchPoint *chain_points = &source->points[chain.point_offset];
        size_t local_segment = 0U;

        while (local_segment < total_segments) {
            bool is_selected = false;
            if (flat_segment_index + local_segment < mask_length &&
                segment_mask[flat_segment_index + local_segment] != 0U) {
                is_selected = true;
            }
            const size_t run_start = local_segment;
            while (local_segment < total_segments) {
                bool next_selected = false;
                if (flat_segment_index + local_segment < mask_length &&
                    segment_mask[flat_segment_index + local_segment] != 0U) {
                    next_selected = true;
                }
                if (next_selected != is_selected) {
                    break;
                }
                local_segment += 1U;
            }

            const size_t run_length = local_segment - run_start;
            const bool cut_at_start = (run_start > 0U);
            const bool cut_at_end = (local_segment < total_segments);
            const size_t before_points = result->point_count;

            if (!append_locked_subchain(
                    result,
                    chain_points,
                    run_start,
                    run_length + 1U,
                    chain.color_block_index,
                    cut_at_start,
                    cut_at_end
                )) {
                goto cleanup;
            }
            if (result->chain_count > 0U) {
                if (!cut_at_start && chain.start_was_cut) {
                    result->chains[result->chain_count - 1U].start_was_cut = true;
                }
                if (!cut_at_end && chain.end_was_cut) {
                    result->chains[result->chain_count - 1U].end_was_cut = true;
                }
            }

            if (result->chain_count > chain_flag_capacity) {
                size_t next_capacity = chain_flag_capacity;
                if (next_capacity < 64U) {
                    next_capacity = 64U;
                }
                while (next_capacity < result->chain_count) {
                    size_t doubled_capacity = 0U;
                    if (ckd_mul(&doubled_capacity, next_capacity, (size_t)2U)) {
                        next_capacity = result->chain_count;
                        break;
                    }
                    next_capacity = doubled_capacity;
                }
                uint8_t *grown_flags = (uint8_t *)realloc(chain_is_selected, next_capacity);
                if (grown_flags == nullptr) {
                    goto cleanup;
                }
                chain_is_selected = grown_flags;
                chain_flag_capacity = next_capacity;
            }
            if (result->chain_count == 0U || chain_is_selected == nullptr) {
                goto cleanup;
            }
            if (is_selected) {
                chain_is_selected[result->chain_count - 1U] = 1U;
            } else {
                chain_is_selected[result->chain_count - 1U] = 0U;
            }

            if (is_selected) {
                for (size_t point_index = before_points; point_index < result->point_count; point_index += 1U) {
                    const int64_t next_x =
                        (int64_t)result->points[point_index].position_x + (int64_t)delta_x;
                    const int64_t next_y =
                        (int64_t)result->points[point_index].position_y + (int64_t)delta_y;
                    if (next_x < -MAX_COORDINATE_MAGNITUDE || next_x > MAX_COORDINATE_MAGNITUDE ||
                        next_y < -MAX_COORDINATE_MAGNITUDE || next_y > MAX_COORDINATE_MAGNITUDE) {
                        goto cleanup;
                    }
                    result->points[point_index].position_x = (int32_t)next_x;
                    result->points[point_index].position_y = (int32_t)next_y;
                }
            }
        }
        flat_segment_index += total_segments;
    }

    if (updated_mask_out != nullptr && updated_mask_length_out != nullptr) {
        const size_t result_segments = count_design_segments(result);
        if (result_segments > 0U) {
            next_mask = (uint8_t *)calloc(result_segments, sizeof(uint8_t));
            if (next_mask == nullptr) {
                goto cleanup;
            }
            size_t write_segment = 0U;
            for (size_t chain_index = 0U; chain_index < result->chain_count; chain_index += 1U) {
                const size_t chain_segments = result->chains[chain_index].point_count - 1U;
                if (chain_is_selected != nullptr &&
                    chain_index < chain_flag_capacity &&
                    chain_is_selected[chain_index] != 0U) {
                    memset(next_mask + write_segment, 1, chain_segments);
                }
                write_segment += chain_segments;
            }
        }
        *updated_mask_out = next_mask;
        *updated_mask_length_out = result_segments;
        next_mask = nullptr;
    }

    recompute_design_bounds(result);
    succeeded = true;

cleanup:
    free(next_mask);
    free(chain_is_selected);
    if (!succeeded) {
        free_stitch_design(result);
    }
    return succeeded;
}

bool move_color_block_order(StitchDesign *design, size_t block_index, int32_t direction) {
    if (design->block_count < 2U || block_index >= design->block_count) {
        return false;
    }
    if (direction < 0 && block_index == 0U) {
        return false;
    }
    if (direction > 0 && block_index + 1U >= design->block_count) {
        return false;
    }

    size_t swap_index = block_index + 1U;
    if (direction < 0) {
        swap_index = block_index - 1U;
    }

    const ColorBlock saved_block = design->blocks[block_index];
    design->blocks[block_index] = design->blocks[swap_index];
    design->blocks[swap_index] = saved_block;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        if (design->chains[chain_index].color_block_index == block_index) {
            design->chains[chain_index].color_block_index = swap_index;
        } else if (design->chains[chain_index].color_block_index == swap_index) {
            design->chains[chain_index].color_block_index = block_index;
        }
    }

    return sort_chains_by_color_block(design);
}

bool remove_color_block_at(StitchDesign *design, size_t target_block_index) {
    if (target_block_index >= design->block_count) {
        return false;
    }

    size_t write_chain_index = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        if (design->chains[chain_index].color_block_index != target_block_index) {
            StitchChain moved = design->chains[chain_index];
            if (moved.color_block_index > target_block_index) {
                moved.color_block_index -= 1U;
            }
            design->chains[write_chain_index] = moved;
            write_chain_index += 1U;
        }
    }
    design->chain_count = write_chain_index;

    for (size_t block_index = target_block_index + 1U;
         block_index < design->block_count;
         block_index += 1U) {
        design->blocks[block_index - 1U] = design->blocks[block_index];
    }
    design->block_count -= 1U;

    if (!compact_design_points(design)) {
        return false;
    }
    recompute_design_bounds(design);
    return true;
}

bool merge_duplicate_color_blocks(StitchDesign *design) {
    bool succeeded = false;
    size_t *block_remap = nullptr;

    if (design->block_count < 2U) {
        return true;
    }

    const size_t original_block_count = design->block_count;
    size_t first_block_for_janome[JANOME_PALETTE_COUNT] = {};
    for (size_t palette_index = 0U; palette_index < JANOME_PALETTE_COUNT; palette_index += 1U) {
        first_block_for_janome[palette_index] = SIZE_MAX;
    }

    size_t remap_bytes = 0U;
    if (ckd_mul(&remap_bytes, original_block_count, sizeof(size_t))) {
        goto cleanup;
    }
    block_remap = (size_t *)malloc(remap_bytes);
    if (block_remap == nullptr) {
        goto cleanup;
    }

    size_t merged_block_count = 0U;
    for (size_t block_index = 0U; block_index < original_block_count; block_index += 1U) {
        uint8_t janome_index = design->blocks[block_index].janome_color_index;
        if (janome_index >= JANOME_PALETTE_COUNT) {
            janome_index = 1U;
        }
        if (first_block_for_janome[janome_index] == SIZE_MAX) {
            first_block_for_janome[janome_index] = merged_block_count;
            design->blocks[merged_block_count] = design->blocks[block_index];
            block_remap[block_index] = merged_block_count;
            merged_block_count += 1U;
        } else {
            const size_t target = first_block_for_janome[janome_index];
            if (design->blocks[block_index].enabled) {
                design->blocks[target].enabled = true;
            }
            block_remap[block_index] = target;
        }
    }
    design->block_count = merged_block_count;

    size_t kept_chains = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index < original_block_count) {
            chain.color_block_index = block_remap[chain.color_block_index];
            design->chains[kept_chains] = chain;
            kept_chains += 1U;
        }
    }
    design->chain_count = kept_chains;

    if (!sort_chains_by_color_block(design) || !compact_design_points(design)) {
        goto cleanup;
    }
    recompute_design_bounds(design);
    succeeded = true;

cleanup:
    free(block_remap);
    return succeeded;
}

static bool append_point_avoiding_micro(
    StitchDesign *destination,
    int32_t position_x,
    int32_t position_y,
    bool filter_micro
) {
    constexpr int64_t MIN_SAFE_DIST_SQ =
        (int64_t)MIN_SAFE_STITCH_UNITS * (int64_t)MIN_SAFE_STITCH_UNITS;

    if (destination->point_count > 0U) {
        const StitchPoint previous = destination->points[destination->point_count - 1U];
        if (previous.position_x == position_x && previous.position_y == position_y) {
            return true;
        }
        if (filter_micro) {
            const StitchPoint candidate = {
                .position_x = position_x,
                .position_y = position_y
            };
            if (point_distance_squared_i64(previous, candidate) < MIN_SAFE_DIST_SQ) {
                return true;
            }
        }
    }
    return design_append_point(destination, position_x, position_y);
}

static bool point_is_in_cell_box(
    StitchPoint point,
    int32_t cell_x,
    int32_t cell_y,
    int32_t pitch,
    int32_t tolerance
) {
    return point.position_x >= cell_x - tolerance &&
           point.position_x <= cell_x + pitch + tolerance &&
           point.position_y >= cell_y - tolerance &&
           point.position_y <= cell_y + pitch + tolerance;
}

static bool append_cell_bridge_waypoint(
    StitchDesign *destination,
    StitchPoint from_point,
    int32_t from_col,
    int32_t from_row,
    StitchPoint target_point,
    int32_t to_col,
    int32_t to_row,
    CrossGridInfo grid
) {
    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    const int32_t from_x = grid.grid_origin_x + from_col * pitch;
    const int32_t from_y = grid.grid_origin_y + from_row * pitch;
    const int32_t to_x = grid.grid_origin_x + to_col * pitch;
    const int32_t to_y = grid.grid_origin_y + to_row * pitch;

    if (point_is_in_cell_box(from_point, to_x, to_y, pitch, 2) ||
        point_is_in_cell_box(target_point, from_x, from_y, pitch, 2)) {
        return true;
    }

    const StitchPoint to_corners[4] = {
        {to_x, to_y},
        {to_x + pitch, to_y},
        {to_x, to_y + pitch},
        {to_x + pitch, to_y + pitch}
    };

    bool found_shared = false;
    StitchPoint best_shared = {};
    int64_t best_cost = INT64_MAX;
    for (size_t corner_index = 0U; corner_index < 4U; corner_index += 1U) {
        if (!point_is_in_cell_box(to_corners[corner_index], from_x, from_y, pitch, 2)) {
            continue;
        }
        const int64_t cost =
            point_distance_squared_i64(from_point, to_corners[corner_index]) +
            point_distance_squared_i64(to_corners[corner_index], target_point);
        if (cost < best_cost) {
            best_cost = cost;
            best_shared = to_corners[corner_index];
            found_shared = true;
        }
    }

    if (!found_shared) {
        return true;
    }
    return append_point_avoiding_micro(destination, best_shared.position_x, best_shared.position_y, true);
}

static void select_cross_leg_orientation(
    int32_t cell_x,
    int32_t cell_y,
    CrossGridInfo profile,
    bool has_entry_hint,
    StitchPoint entry_hint,
    bool has_exit_hint,
    StitchPoint exit_hint,
    StitchPoint *bottom_start_out,
    StitchPoint *bottom_end_out,
    StitchPoint *top_start_out,
    StitchPoint *top_end_out,
    StitchPoint *exit_point_out
) {
    int32_t pitch = profile.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    int32_t passes = profile.cross_passes;
    if (passes < MIN_CROSS_PASSES) {
        passes = MIN_CROSS_PASSES;
    }
    if (passes > MAX_CROSS_PASSES) {
        passes = MAX_CROSS_PASSES;
    }

    const StitchPoint top_left = {cell_x, cell_y};
    const StitchPoint top_right = {cell_x + pitch, cell_y};
    const StitchPoint bottom_left = {cell_x, cell_y + pitch};
    const StitchPoint bottom_right = {cell_x + pitch, cell_y + pitch};

    StitchPoint bottom_a = bottom_left;
    StitchPoint bottom_b = top_right;
    StitchPoint top_a = top_left;
    StitchPoint top_b = bottom_right;
    if (profile.top_diagonal == CROSS_TOP_SLASH) {
        bottom_a = top_left;
        bottom_b = bottom_right;
        top_a = bottom_left;
        top_b = top_right;
    }

    bool have_best = false;
    int64_t best_entry_dist = INT64_MAX;
    int64_t best_exit_dist = INT64_MAX;
    int32_t best_tie_penalty = INT32_MAX;

    StitchPoint chosen_b_start = bottom_a;
    StitchPoint chosen_b_end = bottom_b;
    StitchPoint chosen_t_start = top_a;
    StitchPoint chosen_t_end = top_b;
    StitchPoint chosen_exit = top_b;

    for (int32_t bottom_flip = 0; bottom_flip < 2; bottom_flip += 1) {
        StitchPoint cand_b_start = bottom_a;
        StitchPoint cand_b_end = bottom_b;
        if (bottom_flip != 0) {
            cand_b_start = bottom_b;
            cand_b_end = bottom_a;
        }
        for (int32_t top_flip = 0; top_flip < 2; top_flip += 1) {
            StitchPoint cand_t_start = top_a;
            StitchPoint cand_t_end = top_b;
            if (top_flip != 0) {
                cand_t_start = top_b;
                cand_t_end = top_a;
            }
            StitchPoint cand_exit = cand_t_start;
            if (profile.cross_style == CROSS_STYLE_LAYERED || (passes % 2) != 0) {
                cand_exit = cand_t_end;
            }

            int64_t entry_dist = 0LL;
            if (has_entry_hint) {
                entry_dist = point_distance_squared_i64(entry_hint, cand_b_start);
            }
            int64_t exit_dist = 0LL;
            if (has_exit_hint) {
                exit_dist = point_distance_squared_i64(cand_exit, exit_hint);
            }

            /* Break ties by exiting on the opposite horizontal edge for zero-distance row handoff. */
            int32_t tie_penalty = 0;
            if (cand_exit.position_x == cand_b_start.position_x) {
                tie_penalty += 2;
            }
            if (!has_entry_hint && bottom_flip != 0) {
                tie_penalty += 1;
            }

            bool is_better = !have_best;
            if (!is_better && entry_dist < best_entry_dist) {
                is_better = true;
            } else if (!is_better && entry_dist == best_entry_dist) {
                if (exit_dist < best_exit_dist) {
                    is_better = true;
                } else if (exit_dist == best_exit_dist && tie_penalty < best_tie_penalty) {
                    is_better = true;
                }
            }

            if (is_better) {
                have_best = true;
                best_entry_dist = entry_dist;
                best_exit_dist = exit_dist;
                best_tie_penalty = tie_penalty;
                chosen_b_start = cand_b_start;
                chosen_b_end = cand_b_end;
                chosen_t_start = cand_t_start;
                chosen_t_end = cand_t_end;
                chosen_exit = cand_exit;
            }
        }
    }

    *bottom_start_out = chosen_b_start;
    *bottom_end_out = chosen_b_end;
    *top_start_out = chosen_t_start;
    *top_end_out = chosen_t_end;
    if (exit_point_out != nullptr) {
        *exit_point_out = chosen_exit;
    }
}

static bool append_cross_cell_stitches_styled(
    StitchDesign *design,
    int32_t cell_x,
    int32_t cell_y,
    CrossGridInfo profile,
    bool has_entry_hint,
    StitchPoint entry_hint,
    bool has_exit_hint,
    StitchPoint exit_hint
) {
    int32_t pitch = profile.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    int32_t passes = profile.cross_passes;
    if (passes < MIN_CROSS_PASSES) {
        passes = MIN_CROSS_PASSES;
    }
    if (passes > MAX_CROSS_PASSES) {
        passes = MAX_CROSS_PASSES;
    }
    profile.cross_pitch_units = pitch;
    profile.cross_passes = passes;

    StitchPoint bottom_start = {};
    StitchPoint bottom_end = {};
    StitchPoint top_start = {};
    StitchPoint top_end = {};
    select_cross_leg_orientation(
        cell_x,
        cell_y,
        profile,
        has_entry_hint,
        entry_hint,
        has_exit_hint,
        exit_hint,
        &bottom_start,
        &bottom_end,
        &top_start,
        &top_end,
        nullptr
    );

    if (!append_point_avoiding_micro(design, bottom_start.position_x, bottom_start.position_y, true)) {
        return false;
    }

    if (profile.cross_style == CROSS_STYLE_LAYERED) {
        for (int32_t pass_index = 0; pass_index < passes; pass_index += 1) {
            if (pass_index > 0 &&
                !design_append_point(design, bottom_start.position_x, bottom_start.position_y)) {
                return false;
            }
            if (!design_append_point(design, bottom_end.position_x, bottom_end.position_y) ||
                !design_append_point(design, top_start.position_x, top_start.position_y) ||
                !design_append_point(design, top_end.position_x, top_end.position_y)) {
                return false;
            }
        }
        return true;
    }

    for (int32_t pass_index = 0; pass_index < passes; pass_index += 1) {
        if ((pass_index % 2) == 0) {
            if (!design_append_point(design, bottom_end.position_x, bottom_end.position_y)) {
                return false;
            }
        } else {
            if (!design_append_point(design, bottom_start.position_x, bottom_start.position_y)) {
                return false;
            }
        }
    }

    if (profile.cross_style == CROSS_STYLE_CENTER) {
        const int32_t center_x = cell_x + pitch / 2;
        const int32_t center_y = cell_y + pitch / 2;
        if (!design_append_point(design, center_x, center_y)) {
            return false;
        }
    }
    if (!design_append_point(design, top_start.position_x, top_start.position_y)) {
        return false;
    }

    for (int32_t pass_index = 0; pass_index < passes; pass_index += 1) {
        if ((pass_index % 2) == 0) {
            if (!design_append_point(design, top_end.position_x, top_end.position_y)) {
                return false;
            }
        } else {
            if (!design_append_point(design, top_start.position_x, top_start.position_y)) {
                return false;
            }
        }
    }
    return true;
}

static bool cell_has_cross_in_block(
    const StitchDesign *design,
    CrossGridInfo grid,
    int32_t cell_column,
    int32_t cell_row,
    size_t color_block_index
) {
    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    grid.cross_pitch_units = pitch;

    bool has_slash = false;
    bool has_backslash = false;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index != color_block_index || chain.point_count < 2U) {
            continue;
        }
        const StitchPoint *pts = &design->points[chain.point_offset];
        for (size_t local_index = 0U; local_index + 1U < chain.point_count; local_index += 1U) {
            const StitchPoint first_point = pts[local_index];
            StitchPoint second_point = pts[local_index + 1U];
            int32_t seg_pitch = 0;
            bool is_diag = measure_diagonal_pitch(first_point, second_point, &seg_pitch);
            if (!is_diag && local_index + 2U < chain.point_count) {
                second_point = pts[local_index + 2U];
                is_diag = measure_paired_half_diagonal_pitch(
                    first_point,
                    pts[local_index + 1U],
                    second_point,
                    &seg_pitch
                );
                if (is_diag) {
                    local_index += 1U;
                }
            }
            if (!is_diag) {
                continue;
            }
            int32_t pitch_error = seg_pitch - pitch;
            if (pitch_error < 0) {
                pitch_error = -pitch_error;
            }
            if (pitch_error > 2) {
                continue;
            }
            const int32_t mid_x =
                (int32_t)(((int64_t)first_point.position_x + (int64_t)second_point.position_x) / 2LL);
            const int32_t mid_y =
                (int32_t)(((int64_t)first_point.position_y + (int64_t)second_point.position_y) / 2LL);
            int32_t seg_col = 0;
            int32_t seg_row = 0;
            world_to_grid_cell(mid_x, mid_y, grid, &seg_col, &seg_row);
            if (seg_col != cell_column || seg_row != cell_row) {
                continue;
            }
            if (diagonal_slope_code(first_point, second_point) == 1U) {
                has_slash = true;
            } else {
                has_backslash = true;
            }
            if (has_slash && has_backslash) {
                return true;
            }
        }
    }
    return false;
}

static bool cells_are_8_connected(
    int32_t col_a,
    int32_t row_a,
    int32_t col_b,
    int32_t row_b
) {
    int64_t delta_col = (int64_t)col_a - (int64_t)col_b;
    if (delta_col < 0LL) {
        delta_col = -delta_col;
    }
    int64_t delta_row = (int64_t)row_a - (int64_t)row_b;
    if (delta_row < 0LL) {
        delta_row = -delta_row;
    }
    return delta_col <= 1LL && delta_row <= 1LL && !(delta_col == 0LL && delta_row == 0LL);
}

static bool find_chain_end_cross_cell(
    const StitchPoint *pts,
    size_t body_start,
    size_t body_end,
    bool from_tail,
    CrossGridInfo grid,
    int32_t *col_out,
    int32_t *row_out
) {
    if (body_end <= body_start + 1U) {
        return false;
    }
    const size_t body_segments = body_end - body_start - 1U;
    size_t probe_limit = 8U;
    if (body_segments < probe_limit) {
        probe_limit = body_segments;
    }
    const int32_t pitch = grid.cross_pitch_units;

    for (size_t step = 0U; step < probe_limit; step += 1U) {
        size_t seg_index = body_start + step;
        if (from_tail) {
            seg_index = body_end - 2U - step;
        }
        const StitchPoint start_point = pts[seg_index];
        const StitchPoint end_point = pts[seg_index + 1U];
        int32_t seg_pitch = 0;
        if (measure_diagonal_pitch(start_point, end_point, &seg_pitch)) {
            int32_t pitch_error = seg_pitch - pitch;
            if (pitch_error < 0) {
                pitch_error = -pitch_error;
            }
            if (pitch_error <= 2) {
                const int32_t mid_x =
                    (int32_t)(((int64_t)start_point.position_x + (int64_t)end_point.position_x) / 2LL);
                const int32_t mid_y =
                    (int32_t)(((int64_t)start_point.position_y + (int64_t)end_point.position_y) / 2LL);
                world_to_grid_cell(mid_x, mid_y, grid, col_out, row_out);
                return true;
            }
        }
        if (seg_index + 2U < body_end &&
            measure_paired_half_diagonal_pitch(
                pts[seg_index],
                pts[seg_index + 1U],
                pts[seg_index + 2U],
                &seg_pitch
            )) {
            int32_t pitch_error = seg_pitch - pitch;
            if (pitch_error < 0) {
                pitch_error = -pitch_error;
            }
            if (pitch_error <= 2) {
                const int32_t mid_x =
                    (int32_t)(((int64_t)pts[seg_index].position_x + (int64_t)pts[seg_index + 2U].position_x) / 2LL);
                const int32_t mid_y =
                    (int32_t)(((int64_t)pts[seg_index].position_y + (int64_t)pts[seg_index + 2U].position_y) / 2LL);
                world_to_grid_cell(mid_x, mid_y, grid, col_out, row_out);
                return true;
            }
        }
    }
    return false;
}

static int64_t distance_to_cell_bottom_corners_sq(
    StitchPoint point,
    int32_t cell_x,
    int32_t cell_y,
    CrossGridInfo grid
) {
    const int32_t pitch = grid.cross_pitch_units;
    StitchPoint corner_a = {cell_x, cell_y + pitch};
    StitchPoint corner_b = {cell_x + pitch, cell_y};
    if (grid.top_diagonal == CROSS_TOP_SLASH) {
        corner_a = (StitchPoint){cell_x, cell_y};
        corner_b = (StitchPoint){cell_x + pitch, cell_y + pitch};
    }
    const int64_t dist_a = point_distance_squared_i64(point, corner_a);
    const int64_t dist_b = point_distance_squared_i64(point, corner_b);
    if (dist_a <= dist_b) {
        return dist_a;
    }
    return dist_b;
}

static bool point_matches_cell_corner(
    StitchPoint point,
    int32_t cell_x,
    int32_t cell_y,
    int32_t pitch,
    StitchPoint *snapped_corner_out
) {
    constexpr int64_t CORNER_TOLERANCE_SQ = 4LL;
    const StitchPoint corners[4] = {
        {cell_x, cell_y},
        {cell_x + pitch, cell_y},
        {cell_x, cell_y + pitch},
        {cell_x + pitch, cell_y + pitch}
    };
    for (size_t corner_index = 0U; corner_index < 4U; corner_index += 1U) {
        if (point_distance_squared_i64(point, corners[corner_index]) <= CORNER_TOLERANCE_SQ) {
            if (snapped_corner_out != nullptr) {
                *snapped_corner_out = corners[corner_index];
            }
            return true;
        }
    }
    return false;
}

static bool append_trailing_lock_in_place(
    StitchDesign *design,
    size_t body_start_abs
) {
    if (design->point_count <= body_start_abs + 1U) {
        return false;
    }
    const StitchPoint anchor_point = design->points[design->point_count - 1U];
    StitchPoint neighbor_point = design->points[design->point_count - 2U];
    for (size_t scan = design->point_count - 1U; scan > body_start_abs; scan -= 1U) {
        const StitchPoint candidate = design->points[scan - 1U];
        if (candidate.position_x != anchor_point.position_x ||
            candidate.position_y != anchor_point.position_y) {
            neighbor_point = candidate;
            break;
        }
    }

    int32_t lock_step_x = 0;
    int32_t lock_step_y = 0;
    compute_lock_step(anchor_point, neighbor_point, &lock_step_x, &lock_step_y);
    const int32_t inward_x = anchor_point.position_x + lock_step_x;
    const int32_t inward_y = anchor_point.position_y + lock_step_y;

    return design_append_point(design, inward_x, inward_y) &&
           design_append_point(design, anchor_point.position_x, anchor_point.position_y) &&
           design_append_point(design, inward_x, inward_y);
}

static bool append_point_slice_safe(
    StitchDesign *destination,
    const StitchPoint *source_points,
    size_t start_index,
    size_t end_index,
    bool filter_first_junction
) {
    for (size_t index = start_index; index < end_index; index += 1U) {
        const StitchPoint current = source_points[index];
        if (filter_first_junction && index == start_index) {
            if (!append_point_avoiding_micro(destination, current.position_x, current.position_y, true)) {
                return false;
            }
        } else {
            if (!design_append_point(destination, current.position_x, current.position_y)) {
                return false;
            }
        }
    }
    return true;
}

static void maybe_compact_orphaned_points(StitchDesign *design) {
    if (design->point_count <= 1024U) {
        return;
    }
    size_t referenced_points = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        referenced_points += design->chains[chain_index].point_count;
    }
    if (referenced_points * 4U < design->point_count * 3U) {
        (void)compact_design_points(design);
    }
}

typedef struct {
    size_t chain_index;
    size_t body_start;
    size_t body_end;
    int32_t end_col;
    int32_t end_row;
    StitchPoint end_point;
    int64_t corner_dist_sq;
} CrossChainAttachment;

static void find_adjacent_cross_attachments(
    const StitchDesign *design,
    CrossGridInfo grid,
    int32_t cell_column,
    int32_t cell_row,
    size_t color_block_index,
    bool *has_tail_out,
    CrossChainAttachment *tail_out,
    bool *has_bridge_head_out,
    CrossChainAttachment *bridge_head_out,
    bool *has_any_head_out,
    CrossChainAttachment *any_head_out
) {
    *has_tail_out = false;
    *has_bridge_head_out = false;
    *has_any_head_out = false;

    const int32_t pitch = grid.cross_pitch_units;
    const int32_t cell_x = grid.grid_origin_x + cell_column * pitch;
    const int32_t cell_y = grid.grid_origin_y + cell_row * pitch;
    const int32_t endpoint_margin = pitch * 2 + 4;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index != color_block_index || chain.point_count < 2U) {
            continue;
        }
        const StitchPoint *pts = &design->points[chain.point_offset];
        size_t body_start = 0U;
        size_t body_end = chain.point_count;
        bool has_start_lock = false;
        bool has_end_lock = false;
        detect_chain_lock_bounds(
            pts,
            chain.point_count,
            chain.start_was_cut,
            chain.end_was_cut,
            &body_start,
            &body_end,
            &has_start_lock,
            &has_end_lock
        );
        if (body_end <= body_start + 1U) {
            continue;
        }

        int32_t tail_col = 0;
        int32_t tail_row = 0;
        const StitchPoint tail_point = pts[body_end - 1U];
        if (find_chain_end_cross_cell(pts, body_start, body_end, true, grid, &tail_col, &tail_row) &&
            cells_are_8_connected(tail_col, tail_row, cell_column, cell_row) &&
            point_is_in_cell_box(tail_point, cell_x, cell_y, pitch, endpoint_margin)) {
            const int64_t dist_sq = distance_to_cell_bottom_corners_sq(tail_point, cell_x, cell_y, grid);
            /* Prefer closer corner; break ties toward later chains to hit O(1) tail fast path. */
            if (!(*has_tail_out) || dist_sq <= tail_out->corner_dist_sq) {
                *has_tail_out = true;
                *tail_out = (CrossChainAttachment){
                    .chain_index = chain_index,
                    .body_start = body_start,
                    .body_end = body_end,
                    .end_col = tail_col,
                    .end_row = tail_row,
                    .end_point = tail_point,
                    .corner_dist_sq = dist_sq
                };
            }
        }

        int32_t head_col = 0;
        int32_t head_row = 0;
        const StitchPoint head_point = pts[body_start];
        if (find_chain_end_cross_cell(pts, body_start, body_end, false, grid, &head_col, &head_row) &&
            cells_are_8_connected(head_col, head_row, cell_column, cell_row) &&
            point_is_in_cell_box(head_point, cell_x, cell_y, pitch, endpoint_margin)) {
            const int64_t dist_sq = distance_to_cell_bottom_corners_sq(head_point, cell_x, cell_y, grid);
            if (!(*has_any_head_out) || dist_sq < any_head_out->corner_dist_sq) {
                *has_any_head_out = true;
                *any_head_out = (CrossChainAttachment){
                    .chain_index = chain_index,
                    .body_start = body_start,
                    .body_end = body_end,
                    .end_col = head_col,
                    .end_row = head_row,
                    .end_point = head_point,
                    .corner_dist_sq = dist_sq
                };
            }
        }
    }

    if (*has_tail_out) {
        for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
            if (chain_index == tail_out->chain_index) {
                continue;
            }
            const StitchChain chain = design->chains[chain_index];
            if (chain.color_block_index != color_block_index || chain.point_count < 2U) {
                continue;
            }
            const StitchPoint *pts = &design->points[chain.point_offset];
            size_t body_start = 0U;
            size_t body_end = chain.point_count;
            bool has_start_lock = false;
            bool has_end_lock = false;
            detect_chain_lock_bounds(
                pts,
                chain.point_count,
                chain.start_was_cut,
                chain.end_was_cut,
                &body_start,
                &body_end,
                &has_start_lock,
                &has_end_lock
            );
            if (body_end <= body_start + 1U) {
                continue;
            }
            int32_t head_col = 0;
            int32_t head_row = 0;
            const StitchPoint head_point = pts[body_start];
            if (find_chain_end_cross_cell(pts, body_start, body_end, false, grid, &head_col, &head_row) &&
                cells_are_8_connected(head_col, head_row, cell_column, cell_row) &&
                point_is_in_cell_box(head_point, cell_x, cell_y, pitch, endpoint_margin)) {
                const int64_t dist_sq = distance_to_cell_bottom_corners_sq(head_point, cell_x, cell_y, grid);
                if (!(*has_bridge_head_out) || dist_sq < bridge_head_out->corner_dist_sq) {
                    *has_bridge_head_out = true;
                    *bridge_head_out = (CrossChainAttachment){
                        .chain_index = chain_index,
                        .body_start = body_start,
                        .body_end = body_end,
                        .end_col = head_col,
                        .end_row = head_row,
                        .end_point = head_point,
                        .corner_dist_sq = dist_sq
                    };
                }
            }
        }
    }
}

static bool find_middle_corner_splice(
    const StitchDesign *design,
    CrossGridInfo grid,
    int32_t cell_column,
    int32_t cell_row,
    size_t color_block_index,
    size_t *chain_index_out,
    size_t *body_start_out,
    size_t *body_end_out,
    size_t *splice_local_index_out
) {
    const int32_t pitch = grid.cross_pitch_units;
    const int32_t cell_x = grid.grid_origin_x + cell_column * pitch;
    const int32_t cell_y = grid.grid_origin_y + cell_row * pitch;

    bool found = false;
    int64_t best_bottom_dist_sq = INT64_MAX;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index != color_block_index || chain.point_count < 3U) {
            continue;
        }
        const StitchPoint *pts = &design->points[chain.point_offset];
        size_t body_start = 0U;
        size_t body_end = chain.point_count;
        bool has_start_lock = false;
        bool has_end_lock = false;
        detect_chain_lock_bounds(
            pts,
            chain.point_count,
            chain.start_was_cut,
            chain.end_was_cut,
            &body_start,
            &body_end,
            &has_start_lock,
            &has_end_lock
        );
        if (body_end <= body_start + 2U) {
            continue;
        }

        for (size_t local_index = body_start + 1U; local_index + 1U < body_end; local_index += 1U) {
            StitchPoint matched_corner = {};
            if (!point_matches_cell_corner(pts[local_index], cell_x, cell_y, pitch, &matched_corner)) {
                continue;
            }
            const int64_t bottom_dist =
                distance_to_cell_bottom_corners_sq(matched_corner, cell_x, cell_y, grid);
            if (!found || bottom_dist < best_bottom_dist_sq) {
                found = true;
                best_bottom_dist_sq = bottom_dist;
                *chain_index_out = chain_index;
                *body_start_out = body_start;
                *body_end_out = body_end;
                *splice_local_index_out = local_index;
                if (bottom_dist == 0LL) {
                    return true;
                }
            }
        }
    }
    return found;
}

typedef struct {
    int32_t column;
    int32_t row;
} CrossGridCell;

typedef struct {
    int32_t fixed_axis;
    int32_t span_start;
    int32_t span_end;
    size_t path_offset;
    size_t path_count;
    bool is_vertical;
    bool visited;
} DanishRun;

typedef struct {
    int32_t grid_x;
    int32_t grid_y;
    uint8_t edge_mask;
} DanishGridVertex;

typedef struct {
    size_t run_index;
    uint8_t orient_code;
    int32_t next_endpoint;
} DanishRunEndpoint;

typedef struct {
    int32_t column;
    int32_t row;
    int32_t component_id;
    size_t cell_index;
    bool occupied;
} DanishCellHashSlot;

static size_t lookup_danish_cell_slot(
    const DanishCellHashSlot *table,
    size_t table_mask,
    int32_t column,
    int32_t row
) {
    size_t slot = (size_t)hash_two_int32(column, row) & table_mask;
    for (size_t probe = 0U; probe <= table_mask; probe += 1U) {
        if (!table[slot].occupied) {
            return SIZE_MAX;
        }
        if (table[slot].column == column && table[slot].row == row) {
            return slot;
        }
        slot = (slot + 1U) & table_mask;
    }
    return SIZE_MAX;
}

static int compare_cells_horizontal(const void *first_ptr, const void *second_ptr) {
    const CrossGridCell *first = (const CrossGridCell *)first_ptr;
    const CrossGridCell *second = (const CrossGridCell *)second_ptr;
    if (first->row < second->row) {
        return -1;
    }
    if (first->row > second->row) {
        return 1;
    }
    if (first->column < second->column) {
        return -1;
    }
    if (first->column > second->column) {
        return 1;
    }
    return 0;
}

static int compare_cells_vertical(const void *first_ptr, const void *second_ptr) {
    const CrossGridCell *first = (const CrossGridCell *)first_ptr;
    const CrossGridCell *second = (const CrossGridCell *)second_ptr;
    if (first->column < second->column) {
        return -1;
    }
    if (first->column > second->column) {
        return 1;
    }
    if (first->row < second->row) {
        return -1;
    }
    if (first->row > second->row) {
        return 1;
    }
    return 0;
}

static StitchPoint grid_corner_to_world_point(
    CrossGridInfo profile,
    int32_t grid_x,
    int32_t grid_y
) {
    return (StitchPoint){
        .position_x = profile.grid_origin_x + grid_x * profile.cross_pitch_units,
        .position_y = profile.grid_origin_y + grid_y * profile.cross_pitch_units
    };
}

static bool append_grid_corner_via_cell_style(
    StitchDesign *destination,
    CrossGridInfo profile,
    int32_t target_gx,
    int32_t target_gy,
    int32_t host_col,
    int32_t host_row
) {
    const StitchPoint target_pt = grid_corner_to_world_point(profile, target_gx, target_gy);
    if (profile.cross_style == CROSS_STYLE_CENTER && destination->point_count > 0U) {
        const StitchPoint prev_pt = destination->points[destination->point_count - 1U];
        const int32_t pitch = profile.cross_pitch_units;
        int64_t adx = (int64_t)target_pt.position_x - (int64_t)prev_pt.position_x;
        if (adx < 0LL) {
            adx = -adx;
        }
        int64_t ady = (int64_t)target_pt.position_y - (int64_t)prev_pt.position_y;
        if (ady < 0LL) {
            ady = -ady;
        }
        if ((adx == (int64_t)pitch && ady == 0LL) || (adx == 0LL && ady == (int64_t)pitch)) {
            const int32_t cell_x = profile.grid_origin_x + host_col * pitch;
            const int32_t cell_y = profile.grid_origin_y + host_row * pitch;
            const bool prev_in_cell =
                (prev_pt.position_x == cell_x || prev_pt.position_x == cell_x + pitch) &&
                (prev_pt.position_y == cell_y || prev_pt.position_y == cell_y + pitch);
            const bool target_in_cell =
                (target_pt.position_x == cell_x || target_pt.position_x == cell_x + pitch) &&
                (target_pt.position_y == cell_y || target_pt.position_y == cell_y + pitch);
            if (prev_in_cell && target_in_cell) {
                if (!design_append_point(destination, cell_x + pitch / 2, cell_y + pitch / 2)) {
                    return false;
                }
            }
        }
    }
    return append_point_avoiding_micro(destination, target_pt.position_x, target_pt.position_y, true);
}

static void get_cell_parity_corners(
    CrossGridCell cell,
    int32_t parity,
    int32_t *ax_out,
    int32_t *ay_out,
    int32_t *bx_out,
    int32_t *by_out
) {
    const int32_t cell_sum_parity = (int32_t)(((uint32_t)cell.column + (uint32_t)cell.row) & 1U);
    if (cell_sum_parity == parity) {
        *ax_out = cell.column;
        *ay_out = cell.row;
        *bx_out = cell.column + 1;
        *by_out = cell.row + 1;
        return;
    }
    *ax_out = cell.column;
    *ay_out = cell.row + 1;
    *bx_out = cell.column + 1;
    *by_out = cell.row;
}

static bool corner_belongs_to_cell(int32_t gx, int32_t gy, CrossGridCell cell) {
    return (gx == cell.column || gx == cell.column + 1) &&
           (gy == cell.row || gy == cell.row + 1);
}

static void get_unshared_corner_for_parity(
    CrossGridCell cell,
    CrossGridCell neighbor,
    int32_t parity,
    int32_t *gx_out,
    int32_t *gy_out
) {
    int32_t ax = 0;
    int32_t ay = 0;
    int32_t bx = 0;
    int32_t by = 0;
    get_cell_parity_corners(cell, parity, &ax, &ay, &bx, &by);
    if (!corner_belongs_to_cell(ax, ay, neighbor)) {
        *gx_out = ax;
        *gy_out = ay;
        return;
    }
    *gx_out = bx;
    *gy_out = by;
}

static void get_shared_corner_for_parity(
    CrossGridCell cell,
    CrossGridCell neighbor,
    int32_t parity,
    int32_t *gx_out,
    int32_t *gy_out
) {
    int32_t ax = 0;
    int32_t ay = 0;
    int32_t bx = 0;
    int32_t by = 0;
    get_cell_parity_corners(cell, parity, &ax, &ay, &bx, &by);
    if (corner_belongs_to_cell(ax, ay, neighbor)) {
        *gx_out = ax;
        *gy_out = ay;
        return;
    }
    *gx_out = bx;
    *gy_out = by;
}

static int32_t compute_zigzag_start_parity(CrossGridCell first_cell, uint8_t orient_code) {
    const int32_t base_parity = (int32_t)(((uint32_t)first_cell.column + (uint32_t)first_cell.row) & 1U);
    if ((orient_code & 1U) == 0U) {
        return base_parity;
    }
    return 1 - base_parity;
}

static void get_danish_run_endpoints(
    DanishRun run,
    const CrossGridCell *zigzag_cells,
    CrossGridInfo profile,
    uint8_t orient_code,
    int32_t *entry_grid_x_out,
    int32_t *entry_grid_y_out,
    int32_t *exit_grid_x_out,
    int32_t *exit_grid_y_out
) {
    if (profile.route_mode == CROSS_ROUTE_ZIGZAG && zigzag_cells != nullptr && run.path_count > 0U) {
        const CrossGridCell *path = &zigzag_cells[run.path_offset];
        if (run.path_count == 1U) {
            const CrossGridCell cell = path[0];
            if ((orient_code & 1U) == 0U) {
                *entry_grid_x_out = cell.column;
                *entry_grid_y_out = cell.row;
                *exit_grid_x_out = cell.column;
                *exit_grid_y_out = cell.row + 1;
            } else {
                *entry_grid_x_out = cell.column;
                *entry_grid_y_out = cell.row + 1;
                *exit_grid_x_out = cell.column;
                *exit_grid_y_out = cell.row;
            }
            return;
        }
        const bool reverse_path = (orient_code >= 2U);
        CrossGridCell first_cell = path[0];
        CrossGridCell second_cell = path[1];
        if (reverse_path) {
            first_cell = path[run.path_count - 1U];
            second_cell = path[run.path_count - 2U];
        }
        const int32_t start_parity = compute_zigzag_start_parity(first_cell, orient_code);
        get_unshared_corner_for_parity(first_cell, second_cell, start_parity, entry_grid_x_out, entry_grid_y_out);
        get_unshared_corner_for_parity(first_cell, second_cell, 1 - start_parity, exit_grid_x_out, exit_grid_y_out);
        return;
    }

    const bool primary_orient = (orient_code == 0U);
    const bool bottom_is_slash = (profile.top_diagonal == CROSS_TOP_BACKSLASH);
    if (!run.is_vertical) {
        const int32_t row = run.fixed_axis;
        if (bottom_is_slash) {
            if (primary_orient) {
                *entry_grid_x_out = run.span_end + 1;
                *entry_grid_y_out = row;
                *exit_grid_x_out = run.span_end + 1;
                *exit_grid_y_out = row + 1;
            } else {
                *entry_grid_x_out = run.span_start;
                *entry_grid_y_out = row + 1;
                *exit_grid_x_out = run.span_start;
                *exit_grid_y_out = row;
            }
        } else {
            if (primary_orient) {
                *entry_grid_x_out = run.span_start;
                *entry_grid_y_out = row;
                *exit_grid_x_out = run.span_start;
                *exit_grid_y_out = row + 1;
            } else {
                *entry_grid_x_out = run.span_end + 1;
                *entry_grid_y_out = row + 1;
                *exit_grid_x_out = run.span_end + 1;
                *exit_grid_y_out = row;
            }
        }
        return;
    }

    const int32_t column = run.fixed_axis;
    if (bottom_is_slash) {
        if (primary_orient) {
            *entry_grid_x_out = column;
            *entry_grid_y_out = run.span_end + 1;
            *exit_grid_x_out = column + 1;
            *exit_grid_y_out = run.span_end + 1;
        } else {
            *entry_grid_x_out = column + 1;
            *entry_grid_y_out = run.span_start;
            *exit_grid_x_out = column;
            *exit_grid_y_out = run.span_start;
        }
    } else {
        if (primary_orient) {
            *entry_grid_x_out = column;
            *entry_grid_y_out = run.span_start;
            *exit_grid_x_out = column + 1;
            *exit_grid_y_out = run.span_start;
        } else {
            *entry_grid_x_out = column + 1;
            *entry_grid_y_out = run.span_end + 1;
            *exit_grid_x_out = column;
            *exit_grid_y_out = run.span_end + 1;
        }
    }
}

static bool emit_danish_horizontal_sweep(
    StitchDesign *destination,
    CrossGridInfo profile,
    int32_t row,
    int32_t span_start,
    int32_t span_end,
    bool left_to_right,
    bool is_slash
) {
    int32_t column = span_start;
    int32_t step = 1;
    if (!left_to_right) {
        column = span_end;
        step = -1;
    }

    while (true) {
        int32_t start_gx = 0;
        int32_t start_gy = 0;
        int32_t end_gx = 0;
        int32_t end_gy = 0;
        if (left_to_right) {
            if (is_slash) {
                start_gx = column;
                start_gy = row + 1;
                end_gx = column + 1;
                end_gy = row;
            } else {
                start_gx = column;
                start_gy = row;
                end_gx = column + 1;
                end_gy = row + 1;
            }
        } else if (is_slash) {
            start_gx = column + 1;
            start_gy = row;
            end_gx = column;
            end_gy = row + 1;
        } else {
            start_gx = column + 1;
            start_gy = row + 1;
            end_gx = column;
            end_gy = row;
        }

        const StitchPoint end_pt = grid_corner_to_world_point(profile, end_gx, end_gy);
        if (!append_grid_corner_via_cell_style(destination, profile, start_gx, start_gy, column, row) ||
            !design_append_point(destination, end_pt.position_x, end_pt.position_y)) {
            return false;
        }

        if ((left_to_right && column == span_end) || (!left_to_right && column == span_start)) {
            break;
        }
        column += step;
    }
    return true;
}

static bool emit_danish_vertical_sweep(
    StitchDesign *destination,
    CrossGridInfo profile,
    int32_t column,
    int32_t span_start,
    int32_t span_end,
    bool top_to_bottom,
    bool is_slash
) {
    int32_t row = span_start;
    int32_t step = 1;
    if (!top_to_bottom) {
        row = span_end;
        step = -1;
    }

    while (true) {
        int32_t start_gx = 0;
        int32_t start_gy = 0;
        int32_t end_gx = 0;
        int32_t end_gy = 0;
        if (top_to_bottom) {
            if (is_slash) {
                start_gx = column + 1;
                start_gy = row;
                end_gx = column;
                end_gy = row + 1;
            } else {
                start_gx = column;
                start_gy = row;
                end_gx = column + 1;
                end_gy = row + 1;
            }
        } else if (is_slash) {
            start_gx = column;
            start_gy = row + 1;
            end_gx = column + 1;
            end_gy = row;
        } else {
            start_gx = column + 1;
            start_gy = row + 1;
            end_gx = column;
            end_gy = row;
        }

        const StitchPoint end_pt = grid_corner_to_world_point(profile, end_gx, end_gy);
        if (!append_grid_corner_via_cell_style(destination, profile, start_gx, start_gy, column, row) ||
            !design_append_point(destination, end_pt.position_x, end_pt.position_y)) {
            return false;
        }

        if ((top_to_bottom && row == span_end) || (!top_to_bottom && row == span_start)) {
            break;
        }
        row += step;
    }
    return true;
}

typedef struct {
    int32_t from_gx;
    int32_t from_gy;
    int32_t to_gx;
    int32_t to_gy;
} ZigzagDiagStep;

/* Emit one even-pass (2x/4x/6x/8x) parity wave along a 4-connected path with 0 edges at all 90-degree corners. */
static bool emit_zigzag_even_wave(
    StitchDesign *destination,
    const CrossGridCell *ordered_cells,
    size_t cell_count,
    CrossGridInfo profile,
    int32_t wave_parity,
    int32_t passes
) {
    bool succeeded = false;
    ZigzagDiagStep *non_spur_steps = nullptr;
    size_t non_spur_count = 0U;

    size_t step_bytes = 0U;
    if (ckd_mul(&step_bytes, cell_count, sizeof(ZigzagDiagStep))) {
        goto cleanup;
    }
    non_spur_steps = (ZigzagDiagStep *)malloc(step_bytes);
    if (non_spur_steps == nullptr) {
        goto cleanup;
    }

    int32_t cur_gx = 0;
    int32_t cur_gy = 0;
    get_unshared_corner_for_parity(ordered_cells[0], ordered_cells[1], wave_parity, &cur_gx, &cur_gy);
    if (!append_grid_corner_via_cell_style(
            destination,
            profile,
            cur_gx,
            cur_gy,
            ordered_cells[0].column,
            ordered_cells[0].row
        )) {
        goto cleanup;
    }

    /* Pass 0 (forward): bounce in-place on Inner-Spur 90-degree corners (even passes return cleanly to cur). */
    for (size_t idx = 0U; idx < cell_count; idx += 1U) {
        int32_t ax = 0;
        int32_t ay = 0;
        int32_t bx = 0;
        int32_t by = 0;
        get_cell_parity_corners(ordered_cells[idx], wave_parity, &ax, &ay, &bx, &by);
        int32_t other_gx = bx;
        int32_t other_gy = by;
        if (bx == cur_gx && by == cur_gy) {
            other_gx = ax;
            other_gy = ay;
        }
        const bool is_inner_spur =
            (idx + 1U < cell_count) &&
            corner_belongs_to_cell(cur_gx, cur_gy, ordered_cells[idx + 1U]) &&
            !corner_belongs_to_cell(other_gx, other_gy, ordered_cells[idx + 1U]);
        if (is_inner_spur) {
            const StitchPoint out_pt = grid_corner_to_world_point(profile, other_gx, other_gy);
            const StitchPoint in_pt = grid_corner_to_world_point(profile, cur_gx, cur_gy);
            for (int32_t bounce = 0; bounce < passes; bounce += 2) {
                if (!design_append_point(destination, out_pt.position_x, out_pt.position_y) ||
                    !design_append_point(destination, in_pt.position_x, in_pt.position_y)) {
                    goto cleanup;
                }
            }
            continue;
        }
        const StitchPoint next_pt = grid_corner_to_world_point(profile, other_gx, other_gy);
        if (!design_append_point(destination, next_pt.position_x, next_pt.position_y)) {
            goto cleanup;
        }
        non_spur_steps[non_spur_count] = (ZigzagDiagStep){
            .from_gx = cur_gx,
            .from_gy = cur_gy,
            .to_gx = other_gx,
            .to_gy = other_gy
        };
        non_spur_count += 1U;
        cur_gx = other_gx;
        cur_gy = other_gy;
    }

    /* Remaining passes (1 .. passes - 1): alternate backward and forward along non-spur steps with 0 edges. */
    for (int32_t pass_idx = 1; pass_idx < passes; pass_idx += 1) {
        if ((pass_idx % 2) != 0) {
            for (size_t rev = non_spur_count; rev > 0U; rev -= 1U) {
                const ZigzagDiagStep st = non_spur_steps[rev - 1U];
                const StitchPoint pt = grid_corner_to_world_point(profile, st.from_gx, st.from_gy);
                if (!design_append_point(destination, pt.position_x, pt.position_y)) {
                    goto cleanup;
                }
            }
        } else {
            for (size_t fwd = 0U; fwd < non_spur_count; fwd += 1U) {
                const ZigzagDiagStep st = non_spur_steps[fwd];
                const StitchPoint pt = grid_corner_to_world_point(profile, st.to_gx, st.to_gy);
                if (!design_append_point(destination, pt.position_x, pt.position_y)) {
                    goto cleanup;
                }
            }
        }
    }

    succeeded = true;

cleanup:
    free(non_spur_steps);
    return succeeded;
}

/* Emit odd-pass sweeps over a contiguous slice of precomputed ZigzagDiagStep entries (forward or backward). */
static bool emit_zigzag_diag_segment_sweeps(
    StitchDesign *destination,
    const ZigzagDiagStep *steps,
    size_t seg_start,
    size_t seg_end,
    bool forward_order,
    int32_t odd_passes,
    CrossGridInfo profile
) {
    for (int32_t pass_idx = 0; pass_idx < odd_passes; pass_idx += 1) {
        const bool go_forward_in_slice = ((pass_idx % 2) == 0);
        if (forward_order) {
            if (go_forward_in_slice) {
                for (size_t idx = seg_start; idx <= seg_end; idx += 1U) {
                    const StitchPoint pt = grid_corner_to_world_point(profile, steps[idx].to_gx, steps[idx].to_gy);
                    if (!design_append_point(destination, pt.position_x, pt.position_y)) {
                        return false;
                    }
                }
            } else {
                for (size_t rev = seg_end + 1U; rev > seg_start; rev -= 1U) {
                    const ZigzagDiagStep st = steps[rev - 1U];
                    const StitchPoint pt = grid_corner_to_world_point(profile, st.from_gx, st.from_gy);
                    if (!design_append_point(destination, pt.position_x, pt.position_y)) {
                        return false;
                    }
                }
            }
        } else {
            /* Backward order over indices [seg_end .. seg_start] where steps[idx] goes from->to backwards. */
            if (go_forward_in_slice) {
                for (size_t rev = seg_end + 1U; rev > seg_start; rev -= 1U) {
                    const ZigzagDiagStep st = steps[rev - 1U];
                    const StitchPoint pt = grid_corner_to_world_point(profile, st.to_gx, st.to_gy);
                    if (!design_append_point(destination, pt.position_x, pt.position_y)) {
                        return false;
                    }
                }
            } else {
                for (size_t idx = seg_start; idx <= seg_end; idx += 1U) {
                    const StitchPoint pt = grid_corner_to_world_point(profile, steps[idx].from_gx, steps[idx].from_gy);
                    if (!design_append_point(destination, pt.position_x, pt.position_y)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

/* Emit a 4-connected ZigzagPath (1..N cells, straight or with arbitrary 90-degree corners) cleanly. */
static bool emit_zigzag_cell_path(
    StitchDesign *destination,
    const CrossGridCell *path_cells,
    size_t cell_count,
    CrossGridInfo profile,
    uint8_t orient_code,
    int32_t passes
) {
    if (cell_count == 0U) {
        return true;
    }

    if (cell_count == 1U) {
        const CrossGridCell cell = path_cells[0];
        int32_t e0x = cell.column;
        int32_t e0y = cell.row;
        int32_t e1x = cell.column + 1;
        int32_t e1y = cell.row + 1;
        int32_t adj_e1_x = cell.column + 1;
        int32_t adj_e1_y = cell.row;
        int32_t adj_e0_x = cell.column;
        int32_t adj_e0_y = cell.row + 1;
        if ((orient_code & 1U) != 0U) {
            e0x = cell.column;
            e0y = cell.row + 1;
            e1x = cell.column + 1;
            e1y = cell.row;
            adj_e1_x = cell.column + 1;
            adj_e1_y = cell.row + 1;
            adj_e0_x = cell.column;
            adj_e0_y = cell.row;
        }
        const StitchPoint p_e0 = grid_corner_to_world_point(profile, e0x, e0y);
        const StitchPoint p_e1 = grid_corner_to_world_point(profile, e1x, e1y);
        const StitchPoint p_f_end = grid_corner_to_world_point(profile, adj_e0_x, adj_e0_y);
        const StitchPoint p_f_far = grid_corner_to_world_point(profile, adj_e1_x, adj_e1_y);

        if (profile.cross_style == CROSS_STYLE_LAYERED) {
            for (int32_t layer = 0; layer < passes; layer += 1) {
                if (!append_grid_corner_via_cell_style(destination, profile, e0x, e0y, cell.column, cell.row) ||
                    !design_append_point(destination, p_e1.position_x, p_e1.position_y) ||
                    !append_grid_corner_via_cell_style(destination, profile, adj_e1_x, adj_e1_y, cell.column, cell.row) ||
                    !design_append_point(destination, p_f_end.position_x, p_f_end.position_y)) {
                    return false;
                }
            }
            return true;
        }
        if (!append_grid_corner_via_cell_style(destination, profile, e0x, e0y, cell.column, cell.row)) {
            return false;
        }
        for (int32_t pass_idx = 0; pass_idx < passes; pass_idx += 1) {
            StitchPoint dst = p_e0;
            if ((pass_idx % 2) == 0) {
                dst = p_e1;
            }
            if (!design_append_point(destination, dst.position_x, dst.position_y)) {
                return false;
            }
        }
        if ((passes % 2) != 0) {
            if (!append_grid_corner_via_cell_style(destination, profile, adj_e1_x, adj_e1_y, cell.column, cell.row)) {
                return false;
            }
            for (int32_t pass_idx = 0; pass_idx < passes; pass_idx += 1) {
                StitchPoint dst = p_f_far;
                if ((pass_idx % 2) == 0) {
                    dst = p_f_end;
                }
                if (!design_append_point(destination, dst.position_x, dst.position_y)) {
                    return false;
                }
            }
        } else {
            if (!append_grid_corner_via_cell_style(destination, profile, adj_e0_x, adj_e0_y, cell.column, cell.row)) {
                return false;
            }
            for (int32_t pass_idx = 0; pass_idx < passes; pass_idx += 1) {
                StitchPoint dst = p_f_end;
                if ((pass_idx % 2) == 0) {
                    dst = p_f_far;
                }
                if (!design_append_point(destination, dst.position_x, dst.position_y)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool succeeded = false;
    CrossGridCell *ordered = nullptr;
    int32_t *wave1_parity = nullptr;
    uint8_t *flip_after = nullptr;
    ZigzagDiagStep *w1_steps = nullptr;
    ZigzagDiagStep *w2_steps = nullptr;

    size_t cell_bytes = 0U;
    size_t parity_bytes = 0U;
    size_t step_bytes = 0U;
    if (ckd_mul(&cell_bytes, cell_count, sizeof(CrossGridCell)) ||
        ckd_mul(&parity_bytes, cell_count, sizeof(int32_t)) ||
        ckd_mul(&step_bytes, cell_count, sizeof(ZigzagDiagStep))) {
        goto cleanup;
    }
    ordered = (CrossGridCell *)malloc(cell_bytes);
    if (ordered == nullptr) {
        goto cleanup;
    }
    const bool reverse_path = (orient_code >= 2U);
    for (size_t idx = 0U; idx < cell_count; idx += 1U) {
        size_t src_idx = idx;
        if (reverse_path) {
            src_idx = cell_count - 1U - idx;
        }
        ordered[idx] = path_cells[src_idx];
    }

    const int32_t start_parity = compute_zigzag_start_parity(ordered[0], orient_code);

    /* Fast exact Eulerian path for even passes (2x/4x/6x/8x, non-Layered): 0 edges at every 90-degree corner. */
    if (profile.cross_style != CROSS_STYLE_LAYERED && (passes % 2) == 0) {
        if (!emit_zigzag_even_wave(destination, ordered, cell_count, profile, start_parity, passes) ||
            !emit_zigzag_even_wave(destination, ordered, cell_count, profile, 1 - start_parity, passes)) {
            goto cleanup;
        }
        succeeded = true;
        goto cleanup;
    }

    /* Odd passes (1x/3x/5x/7x) and Layered: Parity-Flip Corner Law (0 backtracking across 90-degree corners). */
    wave1_parity = (int32_t *)malloc(parity_bytes);
    flip_after = (uint8_t *)calloc(cell_count, sizeof(uint8_t));
    w1_steps = (ZigzagDiagStep *)malloc(step_bytes);
    w2_steps = (ZigzagDiagStep *)malloc(step_bytes);
    if (wave1_parity == nullptr || flip_after == nullptr || w1_steps == nullptr || w2_steps == nullptr) {
        goto cleanup;
    }

    wave1_parity[0] = start_parity;
    int32_t cur_gx = 0;
    int32_t cur_gy = 0;
    get_unshared_corner_for_parity(ordered[0], ordered[1], start_parity, &cur_gx, &cur_gy);

    for (size_t idx = 0U; idx < cell_count; idx += 1U) {
        int32_t ax = 0;
        int32_t ay = 0;
        int32_t bx = 0;
        int32_t by = 0;
        get_cell_parity_corners(ordered[idx], wave1_parity[idx], &ax, &ay, &bx, &by);
        int32_t end_gx = bx;
        int32_t end_gy = by;
        if (bx == cur_gx && by == cur_gy) {
            end_gx = ax;
            end_gy = ay;
        }
        w1_steps[idx] = (ZigzagDiagStep){
            .from_gx = cur_gx,
            .from_gy = cur_gy,
            .to_gx = end_gx,
            .to_gy = end_gy
        };
        if (idx + 1U < cell_count) {
            bool is_corner_90 = false;
            if (idx > 0U) {
                const int32_t pdx = ordered[idx].column - ordered[idx - 1U].column;
                const int32_t pdy = ordered[idx].row - ordered[idx - 1U].row;
                const int32_t ndx = ordered[idx + 1U].column - ordered[idx].column;
                const int32_t ndy = ordered[idx + 1U].row - ordered[idx].row;
                if (pdx != ndx || pdy != ndy) {
                    is_corner_90 = true;
                }
            }
            if (is_corner_90) {
                flip_after[idx] = 1U;
                wave1_parity[idx + 1U] = 1 - wave1_parity[idx];
                get_shared_corner_for_parity(
                    ordered[idx],
                    ordered[idx + 1U],
                    wave1_parity[idx + 1U],
                    &cur_gx,
                    &cur_gy
                );
            } else {
                wave1_parity[idx + 1U] = wave1_parity[idx];
                cur_gx = end_gx;
                cur_gy = end_gy;
            }
        }
    }

    int32_t ret_gx = 0;
    int32_t ret_gy = 0;
    get_unshared_corner_for_parity(
        ordered[cell_count - 1U],
        ordered[cell_count - 2U],
        1 - wave1_parity[cell_count - 1U],
        &ret_gx,
        &ret_gy
    );
    for (size_t rev = cell_count; rev > 0U; rev -= 1U) {
        const size_t idx = rev - 1U;
        const int32_t p2 = 1 - wave1_parity[idx];
        int32_t ax = 0;
        int32_t ay = 0;
        int32_t bx = 0;
        int32_t by = 0;
        get_cell_parity_corners(ordered[idx], p2, &ax, &ay, &bx, &by);
        int32_t s_gx = ret_gx;
        int32_t s_gy = ret_gy;
        int32_t t_gx = bx;
        int32_t t_gy = by;
        if (idx > 0U && flip_after[idx] != 0U) {
            get_shared_corner_for_parity(ordered[idx], ordered[idx - 1U], p2, &t_gx, &t_gy);
            s_gx = ax;
            s_gy = ay;
            if (ax == t_gx && ay == t_gy) {
                s_gx = bx;
                s_gy = by;
            }
        } else if (bx == ret_gx && by == ret_gy) {
            t_gx = ax;
            t_gy = ay;
        }
        w2_steps[idx] = (ZigzagDiagStep){
            .from_gx = s_gx,
            .from_gy = s_gy,
            .to_gx = t_gx,
            .to_gy = t_gy
        };
        ret_gx = t_gx;
        ret_gy = t_gy;
    }

    int32_t layer_count = 1;
    int32_t sweep_passes = passes;
    if (profile.cross_style == CROSS_STYLE_LAYERED) {
        layer_count = passes;
        sweep_passes = 1;
    }

    for (int32_t layer = 0; layer < layer_count; layer += 1) {
        size_t seg_start = 0U;
        while (seg_start < cell_count) {
            size_t seg_end = seg_start;
            while (seg_end + 1U < cell_count && flip_after[seg_end] == 0U) {
                seg_end += 1U;
            }
            CrossGridCell host_start = ordered[0];
            if (seg_start > 0U) {
                host_start = ordered[seg_start - 1U];
            }
            if (!append_grid_corner_via_cell_style(
                    destination,
                    profile,
                    w1_steps[seg_start].from_gx,
                    w1_steps[seg_start].from_gy,
                    host_start.column,
                    host_start.row
                ) ||
                !emit_zigzag_diag_segment_sweeps(
                    destination,
                    w1_steps,
                    seg_start,
                    seg_end,
                    true,
                    sweep_passes,
                    profile
                )) {
                goto cleanup;
            }
            seg_start = seg_end + 1U;
        }

        size_t rev_end = cell_count;
        while (rev_end > 0U) {
            const size_t seg_hi = rev_end - 1U;
            size_t seg_lo = seg_hi;
            while (seg_lo > 0U && flip_after[seg_lo - 1U] == 0U) {
                seg_lo -= 1U;
            }
            const CrossGridCell host_ret = ordered[seg_hi];
            if (!append_grid_corner_via_cell_style(
                    destination,
                    profile,
                    w2_steps[seg_hi].from_gx,
                    w2_steps[seg_hi].from_gy,
                    host_ret.column,
                    host_ret.row
                ) ||
                !emit_zigzag_diag_segment_sweeps(
                    destination,
                    w2_steps,
                    seg_lo,
                    seg_hi,
                    false,
                    sweep_passes,
                    profile
                )) {
                goto cleanup;
            }
            rev_end = seg_lo;
        }
    }

    succeeded = true;

cleanup:
    free(w2_steps);
    free(w1_steps);
    free(flip_after);
    free(wave1_parity);
    free(ordered);
    return succeeded;
}

static bool emit_danish_run(
    StitchDesign *destination,
    DanishRun run,
    const CrossGridCell *zigzag_cells,
    CrossGridInfo profile,
    uint8_t orient_code
) {
    int32_t passes = profile.cross_passes;
    if (passes < MIN_CROSS_PASSES) {
        passes = MIN_CROSS_PASSES;
    }
    if (passes > MAX_CROSS_PASSES) {
        passes = MAX_CROSS_PASSES;
    }

    if (profile.route_mode == CROSS_ROUTE_ZIGZAG && zigzag_cells != nullptr && run.path_count > 0U) {
        return emit_zigzag_cell_path(
            destination,
            &zigzag_cells[run.path_offset],
            run.path_count,
            profile,
            orient_code,
            passes
        );
    }

    const bool primary_orient = (orient_code == 0U);
    const bool bottom_is_slash = (profile.top_diagonal == CROSS_TOP_BACKSLASH);
    const bool top_is_slash = !bottom_is_slash;

    if (!run.is_vertical) {
        bool first_dir_ltr = false;
        if (bottom_is_slash) {
            first_dir_ltr = !primary_orient;
        } else {
            first_dir_ltr = primary_orient;
        }

        if (profile.cross_style == CROSS_STYLE_LAYERED) {
            for (int32_t layer = 0; layer < passes; layer += 1) {
                if (!emit_danish_horizontal_sweep(
                        destination,
                        profile,
                        run.fixed_axis,
                        run.span_start,
                        run.span_end,
                        first_dir_ltr,
                        bottom_is_slash
                    ) ||
                    !emit_danish_horizontal_sweep(
                        destination,
                        profile,
                        run.fixed_axis,
                        run.span_start,
                        run.span_end,
                        !first_dir_ltr,
                        top_is_slash
                    )) {
                    return false;
                }
            }
            return true;
        }

        bool direction_ltr = first_dir_ltr;
        for (int32_t pass_index = 0; pass_index < passes; pass_index += 1) {
            if (!emit_danish_horizontal_sweep(
                    destination,
                    profile,
                    run.fixed_axis,
                    run.span_start,
                    run.span_end,
                    direction_ltr,
                    bottom_is_slash
                )) {
                return false;
            }
            direction_ltr = !direction_ltr;
        }
        for (int32_t pass_index = 0; pass_index < passes; pass_index += 1) {
            if (!emit_danish_horizontal_sweep(
                    destination,
                    profile,
                    run.fixed_axis,
                    run.span_start,
                    run.span_end,
                    direction_ltr,
                    top_is_slash
                )) {
                return false;
            }
            direction_ltr = !direction_ltr;
        }
        return true;
    }

    bool first_dir_ttb = false;
    if (bottom_is_slash) {
        first_dir_ttb = !primary_orient;
    } else {
        first_dir_ttb = primary_orient;
    }

    if (profile.cross_style == CROSS_STYLE_LAYERED) {
        for (int32_t layer = 0; layer < passes; layer += 1) {
            if (!emit_danish_vertical_sweep(
                    destination,
                    profile,
                    run.fixed_axis,
                    run.span_start,
                    run.span_end,
                    first_dir_ttb,
                    bottom_is_slash
                ) ||
                !emit_danish_vertical_sweep(
                    destination,
                    profile,
                    run.fixed_axis,
                    run.span_start,
                    run.span_end,
                    !first_dir_ttb,
                    top_is_slash
                )) {
                return false;
            }
        }
        return true;
    }

    bool direction_ttb = first_dir_ttb;
    for (int32_t pass_index = 0; pass_index < passes; pass_index += 1) {
        if (!emit_danish_vertical_sweep(
                destination,
                profile,
                run.fixed_axis,
                run.span_start,
                run.span_end,
                direction_ttb,
                bottom_is_slash
            )) {
            return false;
        }
        direction_ttb = !direction_ttb;
    }
    for (int32_t pass_index = 0; pass_index < passes; pass_index += 1) {
        if (!emit_danish_vertical_sweep(
                destination,
                profile,
                run.fixed_axis,
                run.span_start,
                run.span_end,
                direction_ttb,
                top_is_slash
            )) {
            return false;
        }
        direction_ttb = !direction_ttb;
    }
    return true;
}

static int32_t lookup_danish_vertex(
    const DanishGridVertex *vertices,
    const int32_t *hash_slots,
    size_t hash_mask,
    int32_t grid_x,
    int32_t grid_y
) {
    size_t slot = (size_t)hash_two_int32(grid_x, grid_y) & hash_mask;
    for (size_t probe = 0U; probe <= hash_mask; probe += 1U) {
        const int32_t vertex_index = hash_slots[slot];
        if (vertex_index < 0) {
            return -1;
        }
        if (vertices[vertex_index].grid_x == grid_x && vertices[vertex_index].grid_y == grid_y) {
            return vertex_index;
        }
        slot = (slot + 1U) & hash_mask;
    }
    return -1;
}

static int32_t insert_danish_vertex(
    DanishGridVertex *vertices,
    size_t *vertex_count,
    size_t vertex_capacity,
    int32_t *hash_slots,
    size_t hash_mask,
    int32_t grid_x,
    int32_t grid_y,
    uint8_t add_edge_bits
) {
    size_t slot = (size_t)hash_two_int32(grid_x, grid_y) & hash_mask;
    for (size_t probe = 0U; probe <= hash_mask; probe += 1U) {
        const int32_t existing = hash_slots[slot];
        if (existing < 0) {
            if (*vertex_count >= vertex_capacity) {
                return -1;
            }
            const int32_t new_index = (int32_t)(*vertex_count);
            vertices[new_index] = (DanishGridVertex){
                .grid_x = grid_x,
                .grid_y = grid_y,
                .edge_mask = add_edge_bits
            };
            hash_slots[slot] = new_index;
            *vertex_count += 1U;
            return new_index;
        }
        if ((size_t)existing < *vertex_count &&
            vertices[existing].grid_x == grid_x &&
            vertices[existing].grid_y == grid_y) {
            vertices[existing].edge_mask |= add_edge_bits;
            return existing;
        }
        slot = (slot + 1U) & hash_mask;
    }
    return -1;
}

static bool find_host_cell_for_grid_edge(
    const DanishCellHashSlot *cell_table,
    size_t table_mask,
    int32_t gx0,
    int32_t gy0,
    int32_t gx1,
    int32_t gy1,
    int32_t *col_out,
    int32_t *row_out
) {
    if (cell_table == nullptr) {
        return false;
    }
    if (gy0 == gy1) {
        int32_t col = gx0;
        if (gx1 < col) {
            col = gx1;
        }
        if (lookup_danish_cell_slot(cell_table, table_mask, col, gy0) != SIZE_MAX) {
            *col_out = col;
            *row_out = gy0;
            return true;
        }
        if (lookup_danish_cell_slot(cell_table, table_mask, col, gy0 - 1) != SIZE_MAX) {
            *col_out = col;
            *row_out = gy0 - 1;
            return true;
        }
        return false;
    }
    if (gx0 == gx1) {
        int32_t row = gy0;
        if (gy1 < row) {
            row = gy1;
        }
        if (lookup_danish_cell_slot(cell_table, table_mask, gx0, row) != SIZE_MAX) {
            *col_out = gx0;
            *row_out = row;
            return true;
        }
        if (lookup_danish_cell_slot(cell_table, table_mask, gx0 - 1, row) != SIZE_MAX) {
            *col_out = gx0 - 1;
            *row_out = row;
            return true;
        }
    }
    return false;
}

static bool cell_belongs_to_filled_2x2(
    const DanishCellHashSlot *cell_table,
    size_t table_mask,
    int32_t col,
    int32_t row
) {
    static const int32_t base_dx[4] = {-1, 0, -1, 0};
    static const int32_t base_dy[4] = {-1, -1, 0, 0};
    for (size_t q = 0U; q < 4U; q += 1U) {
        const int32_t bx = col + base_dx[q];
        const int32_t by = row + base_dy[q];
        if (lookup_danish_cell_slot(cell_table, table_mask, bx, by) != SIZE_MAX &&
            lookup_danish_cell_slot(cell_table, table_mask, bx + 1, by) != SIZE_MAX &&
            lookup_danish_cell_slot(cell_table, table_mask, bx, by + 1) != SIZE_MAX &&
            lookup_danish_cell_slot(cell_table, table_mask, bx + 1, by + 1) != SIZE_MAX) {
            return true;
        }
    }
    return false;
}

static size_t count_unvisited_corridor_deg4(
    const DanishCellHashSlot *cell_table,
    size_t table_mask,
    const uint8_t *visited,
    const uint8_t *in_2x2,
    int32_t col,
    int32_t row
) {
    static const int32_t dx4[4] = {1, -1, 0, 0};
    static const int32_t dy4[4] = {0, 0, 1, -1};
    size_t deg = 0U;
    for (size_t d = 0U; d < 4U; d += 1U) {
        const size_t slot = lookup_danish_cell_slot(cell_table, table_mask, col + dx4[d], row + dy4[d]);
        if (slot != SIZE_MAX) {
            const size_t idx = cell_table[slot].cell_index;
            if (visited[idx] == 0U && in_2x2[idx] == 0U) {
                deg += 1U;
            }
        }
    }
    return deg;
}

/* Partition component into clean parallel rows for 2x2+ dense blocks + continuous 2D 90-deg paths for 1-cell lines. */
static bool extract_zigzag_paths_for_component(
    const CrossGridCell *sorted_h,
    const CrossGridCell *sorted_v,
    size_t cell_count,
    bool prefer_vertical,
    const DanishCellHashSlot *cell_table,
    size_t table_mask,
    CrossGridCell **zigzag_cells_out,
    DanishRun **runs_out,
    size_t *run_count_out
) {
    bool succeeded = false;
    uint8_t *in_2x2 = nullptr;
    uint8_t *visited = nullptr;
    CrossGridCell *dense_h = nullptr;
    CrossGridCell *dense_v = nullptr;
    CrossGridCell *packed_cells = nullptr;
    DanishRun *runs = nullptr;

    size_t cell_bytes = 0U;
    size_t run_bytes = 0U;
    if (ckd_mul(&cell_bytes, cell_count, sizeof(CrossGridCell)) ||
        ckd_mul(&run_bytes, cell_count, sizeof(DanishRun))) {
        goto cleanup;
    }

    in_2x2 = (uint8_t *)calloc(cell_count, sizeof(uint8_t));
    visited = (uint8_t *)calloc(cell_count, sizeof(uint8_t));
    dense_h = (CrossGridCell *)malloc(cell_bytes);
    dense_v = (CrossGridCell *)malloc(cell_bytes);
    packed_cells = (CrossGridCell *)malloc(cell_bytes);
    runs = (DanishRun *)calloc(cell_count, sizeof(DanishRun));
    if (in_2x2 == nullptr || visited == nullptr || dense_h == nullptr ||
        dense_v == nullptr || packed_cells == nullptr || runs == nullptr) {
        goto cleanup;
    }

    size_t dense_count = 0U;
    for (size_t idx = 0U; idx < cell_count; idx += 1U) {
        if (cell_belongs_to_filled_2x2(cell_table, table_mask, sorted_h[idx].column, sorted_h[idx].row)) {
            in_2x2[idx] = 1U;
            dense_h[dense_count] = sorted_h[idx];
            dense_count += 1U;
        }
    }

    size_t packed_count = 0U;
    size_t run_count = 0U;

    /* Phase 1: Slice 2x2+ dense interior cells into clean parallel horizontal/vertical zigzag runs. */
    if (dense_count > 0U) {
        size_t dv_count = 0U;
        for (size_t idx = 0U; idx < cell_count; idx += 1U) {
            const size_t slot =
                lookup_danish_cell_slot(cell_table, table_mask, sorted_v[idx].column, sorted_v[idx].row);
            if (slot != SIZE_MAX && in_2x2[cell_table[slot].cell_index] != 0U) {
                dense_v[dv_count] = sorted_v[idx];
                dv_count += 1U;
            }
        }
        size_t dh_runs = 0U;
        size_t s = 0U;
        while (s < dense_count) {
            const int32_t r = dense_h[s].row;
            int32_t ec = dense_h[s].column;
            s += 1U;
            while (s < dense_count && dense_h[s].row == r && dense_h[s].column == ec + 1) {
                ec = dense_h[s].column;
                s += 1U;
            }
            dh_runs += 1U;
        }
        size_t dv_runs = 0U;
        s = 0U;
        while (s < dv_count) {
            const int32_t c = dense_v[s].column;
            int32_t er = dense_v[s].row;
            s += 1U;
            while (s < dv_count && dense_v[s].column == c && dense_v[s].row == er + 1) {
                er = dense_v[s].row;
                s += 1U;
            }
            dv_runs += 1U;
        }
        const bool dense_vertical = (dv_runs < dh_runs);
        s = 0U;
        if (!dense_vertical) {
            while (s < dense_count) {
                const size_t offset = packed_count;
                const int32_t r = dense_h[s].row;
                const int32_t sc = dense_h[s].column;
                int32_t ec = sc;
                packed_cells[packed_count] = dense_h[s];
                packed_count += 1U;
                const size_t first_slot = lookup_danish_cell_slot(cell_table, table_mask, sc, r);
                if (first_slot != SIZE_MAX) {
                    visited[cell_table[first_slot].cell_index] = 1U;
                }
                s += 1U;
                while (s < dense_count && dense_h[s].row == r && dense_h[s].column == ec + 1) {
                    ec = dense_h[s].column;
                    packed_cells[packed_count] = dense_h[s];
                    packed_count += 1U;
                    const size_t sl = lookup_danish_cell_slot(cell_table, table_mask, ec, r);
                    if (sl != SIZE_MAX) {
                        visited[cell_table[sl].cell_index] = 1U;
                    }
                    s += 1U;
                }
                runs[run_count] = (DanishRun){
                    .fixed_axis = r,
                    .span_start = sc,
                    .span_end = ec,
                    .path_offset = offset,
                    .path_count = packed_count - offset,
                    .is_vertical = false,
                    .visited = false
                };
                run_count += 1U;
            }
        } else {
            while (s < dv_count) {
                const size_t offset = packed_count;
                const int32_t c = dense_v[s].column;
                const int32_t sr = dense_v[s].row;
                int32_t er = sr;
                packed_cells[packed_count] = dense_v[s];
                packed_count += 1U;
                const size_t first_slot = lookup_danish_cell_slot(cell_table, table_mask, c, sr);
                if (first_slot != SIZE_MAX) {
                    visited[cell_table[first_slot].cell_index] = 1U;
                }
                s += 1U;
                while (s < dv_count && dense_v[s].column == c && dense_v[s].row == er + 1) {
                    er = dense_v[s].row;
                    packed_cells[packed_count] = dense_v[s];
                    packed_count += 1U;
                    const size_t sl = lookup_danish_cell_slot(cell_table, table_mask, c, er);
                    if (sl != SIZE_MAX) {
                        visited[cell_table[sl].cell_index] = 1U;
                    }
                    s += 1U;
                }
                runs[run_count] = (DanishRun){
                    .fixed_axis = c,
                    .span_start = sr,
                    .span_end = er,
                    .path_offset = offset,
                    .path_count = packed_count - offset,
                    .is_vertical = true,
                    .visited = false
                };
                run_count += 1U;
            }
        }
    }

    /* Phase 2: Trace 1-cell-wide lines, 90-degree corners, hollow frames, and fine staircases continuously. */
    static const int32_t h_pref_dx[4] = {1, -1, 0, 0};
    static const int32_t h_pref_dy[4] = {0, 0, 1, -1};
    static const int32_t v_pref_dx[4] = {0, 0, 1, -1};
    static const int32_t v_pref_dy[4] = {1, -1, 0, 0};
    const int32_t *pref_dx = h_pref_dx;
    const int32_t *pref_dy = h_pref_dy;
    if (prefer_vertical) {
        pref_dx = v_pref_dx;
        pref_dy = v_pref_dy;
    }

    while (packed_count < cell_count) {
        size_t seed_idx = SIZE_MAX;
        size_t seed_deg = 99U;
        for (size_t idx = 0U; idx < cell_count; idx += 1U) {
            if (visited[idx] != 0U || in_2x2[idx] != 0U) {
                continue;
            }
            const size_t deg = count_unvisited_corridor_deg4(
                cell_table,
                table_mask,
                visited,
                in_2x2,
                sorted_h[idx].column,
                sorted_h[idx].row
            );
            if (deg < seed_deg) {
                seed_deg = deg;
                seed_idx = idx;
                if (deg == 0U) {
                    break;
                }
            }
        }
        if (seed_idx == SIZE_MAX) {
            break;
        }

        const size_t path_offset = packed_count;
        size_t cur_idx = seed_idx;
        bool has_dir = false;
        int32_t dir_x = 0;
        int32_t dir_y = 0;

        while (true) {
            visited[cur_idx] = 1U;
            const CrossGridCell cur_cell = sorted_h[cur_idx];
            packed_cells[packed_count] = cur_cell;
            packed_count += 1U;

            size_t next_idx = SIZE_MAX;
            int32_t next_dx = 0;
            int32_t next_dy = 0;

            /* Prefer going straight to keep T-junction bars continuous. */
            if (has_dir) {
                const size_t straight_slot = lookup_danish_cell_slot(
                    cell_table,
                    table_mask,
                    cur_cell.column + dir_x,
                    cur_cell.row + dir_y
                );
                if (straight_slot != SIZE_MAX) {
                    const size_t cand = cell_table[straight_slot].cell_index;
                    if (visited[cand] == 0U && in_2x2[cand] == 0U) {
                        next_idx = cand;
                        next_dx = dir_x;
                        next_dy = dir_y;
                    }
                }
            }

            /* At a 90-degree corner or start of corridor, pick the cleanest unvisited corridor neighbor. */
            if (next_idx == SIZE_MAX) {
                size_t best_nbr_deg = 99U;
                for (size_t d = 0U; d < 4U; d += 1U) {
                    const size_t slot = lookup_danish_cell_slot(
                        cell_table,
                        table_mask,
                        cur_cell.column + pref_dx[d],
                        cur_cell.row + pref_dy[d]
                    );
                    if (slot == SIZE_MAX) {
                        continue;
                    }
                    const size_t cand = cell_table[slot].cell_index;
                    if (visited[cand] != 0U || in_2x2[cand] != 0U) {
                        continue;
                    }
                    const size_t nbr_deg = count_unvisited_corridor_deg4(
                        cell_table,
                        table_mask,
                        visited,
                        in_2x2,
                        sorted_h[cand].column,
                        sorted_h[cand].row
                    );
                    if (next_idx == SIZE_MAX || nbr_deg < best_nbr_deg) {
                        best_nbr_deg = nbr_deg;
                        next_idx = cand;
                        next_dx = pref_dx[d];
                        next_dy = pref_dy[d];
                    }
                }
            }

            if (next_idx == SIZE_MAX) {
                break;
            }
            cur_idx = next_idx;
            dir_x = next_dx;
            dir_y = next_dy;
            has_dir = true;
        }

        runs[run_count] = (DanishRun){
            .fixed_axis = packed_cells[path_offset].row,
            .span_start = packed_cells[path_offset].column,
            .span_end = packed_cells[packed_count - 1U].column,
            .path_offset = path_offset,
            .path_count = packed_count - path_offset,
            .is_vertical = false,
            .visited = false
        };
        run_count += 1U;
    }

    *zigzag_cells_out = packed_cells;
    *runs_out = runs;
    *run_count_out = run_count;
    packed_cells = nullptr;
    runs = nullptr;
    succeeded = true;

cleanup:
    free(runs);
    free(packed_cells);
    free(dense_v);
    free(dense_h);
    free(visited);
    free(in_2x2);
    return succeeded;
}

/* Route one 8-connected component of same-color crosses with Danish sweeps or 2D Zigzag paths + grid BFS. */
static bool build_danish_chain_for_component(
    const CrossGridCell *component_cells,
    size_t component_cell_count,
    CrossGridInfo profile,
    StitchDesign *chain_points_out
) {
    bool succeeded = false;
    CrossGridCell *sorted_h = nullptr;
    CrossGridCell *sorted_v = nullptr;
    CrossGridCell *zigzag_cells = nullptr;
    DanishCellHashSlot *comp_cell_table = nullptr;
    DanishRun *runs = nullptr;
    DanishGridVertex *vertices = nullptr;
    int32_t *vertex_hash_slots = nullptr;
    int32_t *vertex_run_head = nullptr;
    DanishRunEndpoint *endpoints = nullptr;
    int32_t *bfs_queue = nullptr;
    int32_t *bfs_parent = nullptr;
    uint32_t *bfs_stamp = nullptr;
    int32_t *path_vertices = nullptr;

    chain_points_out->point_count = 0U;
    if (component_cell_count == 0U) {
        return true;
    }

    size_t cell_bytes = 0U;
    if (ckd_mul(&cell_bytes, component_cell_count, sizeof(CrossGridCell))) {
        goto cleanup;
    }
    sorted_h = (CrossGridCell *)malloc(cell_bytes);
    sorted_v = (CrossGridCell *)malloc(cell_bytes);
    if (sorted_h == nullptr || sorted_v == nullptr) {
        goto cleanup;
    }
    memcpy(sorted_h, component_cells, cell_bytes);
    memcpy(sorted_v, component_cells, cell_bytes);
    qsort(sorted_h, component_cell_count, sizeof(CrossGridCell), compare_cells_horizontal);
    qsort(sorted_v, component_cell_count, sizeof(CrossGridCell), compare_cells_vertical);

    size_t comp_table_target = 0U;
    if (ckd_mul(&comp_table_target, component_cell_count, (size_t)2U)) {
        goto cleanup;
    }
    const size_t comp_table_cap = compute_power_of_two_buckets(comp_table_target, 2097152U);
    const size_t comp_table_mask = comp_table_cap - 1U;
    comp_cell_table = (DanishCellHashSlot *)calloc(comp_table_cap, sizeof(DanishCellHashSlot));
    if (comp_cell_table == nullptr) {
        goto cleanup;
    }
    for (size_t idx = 0U; idx < component_cell_count; idx += 1U) {
        size_t slot = (size_t)hash_two_int32(sorted_h[idx].column, sorted_h[idx].row) & comp_table_mask;
        for (size_t probe = 0U; probe <= comp_table_mask; probe += 1U) {
            if (!comp_cell_table[slot].occupied) {
                comp_cell_table[slot] = (DanishCellHashSlot){
                    .column = sorted_h[idx].column,
                    .row = sorted_h[idx].row,
                    .component_id = 0,
                    .cell_index = idx,
                    .occupied = true
                };
                break;
            }
            slot = (slot + 1U) & comp_table_mask;
        }
    }

    size_t horizontal_run_count = 0U;
    size_t scan_index = 0U;
    while (scan_index < component_cell_count) {
        const int32_t row = sorted_h[scan_index].row;
        int32_t end_col = sorted_h[scan_index].column;
        scan_index += 1U;
        while (scan_index < component_cell_count &&
               sorted_h[scan_index].row == row &&
               sorted_h[scan_index].column == end_col + 1) {
            end_col = sorted_h[scan_index].column;
            scan_index += 1U;
        }
        horizontal_run_count += 1U;
    }

    size_t vertical_run_count = 0U;
    scan_index = 0U;
    while (scan_index < component_cell_count) {
        const int32_t col = sorted_v[scan_index].column;
        int32_t end_row = sorted_v[scan_index].row;
        scan_index += 1U;
        while (scan_index < component_cell_count &&
               sorted_v[scan_index].column == col &&
               sorted_v[scan_index].row == end_row + 1) {
            end_row = sorted_v[scan_index].row;
            scan_index += 1U;
        }
        vertical_run_count += 1U;
    }

    const bool use_vertical_runs = (vertical_run_count < horizontal_run_count);
    size_t run_count = 0U;

    if (profile.route_mode == CROSS_ROUTE_ZIGZAG) {
        if (!extract_zigzag_paths_for_component(
                sorted_h,
                sorted_v,
                component_cell_count,
                use_vertical_runs,
                comp_cell_table,
                comp_table_mask,
                &zigzag_cells,
                &runs,
                &run_count
            ) ||
            run_count == 0U) {
            goto cleanup;
        }
    } else {
        run_count = horizontal_run_count;
        if (use_vertical_runs) {
            run_count = vertical_run_count;
        }
        size_t run_bytes = 0U;
        if (ckd_mul(&run_bytes, run_count, sizeof(DanishRun))) {
            goto cleanup;
        }
        runs = (DanishRun *)calloc(run_count, sizeof(DanishRun));
        if (runs == nullptr) {
            goto cleanup;
        }

        size_t write_run = 0U;
        scan_index = 0U;
        if (!use_vertical_runs) {
            while (scan_index < component_cell_count && write_run < run_count) {
                const int32_t row = sorted_h[scan_index].row;
                const int32_t start_col = sorted_h[scan_index].column;
                int32_t end_col = start_col;
                scan_index += 1U;
                while (scan_index < component_cell_count &&
                       sorted_h[scan_index].row == row &&
                       sorted_h[scan_index].column == end_col + 1) {
                    end_col = sorted_h[scan_index].column;
                    scan_index += 1U;
                }
                runs[write_run] = (DanishRun){
                    .fixed_axis = row,
                    .span_start = start_col,
                    .span_end = end_col,
                    .is_vertical = false,
                    .visited = false
                };
                write_run += 1U;
            }
        } else {
            while (scan_index < component_cell_count && write_run < run_count) {
                const int32_t col = sorted_v[scan_index].column;
                const int32_t start_row = sorted_v[scan_index].row;
                int32_t end_row = start_row;
                scan_index += 1U;
                while (scan_index < component_cell_count &&
                       sorted_v[scan_index].column == col &&
                       sorted_v[scan_index].row == end_row + 1) {
                    end_row = sorted_v[scan_index].row;
                    scan_index += 1U;
                }
                runs[write_run] = (DanishRun){
                    .fixed_axis = col,
                    .span_start = start_row,
                    .span_end = end_row,
                    .is_vertical = true,
                    .visited = false
                };
                write_run += 1U;
            }
        }
    }

    if (run_count == 1U) {
        if (!emit_danish_run(chain_points_out, runs[0], zigzag_cells, profile, 0U)) {
            goto cleanup;
        }
        succeeded = true;
        goto cleanup;
    }

    /* Build compact orthogonal grid-corner graph G(component) for shortest transitions. */
    size_t max_vertices = 0U;
    size_t hash_target = 0U;
    if (ckd_mul(&max_vertices, component_cell_count, (size_t)4U) ||
        ckd_mul(&hash_target, max_vertices, (size_t)2U)) {
        goto cleanup;
    }
    const size_t hash_capacity = compute_power_of_two_buckets(hash_target, 4194304U);
    const size_t hash_mask = hash_capacity - 1U;

    size_t max_orients_per_run = 2U;
    if (profile.route_mode == CROSS_ROUTE_ZIGZAG) {
        max_orients_per_run = 4U;
    }
    size_t endpoint_capacity = 0U;
    size_t vertex_bytes = 0U;
    size_t hash_bytes = 0U;
    size_t int_vertex_bytes = 0U;
    size_t stamp_bytes = 0U;
    size_t endpoint_bytes = 0U;
    if (ckd_mul(&endpoint_capacity, run_count, max_orients_per_run) ||
        ckd_mul(&vertex_bytes, max_vertices, sizeof(DanishGridVertex)) ||
        ckd_mul(&hash_bytes, hash_capacity, sizeof(int32_t)) ||
        ckd_mul(&int_vertex_bytes, max_vertices, sizeof(int32_t)) ||
        ckd_mul(&stamp_bytes, max_vertices, sizeof(uint32_t)) ||
        ckd_mul(&endpoint_bytes, endpoint_capacity, sizeof(DanishRunEndpoint))) {
        goto cleanup;
    }

    vertices = (DanishGridVertex *)calloc(max_vertices, sizeof(DanishGridVertex));
    vertex_hash_slots = (int32_t *)malloc(hash_bytes);
    vertex_run_head = (int32_t *)malloc(int_vertex_bytes);
    endpoints = (DanishRunEndpoint *)malloc(endpoint_bytes);
    bfs_queue = (int32_t *)malloc(int_vertex_bytes);
    bfs_parent = (int32_t *)malloc(int_vertex_bytes);
    bfs_stamp = (uint32_t *)calloc(max_vertices, sizeof(uint32_t));
    path_vertices = (int32_t *)malloc(int_vertex_bytes);
    if (vertices == nullptr || vertex_hash_slots == nullptr || vertex_run_head == nullptr ||
        endpoints == nullptr || bfs_queue == nullptr || bfs_parent == nullptr ||
        bfs_stamp == nullptr || path_vertices == nullptr) {
        goto cleanup;
    }

    for (size_t slot = 0U; slot < hash_capacity; slot += 1U) {
        vertex_hash_slots[slot] = -1;
    }
    size_t vertex_count = 0U;
    for (size_t cell_index = 0U; cell_index < component_cell_count; cell_index += 1U) {
        const int32_t col = component_cells[cell_index].column;
        const int32_t row = component_cells[cell_index].row;
        /* Edge mask bits: 1=+X, 2=-X, 4=+Y, 8=-Y. */
        if (insert_danish_vertex(vertices, &vertex_count, max_vertices, vertex_hash_slots, hash_mask, col, row, 1U | 4U) < 0 ||
            insert_danish_vertex(vertices, &vertex_count, max_vertices, vertex_hash_slots, hash_mask, col + 1, row, 2U | 4U) < 0 ||
            insert_danish_vertex(vertices, &vertex_count, max_vertices, vertex_hash_slots, hash_mask, col, row + 1, 1U | 8U) < 0 ||
            insert_danish_vertex(vertices, &vertex_count, max_vertices, vertex_hash_slots, hash_mask, col + 1, row + 1, 2U | 8U) < 0) {
            goto cleanup;
        }
    }

    for (size_t vertex_index = 0U; vertex_index < vertex_count; vertex_index += 1U) {
        vertex_run_head[vertex_index] = -1;
    }

    /* Insert endpoints in reverse run/orient order so lower run & orient 0 win distance-0 ties. */
    size_t endpoint_count = 0U;
    for (size_t reverse_step = run_count; reverse_step > 0U; reverse_step -= 1U) {
        const size_t run_index = reverse_step - 1U;
        uint8_t run_orients = 2U;
        if (profile.route_mode == CROSS_ROUTE_ZIGZAG && runs[run_index].path_count >= 2U) {
            run_orients = 4U;
        }
        for (uint8_t rev_o = run_orients; rev_o > 0U; rev_o -= 1U) {
            const uint8_t orient_code = (uint8_t)(rev_o - 1U);
            int32_t entry_gx = 0;
            int32_t entry_gy = 0;
            int32_t exit_gx = 0;
            int32_t exit_gy = 0;
            get_danish_run_endpoints(
                runs[run_index],
                zigzag_cells,
                profile,
                orient_code,
                &entry_gx,
                &entry_gy,
                &exit_gx,
                &exit_gy
            );
            const int32_t vertex_index =
                lookup_danish_vertex(vertices, vertex_hash_slots, hash_mask, entry_gx, entry_gy);
            if (vertex_index < 0 || endpoint_count >= endpoint_capacity) {
                goto cleanup;
            }
            endpoints[endpoint_count] = (DanishRunEndpoint){
                .run_index = run_index,
                .orient_code = orient_code,
                .next_endpoint = vertex_run_head[vertex_index]
            };
            vertex_run_head[vertex_index] = (int32_t)endpoint_count;
            endpoint_count += 1U;
        }
    }

    /* Choose Run 0 orientation (prefer 0, or first orientation with a distance-0 handoff to another run in Zigzag). */
    uint8_t first_orient = 0U;
    if (profile.route_mode == CROSS_ROUTE_ZIGZAG) {
        uint8_t run0_orients = 2U;
        if (runs[0].path_count >= 2U) {
            run0_orients = 4U;
        }
        for (uint8_t cand_o = 0U; cand_o < run0_orients; cand_o += 1U) {
            int32_t c_en_x = 0;
            int32_t c_en_y = 0;
            int32_t c_ex_x = 0;
            int32_t c_ex_y = 0;
            get_danish_run_endpoints(
                runs[0],
                zigzag_cells,
                profile,
                cand_o,
                &c_en_x,
                &c_en_y,
                &c_ex_x,
                &c_ex_y
            );
            const int32_t ex_v = lookup_danish_vertex(vertices, vertex_hash_slots, hash_mask, c_ex_x, c_ex_y);
            bool hits_other = false;
            if (ex_v >= 0) {
                int32_t ep_i = vertex_run_head[ex_v];
                while (ep_i >= 0) {
                    if (endpoints[ep_i].run_index != 0U) {
                        hits_other = true;
                        break;
                    }
                    ep_i = endpoints[ep_i].next_endpoint;
                }
            }
            if (hits_other) {
                first_orient = cand_o;
                break;
            }
        }
    }

    int32_t first_entry_gx = 0;
    int32_t first_entry_gy = 0;
    int32_t current_exit_gx = 0;
    int32_t current_exit_gy = 0;
    get_danish_run_endpoints(
        runs[0],
        zigzag_cells,
        profile,
        first_orient,
        &first_entry_gx,
        &first_entry_gy,
        &current_exit_gx,
        &current_exit_gy
    );
    if (!emit_danish_run(chain_points_out, runs[0], zigzag_cells, profile, first_orient)) {
        goto cleanup;
    }
    runs[0].visited = true;

    int32_t current_vertex =
        lookup_danish_vertex(vertices, vertex_hash_slots, hash_mask, current_exit_gx, current_exit_gy);
    if (current_vertex < 0) {
        goto cleanup;
    }

    uint32_t current_stamp = 0U;
    static const int32_t step_delta_x[4] = {1, -1, 0, 0};
    static const int32_t step_delta_y[4] = {0, 0, 1, -1};

    for (size_t visited_runs = 1U; visited_runs < run_count; visited_runs += 1U) {
        current_stamp += 1U;
        if (current_stamp == 0U) {
            memset(bfs_stamp, 0, stamp_bytes);
            current_stamp = 1U;
        }

        size_t queue_head = 0U;
        size_t queue_tail = 0U;
        bfs_queue[queue_tail] = current_vertex;
        queue_tail += 1U;
        bfs_stamp[current_vertex] = current_stamp;
        bfs_parent[current_vertex] = -1;

        bool found_next = false;
        int32_t target_vertex = -1;
        size_t chosen_run = 0U;
        uint8_t chosen_orient = 0U;

        while (queue_head < queue_tail) {
            const int32_t vertex_index = bfs_queue[queue_head];
            queue_head += 1U;

            int32_t endpoint_index = vertex_run_head[vertex_index];
            while (endpoint_index >= 0) {
                const DanishRunEndpoint endpoint = endpoints[endpoint_index];
                if (!runs[endpoint.run_index].visited) {
                    found_next = true;
                    target_vertex = vertex_index;
                    chosen_run = endpoint.run_index;
                    chosen_orient = endpoint.orient_code;
                    break;
                }
                endpoint_index = endpoint.next_endpoint;
            }
            if (found_next) {
                break;
            }

            const DanishGridVertex vertex_data = vertices[vertex_index];
            for (size_t dir_index = 0U; dir_index < 4U; dir_index += 1U) {
                if ((vertex_data.edge_mask & (1U << dir_index)) == 0U) {
                    continue;
                }
                const int32_t next_vertex = lookup_danish_vertex(
                    vertices,
                    vertex_hash_slots,
                    hash_mask,
                    vertex_data.grid_x + step_delta_x[dir_index],
                    vertex_data.grid_y + step_delta_y[dir_index]
                );
                if (next_vertex >= 0 && bfs_stamp[next_vertex] != current_stamp) {
                    bfs_stamp[next_vertex] = current_stamp;
                    bfs_parent[next_vertex] = vertex_index;
                    bfs_queue[queue_tail] = next_vertex;
                    queue_tail += 1U;
                }
            }
        }

        if (!found_next || target_vertex < 0) {
            goto cleanup;
        }

        /* Emit shortest transition from current_vertex to target_vertex (hidden Center-V in Center style). */
        if (target_vertex != current_vertex) {
            size_t path_len = 0U;
            int32_t trace_vertex = target_vertex;
            while (trace_vertex >= 0 && trace_vertex != current_vertex && path_len < vertex_count) {
                path_vertices[path_len] = trace_vertex;
                path_len += 1U;
                trace_vertex = bfs_parent[trace_vertex];
            }
            int32_t prev_gx = vertices[current_vertex].grid_x;
            int32_t prev_gy = vertices[current_vertex].grid_y;
            for (size_t reverse_idx = path_len; reverse_idx > 0U; reverse_idx -= 1U) {
                const DanishGridVertex step_vertex = vertices[path_vertices[reverse_idx - 1U]];
                int32_t host_col = 0;
                int32_t host_row = 0;
                if (profile.cross_style == CROSS_STYLE_CENTER &&
                    find_host_cell_for_grid_edge(
                        comp_cell_table,
                        comp_table_mask,
                        prev_gx,
                        prev_gy,
                        step_vertex.grid_x,
                        step_vertex.grid_y,
                        &host_col,
                        &host_row
                    )) {
                    if (!append_grid_corner_via_cell_style(
                            chain_points_out,
                            profile,
                            step_vertex.grid_x,
                            step_vertex.grid_y,
                            host_col,
                            host_row
                        )) {
                        goto cleanup;
                    }
                } else {
                    const StitchPoint step_pt =
                        grid_corner_to_world_point(profile, step_vertex.grid_x, step_vertex.grid_y);
                    if (!append_point_avoiding_micro(
                            chain_points_out,
                            step_pt.position_x,
                            step_pt.position_y,
                            true
                        )) {
                        goto cleanup;
                    }
                }
                prev_gx = step_vertex.grid_x;
                prev_gy = step_vertex.grid_y;
            }
        }

        if (!emit_danish_run(chain_points_out, runs[chosen_run], zigzag_cells, profile, chosen_orient)) {
            goto cleanup;
        }
        runs[chosen_run].visited = true;

        int32_t ignored_entry_gx = 0;
        int32_t ignored_entry_gy = 0;
        int32_t next_exit_gx = 0;
        int32_t next_exit_gy = 0;
        get_danish_run_endpoints(
            runs[chosen_run],
            zigzag_cells,
            profile,
            chosen_orient,
            &ignored_entry_gx,
            &ignored_entry_gy,
            &next_exit_gx,
            &next_exit_gy
        );
        current_vertex =
            lookup_danish_vertex(vertices, vertex_hash_slots, hash_mask, next_exit_gx, next_exit_gy);
        if (current_vertex < 0) {
            goto cleanup;
        }
    }

    succeeded = true;

cleanup:
    free(path_vertices);
    free(bfs_stamp);
    free(bfs_parent);
    free(bfs_queue);
    free(endpoints);
    free(vertex_run_head);
    free(vertex_hash_slots);
    free(vertices);
    free(runs);
    free(comp_cell_table);
    free(zigzag_cells);
    free(sorted_v);
    free(sorted_h);
    return succeeded;
}

/* Partition cells of one color into 8-connected components and emit one Danish chain per component. */
static bool build_danish_chains_for_cells(
    const CrossGridCell *cells,
    size_t cell_count,
    CrossGridInfo profile,
    size_t color_block_index,
    bool lock_start,
    bool lock_end,
    StitchDesign *destination
) {
    bool succeeded = false;
    DanishCellHashSlot *cell_table = nullptr;
    size_t *bfs_queue = nullptr;
    CrossGridCell *component_cells = nullptr;
    size_t *component_offsets = nullptr;
    bool *component_emitted = nullptr;
    StitchDesign component_points = {};

    if (cell_count == 0U) {
        return true;
    }

    size_t table_target = 0U;
    if (ckd_mul(&table_target, cell_count, (size_t)2U)) {
        goto cleanup;
    }
    const size_t table_capacity = compute_power_of_two_buckets(table_target, 2097152U);
    const size_t table_mask = table_capacity - 1U;

    size_t slot_bytes = 0U;
    size_t queue_bytes = 0U;
    size_t cell_bytes = 0U;
    size_t offset_bytes = 0U;
    if (ckd_mul(&slot_bytes, table_capacity, sizeof(DanishCellHashSlot)) ||
        ckd_mul(&queue_bytes, cell_count, sizeof(size_t)) ||
        ckd_mul(&cell_bytes, cell_count, sizeof(CrossGridCell)) ||
        ckd_mul(&offset_bytes, cell_count + 1U, sizeof(size_t))) {
        goto cleanup;
    }

    cell_table = (DanishCellHashSlot *)calloc(table_capacity, sizeof(DanishCellHashSlot));
    bfs_queue = (size_t *)malloc(queue_bytes);
    component_cells = (CrossGridCell *)malloc(cell_bytes);
    component_offsets = (size_t *)malloc(offset_bytes);
    component_emitted = (bool *)calloc(cell_count, sizeof(bool));
    if (cell_table == nullptr || bfs_queue == nullptr || component_cells == nullptr ||
        component_offsets == nullptr || component_emitted == nullptr) {
        goto cleanup;
    }

    /* Deduplicate input cells and store them in the hash table. */
    size_t unique_count = 0U;
    for (size_t input_index = 0U; input_index < cell_count; input_index += 1U) {
        const int32_t col = cells[input_index].column;
        const int32_t row = cells[input_index].row;
        size_t slot = (size_t)hash_two_int32(col, row) & table_mask;
        for (size_t probe = 0U; probe <= table_mask; probe += 1U) {
            if (!cell_table[slot].occupied) {
                cell_table[slot] = (DanishCellHashSlot){
                    .column = col,
                    .row = row,
                    .component_id = -1,
                    .cell_index = unique_count,
                    .occupied = true
                };
                unique_count += 1U;
                break;
            }
            if (cell_table[slot].column == col && cell_table[slot].row == row) {
                break;
            }
            slot = (slot + 1U) & table_mask;
        }
    }

    if (unique_count == 0U) {
        succeeded = true;
        goto cleanup;
    }

    static const int32_t neighbor_dx[8] = {1, -1, 0, 0, 1, -1, 1, -1};
    static const int32_t neighbor_dy[8] = {0, 0, 1, -1, 1, 1, -1, -1};

    size_t component_count = 0U;
    size_t packed_count = 0U;
    component_offsets[0] = 0U;

    for (size_t seed_slot = 0U; seed_slot < table_capacity; seed_slot += 1U) {
        if (!cell_table[seed_slot].occupied || cell_table[seed_slot].component_id >= 0) {
            continue;
        }
        const int32_t comp_id = (int32_t)component_count;
        size_t queue_head = 0U;
        size_t queue_tail = 0U;
        cell_table[seed_slot].component_id = comp_id;
        bfs_queue[queue_tail] = seed_slot;
        queue_tail += 1U;

        while (queue_head < queue_tail) {
            const size_t current_slot = bfs_queue[queue_head];
            queue_head += 1U;
            const int32_t col = cell_table[current_slot].column;
            const int32_t row = cell_table[current_slot].row;
            component_cells[packed_count] = (CrossGridCell){.column = col, .row = row};
            packed_count += 1U;

            for (size_t dir_index = 0U; dir_index < 8U; dir_index += 1U) {
                const size_t neighbor_slot = lookup_danish_cell_slot(
                    cell_table,
                    table_mask,
                    col + neighbor_dx[dir_index],
                    row + neighbor_dy[dir_index]
                );
                if (neighbor_slot != SIZE_MAX && cell_table[neighbor_slot].component_id < 0) {
                    cell_table[neighbor_slot].component_id = comp_id;
                    bfs_queue[queue_tail] = neighbor_slot;
                    queue_tail += 1U;
                }
            }
        }
        component_count += 1U;
        component_offsets[component_count] = packed_count;
    }

    /* Order disconnected components by nearest-neighbor from top-leftmost start to minimize jumps. */
    size_t next_component = 0U;
    for (size_t comp_idx = 1U; comp_idx < component_count; comp_idx += 1U) {
        const CrossGridCell best_cell = component_cells[component_offsets[next_component]];
        const CrossGridCell cand_cell = component_cells[component_offsets[comp_idx]];
        if (compare_cells_horizontal(&cand_cell, &best_cell) < 0) {
            next_component = comp_idx;
        }
    }

    StitchPoint last_end_point = {};
    bool has_last_end = false;

    for (size_t emitted = 0U; emitted < component_count; emitted += 1U) {
        if (emitted > 0U && has_last_end) {
            int64_t best_dist_sq = INT64_MAX;
            for (size_t comp_idx = 0U; comp_idx < component_count; comp_idx += 1U) {
                if (component_emitted[comp_idx]) {
                    continue;
                }
                const CrossGridCell rep = component_cells[component_offsets[comp_idx]];
                const StitchPoint rep_pt = grid_corner_to_world_point(profile, rep.column, rep.row);
                const int64_t dist_sq = point_distance_squared_i64(last_end_point, rep_pt);
                if (dist_sq < best_dist_sq) {
                    best_dist_sq = dist_sq;
                    next_component = comp_idx;
                }
            }
        }

        const size_t comp_start = component_offsets[next_component];
        const size_t comp_len = component_offsets[next_component + 1U] - comp_start;
        if (!build_danish_chain_for_component(
                &component_cells[comp_start],
                comp_len,
                profile,
                &component_points
            )) {
            goto cleanup;
        }
        if (component_points.point_count >= 2U) {
            if (!append_locked_subchain(
                    destination,
                    component_points.points,
                    0U,
                    component_points.point_count,
                    color_block_index,
                    lock_start,
                    lock_end
                )) {
                goto cleanup;
            }
            last_end_point = component_points.points[component_points.point_count - 1U];
            has_last_end = true;
        }
        component_emitted[next_component] = true;
    }

    succeeded = true;

cleanup:
    free_stitch_design(&component_points);
    free(component_emitted);
    free(component_offsets);
    free(component_cells);
    free(bfs_queue);
    free(cell_table);
    return succeeded;
}

static bool segment_is_grid_edge_for_pitch(
    StitchPoint start_point,
    StitchPoint end_point,
    int32_t pitch
) {
    int64_t abs_x = (int64_t)end_point.position_x - (int64_t)start_point.position_x;
    if (abs_x < 0LL) {
        abs_x = -abs_x;
    }
    int64_t abs_y = (int64_t)end_point.position_y - (int64_t)start_point.position_y;
    if (abs_y < 0LL) {
        abs_y = -abs_y;
    }
    int64_t err_x = abs_x - (int64_t)pitch;
    if (err_x < 0LL) {
        err_x = -err_x;
    }
    int64_t err_y = abs_y - (int64_t)pitch;
    if (err_y < 0LL) {
        err_y = -err_y;
    }
    return (abs_x <= 2LL && err_y <= 2LL) || (abs_y <= 2LL && err_x <= 2LL);
}

/* Extract unique cells from a pure uniform cross-stitch chain matching profile. */
static bool extract_pure_uniform_cross_cells(
    const StitchDesign *design,
    size_t chain_index,
    CrossGridInfo profile,
    CrossGridCell **cells_io,
    size_t *cell_count_io,
    size_t *cell_capacity_io,
    int32_t neighbor_target_col,
    int32_t neighbor_target_row,
    bool *touches_target_out
) {
    constexpr size_t MAX_INLINE_DANISH_CELLS = 2048U;
    bool succeeded = false;
    CrossCellStat *cell_table = nullptr;
    *touches_target_out = false;

    const StitchChain chain = design->chains[chain_index];
    if (chain.point_count < 4U) {
        return false;
    }
    const StitchPoint *pts = &design->points[chain.point_offset];
    size_t body_start = 0U;
    size_t body_end = chain.point_count;
    bool has_start_lock = false;
    bool has_end_lock = false;
    detect_chain_lock_bounds(
        pts,
        chain.point_count,
        chain.start_was_cut,
        chain.end_was_cut,
        &body_start,
        &body_end,
        &has_start_lock,
        &has_end_lock
    );
    if (body_end <= body_start + 2U) {
        return false;
    }

    const int32_t pitch = profile.cross_pitch_units;
    const size_t body_segments = body_end - body_start - 1U;
    const size_t table_capacity = compute_power_of_two_buckets(body_segments + 16U, 16384U);
    const size_t table_mask = table_capacity - 1U;
    const size_t max_occupied = table_capacity / 2U;
    size_t occupied = 0U;

    cell_table = (CrossCellStat *)calloc(table_capacity, sizeof(CrossCellStat));
    if (cell_table == nullptr) {
        goto cleanup;
    }

    for (size_t local_idx = body_start; local_idx + 1U < body_end; local_idx += 1U) {
        const StitchPoint start_pt = pts[local_idx];
        const StitchPoint end_pt = pts[local_idx + 1U];
        int32_t seg_pitch = 0;
        if (measure_diagonal_pitch(start_pt, end_pt, &seg_pitch)) {
            int32_t pitch_err = seg_pitch - pitch;
            if (pitch_err < 0) {
                pitch_err = -pitch_err;
            }
            if (pitch_err > 2) {
                goto cleanup;
            }
            const int32_t mid_x =
                (int32_t)(((int64_t)start_pt.position_x + (int64_t)end_pt.position_x) / 2LL);
            const int32_t mid_y =
                (int32_t)(((int64_t)start_pt.position_y + (int64_t)end_pt.position_y) / 2LL);
            int32_t col = 0;
            int32_t row = 0;
            world_to_grid_cell(mid_x, mid_y, profile, &col, &row);
            CrossCellStat *slot = find_or_insert_cross_cell_stat(
                cell_table,
                table_mask,
                &occupied,
                max_occupied,
                chain.color_block_index,
                col,
                row
            );
            if (slot == nullptr || occupied > MAX_INLINE_DANISH_CELLS) {
                goto cleanup;
            }
            if (diagonal_slope_code(start_pt, end_pt) == 1U) {
                if (slot->slash_count < UINT16_MAX) {
                    slot->slash_count += 1U;
                }
            } else if (slot->backslash_count < UINT16_MAX) {
                slot->backslash_count += 1U;
            }
            continue;
        }
        if (segment_is_grid_edge_for_pitch(start_pt, end_pt, pitch) ||
            is_cross_center_connector(start_pt, end_pt, pitch)) {
            continue;
        }
        goto cleanup;
    }

    if (occupied == 0U) {
        goto cleanup;
    }

    bool touches_target = false;
    for (size_t slot_index = 0U; slot_index < table_capacity; slot_index += 1U) {
        const CrossCellStat stat = cell_table[slot_index];
        if (!stat.is_occupied) {
            continue;
        }
        if ((int32_t)stat.slash_count != profile.cross_passes ||
            (int32_t)stat.backslash_count != profile.cross_passes) {
            goto cleanup;
        }
        if (cells_are_8_connected(stat.cell_col, stat.cell_row, neighbor_target_col, neighbor_target_row)) {
            touches_target = true;
        }
    }
    if (!touches_target) {
        succeeded = true;
        goto cleanup;
    }

    size_t needed_cells = 0U;
    if (ckd_add(&needed_cells, *cell_count_io, occupied) || needed_cells > MAX_INLINE_DANISH_CELLS) {
        goto cleanup;
    }
    if (needed_cells > *cell_capacity_io) {
        size_t next_cap = *cell_capacity_io;
        if (next_cap < 64U) {
            next_cap = 64U;
        }
        while (next_cap < needed_cells) {
            size_t doubled = 0U;
            if (ckd_mul(&doubled, next_cap, (size_t)2U)) {
                next_cap = needed_cells;
                break;
            }
            next_cap = doubled;
        }
        size_t alloc_bytes = 0U;
        if (ckd_mul(&alloc_bytes, next_cap, sizeof(CrossGridCell))) {
            goto cleanup;
        }
        CrossGridCell *grown = (CrossGridCell *)realloc(*cells_io, alloc_bytes);
        if (grown == nullptr) {
            goto cleanup;
        }
        *cells_io = grown;
        *cell_capacity_io = next_cap;
    }

    for (size_t slot_index = 0U; slot_index < table_capacity; slot_index += 1U) {
        const CrossCellStat stat = cell_table[slot_index];
        if (!stat.is_occupied) {
            continue;
        }
        (*cells_io)[*cell_count_io] = (CrossGridCell){
            .column = stat.cell_col,
            .row = stat.cell_row
        };
        *cell_count_io += 1U;
    }
    *touches_target_out = true;
    succeeded = true;

cleanup:
    free(cell_table);
    return succeeded;
}

static bool chain_has_point_near_cell(
    const StitchDesign *design,
    StitchChain chain,
    int32_t cell_x,
    int32_t cell_y,
    int32_t pitch
) {
    const int32_t margin = pitch + 4;
    const StitchPoint *pts = &design->points[chain.point_offset];
    for (size_t local_idx = 0U; local_idx < chain.point_count; local_idx += 1U) {
        if (point_is_in_cell_box(pts[local_idx], cell_x, cell_y, pitch, margin)) {
            return true;
        }
    }
    return false;
}

/* Merge 1..N adjacent pure-cross chains directly with (cell_column, cell_row) into one Danish chain. */
static bool try_draw_cross_merging_danish_chains(
    StitchDesign *design,
    CrossGridInfo profile,
    int32_t cell_column,
    int32_t cell_row,
    size_t color_block_index,
    size_t *updated_chain_index_out
) {
    constexpr size_t MAX_INLINE_DANISH_CELLS = 2048U;
    constexpr size_t MAX_TOUCHING_CHAINS = 16U;

    bool succeeded = false;
    CrossGridCell *merged_cells = nullptr;
    size_t merged_count = 0U;
    size_t merged_capacity = 0U;
    StitchDesign rebuilt = {};
    size_t matched_chains[MAX_TOUCHING_CHAINS] = {};
    size_t matched_chain_count = 0U;

    const int32_t pitch = profile.cross_pitch_units;
    const int32_t cell_x = profile.grid_origin_x + cell_column * pitch;
    const int32_t cell_y = profile.grid_origin_y + cell_row * pitch;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index != color_block_index || chain.point_count < 4U) {
            continue;
        }
        if (!chain_has_point_near_cell(design, chain, cell_x, cell_y, pitch)) {
            continue;
        }
        bool touches_target = false;
        if (!extract_pure_uniform_cross_cells(
                design,
                chain_index,
                profile,
                &merged_cells,
                &merged_count,
                &merged_capacity,
                cell_column,
                cell_row,
                &touches_target
            )) {
            /* Nearby chain is mixed/non-uniform; let safe fallback attachment handle it. */
            goto cleanup;
        }
        if (touches_target) {
            if (matched_chain_count >= MAX_TOUCHING_CHAINS) {
                goto cleanup;
            }
            matched_chains[matched_chain_count] = chain_index;
            matched_chain_count += 1U;
        }
    }

    if (matched_chain_count == 0U || merged_count + 1U > MAX_INLINE_DANISH_CELLS) {
        goto cleanup;
    }

    if (merged_count + 1U > merged_capacity) {
        size_t alloc_bytes = 0U;
        if (ckd_mul(&alloc_bytes, merged_count + 1U, sizeof(CrossGridCell))) {
            goto cleanup;
        }
        CrossGridCell *grown = (CrossGridCell *)realloc(merged_cells, alloc_bytes);
        if (grown == nullptr) {
            goto cleanup;
        }
        merged_cells = grown;
        merged_capacity = merged_count + 1U;
    }
    merged_cells[merged_count] = (CrossGridCell){
        .column = cell_column,
        .row = cell_row
    };
    merged_count += 1U;

    if (!build_danish_chains_for_cells(
            merged_cells,
            merged_count,
            profile,
            color_block_index,
            true,
            true,
            &rebuilt
        ) ||
        rebuilt.chain_count != 1U ||
        rebuilt.point_count < 2U) {
        goto cleanup;
    }

    const StitchChain new_meta = rebuilt.chains[0];
    const size_t primary_index = matched_chains[0];
    const StitchChain primary_chain = design->chains[primary_index];
    const bool can_replace_in_place =
        (matched_chain_count == 1U) &&
        (primary_chain.point_offset + primary_chain.point_count == design->point_count);

    size_t dest_offset = design->point_count;
    if (can_replace_in_place) {
        dest_offset = primary_chain.point_offset;
        design->point_count = primary_chain.point_offset;
    }

    size_t required_points = 0U;
    if (ckd_add(&required_points, dest_offset, new_meta.point_count) ||
        !design_reserve_points(design, required_points)) {
        if (can_replace_in_place) {
            design->point_count = primary_chain.point_offset + primary_chain.point_count;
        }
        goto cleanup;
    }
    memcpy(
        &design->points[dest_offset],
        &rebuilt.points[new_meta.point_offset],
        new_meta.point_count * sizeof(StitchPoint)
    );
    design->point_count = dest_offset + new_meta.point_count;
    design->chains[primary_index] = (StitchChain){
        .point_offset = dest_offset,
        .point_count = new_meta.point_count,
        .color_block_index = color_block_index,
        .start_was_cut = new_meta.start_was_cut,
        .end_was_cut = new_meta.end_was_cut
    };

    /* Drop secondary merged chains in reverse index order so earlier indices stay valid. */
    for (size_t reverse_idx = matched_chain_count; reverse_idx > 1U; reverse_idx -= 1U) {
        const size_t drop_index = matched_chains[reverse_idx - 1U];
        if (drop_index + 1U < design->chain_count) {
            memmove(
                &design->chains[drop_index],
                &design->chains[drop_index + 1U],
                (design->chain_count - drop_index - 1U) * sizeof(StitchChain)
            );
        }
        design->chain_count -= 1U;
    }

    if (!can_replace_in_place) {
        maybe_compact_orphaned_points(design);
    }
    *updated_chain_index_out = primary_index;
    succeeded = true;

cleanup:
    free_stitch_design(&rebuilt);
    free(merged_cells);
    return succeeded;
}

bool optimize_masked_cross_routing(
    const StitchDesign *source,
    CrossGridInfo grid,
    const uint8_t *segment_mask,
    size_t mask_length,
    StitchDesign *result,
    RouteOptimizeReport *report_out
) {
    bool succeeded = false;
    uint8_t *consumed = nullptr;
    CrossCellStat *cell_table = nullptr;
    CrossGridCell *group_cells = nullptr;
    RouteOptimizeReport report = {};

    init_stitch_design(result);
    if (report_out != nullptr) {
        *report_out = report;
    }
    if (source == nullptr || source->chain_count == 0U) {
        goto cleanup;
    }

    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    if (pitch > MAX_CROSS_PITCH_UNITS) {
        pitch = MAX_CROSS_PITCH_UNITS;
    }
    grid.cross_pitch_units = pitch;

    const DesignStats before_stats = compute_design_stats(source);
    report.chains_before = before_stats.chain_count;
    report.stitches_before = before_stats.stitch_count;
    report.jumps_before = before_stats.jump_count;

    const size_t total_segments = count_design_segments(source);
    if (total_segments == 0U) {
        goto cleanup;
    }

    const bool use_mask = (segment_mask != nullptr && mask_length > 0U);
    consumed = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    if (consumed == nullptr) {
        goto cleanup;
    }

    const size_t table_capacity = compute_power_of_two_buckets(total_segments / 2U + 32U, 1048576U);
    const size_t table_mask = table_capacity - 1U;
    const size_t max_occupied = table_capacity / 2U;
    size_t occupied = 0U;
    cell_table = (CrossCellStat *)calloc(table_capacity, sizeof(CrossCellStat));
    if (cell_table == nullptr) {
        goto cleanup;
    }

    /* Pass 1: Collect selected complete cross cells (slash + backslash) per color block. */
    size_t flat_segment = 0U;
    for (size_t chain_index = 0U; chain_index < source->chain_count; chain_index += 1U) {
        const StitchChain chain = source->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t chain_segments = chain.point_count - 1U;
        if (chain.color_block_index >= source->block_count ||
            !source->blocks[chain.color_block_index].enabled) {
            flat_segment += chain_segments;
            continue;
        }
        const StitchPoint *pts = &source->points[chain.point_offset];
        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            const size_t seg_id = flat_segment + local_index;
            if (use_mask && (seg_id >= mask_length || segment_mask[seg_id] == 0U)) {
                continue;
            }
            const StitchPoint p0 = pts[local_index];
            StitchPoint p1 = pts[local_index + 1U];
            int32_t seg_pitch = 0;
            bool is_diag = measure_diagonal_pitch(p0, p1, &seg_pitch);
            if (!is_diag && local_index + 1U < chain_segments) {
                const bool next_selected =
                    !use_mask || ((seg_id + 1U) < mask_length && segment_mask[seg_id + 1U] != 0U);
                if (next_selected &&
                    measure_paired_half_diagonal_pitch(p0, pts[local_index + 1U], pts[local_index + 2U], &seg_pitch)) {
                    p1 = pts[local_index + 2U];
                    is_diag = true;
                    local_index += 1U;
                }
            }
            if (!is_diag) {
                continue;
            }
            int32_t pitch_err = seg_pitch - pitch;
            if (pitch_err < 0) {
                pitch_err = -pitch_err;
            }
            if (pitch_err > 2) {
                continue;
            }
            const int32_t mid_x = (int32_t)(((int64_t)p0.position_x + (int64_t)p1.position_x) / 2LL);
            const int32_t mid_y = (int32_t)(((int64_t)p0.position_y + (int64_t)p1.position_y) / 2LL);
            int32_t col = 0;
            int32_t row = 0;
            world_to_grid_cell(mid_x, mid_y, grid, &col, &row);
            CrossCellStat *slot = find_or_insert_cross_cell_stat(
                cell_table,
                table_mask,
                &occupied,
                max_occupied,
                chain.color_block_index,
                col,
                row
            );
            if (slot != nullptr) {
                if (diagonal_slope_code(p0, p1) == 1U) {
                    if (slot->slash_count < UINT16_MAX) {
                        slot->slash_count += 1U;
                    }
                } else if (slot->backslash_count < UINT16_MAX) {
                    slot->backslash_count += 1U;
                }
            }
        }
        flat_segment += chain_segments;
    }

    size_t eligible_cross_count = 0U;
    for (size_t slot_index = 0U; slot_index < table_capacity; slot_index += 1U) {
        if (cell_table[slot_index].is_occupied &&
            cell_table[slot_index].slash_count > 0U &&
            cell_table[slot_index].backslash_count > 0U) {
            eligible_cross_count += 1U;
        }
    }
    if (eligible_cross_count == 0U) {
        goto cleanup;
    }

    /* Pass 2: Mark consumed cross diagonals, center connectors, short bridges, and old locks. */
    flat_segment = 0U;
    for (size_t chain_index = 0U; chain_index < source->chain_count; chain_index += 1U) {
        const StitchChain chain = source->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t chain_segments = chain.point_count - 1U;
        if (chain.color_block_index >= source->block_count ||
            !source->blocks[chain.color_block_index].enabled) {
            flat_segment += chain_segments;
            continue;
        }
        const StitchPoint *pts = &source->points[chain.point_offset];
        bool chain_has_consumed = false;

        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            const size_t seg_id = flat_segment + local_index;
            if (use_mask && (seg_id >= mask_length || segment_mask[seg_id] == 0U)) {
                continue;
            }
            const StitchPoint p0 = pts[local_index];
            StitchPoint p1 = pts[local_index + 1U];
            int32_t seg_pitch = 0;
            bool paired = false;
            bool is_diag = measure_diagonal_pitch(p0, p1, &seg_pitch);
            if (!is_diag && local_index + 1U < chain_segments) {
                const bool next_selected =
                    !use_mask || ((seg_id + 1U) < mask_length && segment_mask[seg_id + 1U] != 0U);
                if (next_selected &&
                    measure_paired_half_diagonal_pitch(p0, pts[local_index + 1U], pts[local_index + 2U], &seg_pitch)) {
                    p1 = pts[local_index + 2U];
                    is_diag = true;
                    paired = true;
                }
            }
            if (is_diag) {
                bool matched_eligible = false;
                int32_t pitch_err = seg_pitch - pitch;
                if (pitch_err < 0) {
                    pitch_err = -pitch_err;
                }
                if (pitch_err <= 2) {
                    const int32_t mid_x = (int32_t)(((int64_t)p0.position_x + (int64_t)p1.position_x) / 2LL);
                    const int32_t mid_y = (int32_t)(((int64_t)p0.position_y + (int64_t)p1.position_y) / 2LL);
                    int32_t col = 0;
                    int32_t row = 0;
                    world_to_grid_cell(mid_x, mid_y, grid, &col, &row);
                    size_t lookup_slot = (size_t)hash_block_and_cell(chain.color_block_index, col, row) & table_mask;
                    for (size_t probe = 0U; probe <= table_mask; probe += 1U) {
                        if (!cell_table[lookup_slot].is_occupied) {
                            break;
                        }
                        if (cell_table[lookup_slot].color_block_index == chain.color_block_index &&
                            cell_table[lookup_slot].cell_col == col &&
                            cell_table[lookup_slot].cell_row == row) {
                            if (cell_table[lookup_slot].slash_count > 0U &&
                                cell_table[lookup_slot].backslash_count > 0U) {
                                consumed[seg_id] = 1U;
                                if (paired) {
                                    consumed[seg_id + 1U] = 1U;
                                }
                                chain_has_consumed = true;
                                matched_eligible = true;
                            }
                            break;
                        }
                        lookup_slot = (lookup_slot + 1U) & table_mask;
                    }
                }
                if (matched_eligible) {
                    if (paired) {
                        local_index += 1U;
                    }
                    continue;
                }
                if (!paired) {
                    continue;
                }
                /* Unmatched paired half-diagonal (e.g. corner-crossing pair): test p0->pts[local_index+1] individually. */
                p1 = pts[local_index + 1U];
            }
            if (is_cross_center_connector(p0, p1, pitch)) {
                const int32_t mid_x = (int32_t)(((int64_t)p0.position_x + (int64_t)p1.position_x) / 2LL);
                const int32_t mid_y = (int32_t)(((int64_t)p0.position_y + (int64_t)p1.position_y) / 2LL);
                int32_t col = 0;
                int32_t row = 0;
                world_to_grid_cell(mid_x, mid_y, grid, &col, &row);
                size_t lookup_slot = (size_t)hash_block_and_cell(chain.color_block_index, col, row) & table_mask;
                for (size_t probe = 0U; probe <= table_mask; probe += 1U) {
                    if (!cell_table[lookup_slot].is_occupied) {
                        break;
                    }
                    if (cell_table[lookup_slot].color_block_index == chain.color_block_index &&
                        cell_table[lookup_slot].cell_col == col &&
                        cell_table[lookup_slot].cell_row == row) {
                        if (cell_table[lookup_slot].slash_count > 0U &&
                            cell_table[lookup_slot].backslash_count > 0U) {
                            consumed[seg_id] = 1U;
                            chain_has_consumed = true;
                        }
                        break;
                    }
                    lookup_slot = (lookup_slot + 1U) & table_mask;
                }
            }
        }

        if (chain_has_consumed) {
            /* Consume lock ends adjacent to consumed cross segments. */
            size_t body_start = 0U;
            size_t body_end = chain.point_count;
            bool has_start_lock = false;
            bool has_end_lock = false;
            detect_chain_lock_bounds(
                pts,
                chain.point_count,
                chain.start_was_cut,
                chain.end_was_cut,
                &body_start,
                &body_end,
                &has_start_lock,
                &has_end_lock
            );
            if (body_start > 0U && body_start < chain_segments &&
                consumed[flat_segment + body_start] != 0U) {
                for (size_t lock_idx = 0U; lock_idx < body_start; lock_idx += 1U) {
                    consumed[flat_segment + lock_idx] = 1U;
                }
            }
            if (body_end < chain.point_count && body_end >= 2U &&
                consumed[flat_segment + body_end - 2U] != 0U) {
                for (size_t lock_idx = body_end - 1U; lock_idx < chain_segments; lock_idx += 1U) {
                    consumed[flat_segment + lock_idx] = 1U;
                }
            }

            /* Consume short travel/lock/center-V connector gaps adjacent to consumed crosses. */
            size_t local_index = 0U;
            while (local_index < chain_segments) {
                if (consumed[flat_segment + local_index] != 0U) {
                    local_index += 1U;
                    continue;
                }
                const size_t gap_start = local_index;
                while (local_index < chain_segments && consumed[flat_segment + local_index] == 0U) {
                    local_index += 1U;
                }
                const size_t gap_len = local_index - gap_start;
                const bool bounded_left = (gap_start > 0U && consumed[flat_segment + gap_start - 1U] != 0U);
                const bool bounded_right = (local_index < chain_segments && consumed[flat_segment + local_index] != 0U);
                if (gap_len <= 6U && (bounded_left || bounded_right)) {
                    bool all_short_connectors = true;
                    size_t edge_bridge_count = 0U;
                    for (size_t offset = gap_start; offset < local_index; offset += 1U) {
                        const size_t seg_id = flat_segment + offset;
                        if (use_mask && (seg_id >= mask_length || segment_mask[seg_id] == 0U)) {
                            all_short_connectors = false;
                            break;
                        }
                        const StitchPoint a = pts[offset];
                        const StitchPoint b = pts[offset + 1U];
                        int64_t dx = (int64_t)b.position_x - (int64_t)a.position_x;
                        if (dx < 0LL) {
                            dx = -dx;
                        }
                        int64_t dy = (int64_t)b.position_y - (int64_t)a.position_y;
                        if (dy < 0LL) {
                            dy = -dy;
                        }
                        if (dx <= 5LL && dy <= 5LL) {
                            continue;
                        }
                        if (is_cross_center_connector(a, b, pitch)) {
                            continue;
                        }
                        if (segment_is_grid_edge_for_pitch(a, b, pitch) ||
                            point_distance_squared_i64(a, b) <=
                                (int64_t)(pitch + 4) * (int64_t)(pitch + 4)) {
                            edge_bridge_count += 1U;
                            if (edge_bridge_count <= 2U) {
                                continue;
                            }
                        }
                        all_short_connectors = false;
                        break;
                    }
                    if (all_short_connectors) {
                        for (size_t offset = gap_start; offset < local_index; offset += 1U) {
                            consumed[flat_segment + offset] = 1U;
                        }
                    }
                }
            }
        }
        flat_segment += chain_segments;
    }

    /* Pass 3: Build output design block-by-block preserving non-cross/unselected runs + emitting Danish chains. */
    if (source->block_count > 0U) {
        size_t block_bytes = 0U;
        if (ckd_mul(&block_bytes, source->block_count, sizeof(ColorBlock)) ||
            !design_reserve_blocks(result, source->block_count)) {
            goto cleanup;
        }
        memcpy(result->blocks, source->blocks, block_bytes);
        result->block_count = source->block_count;
    }

    size_t reserve_points = 0U;
    size_t reserve_chains = 0U;
    if (ckd_add(&reserve_points, source->point_count, (size_t)512U) ||
        ckd_add(&reserve_chains, source->chain_count, (size_t)64U) ||
        !design_reserve_points(result, reserve_points) ||
        !design_reserve_chains(result, reserve_chains)) {
        goto cleanup;
    }

    size_t group_bytes = 0U;
    if (ckd_mul(&group_bytes, eligible_cross_count, sizeof(CrossGridCell))) {
        goto cleanup;
    }
    group_cells = (CrossGridCell *)malloc(group_bytes);
    if (group_cells == nullptr) {
        goto cleanup;
    }

    CrossGridInfo danish_base = grid;
    danish_base.use_sampled_template = false;

    for (size_t block_index = 0U; block_index < source->block_count; block_index += 1U) {
        flat_segment = 0U;
        for (size_t chain_index = 0U; chain_index < source->chain_count; chain_index += 1U) {
            const StitchChain chain = source->chains[chain_index];
            if (chain.point_count < 2U) {
                continue;
            }
            const size_t chain_segments = chain.point_count - 1U;
            if (chain.color_block_index != block_index) {
                flat_segment += chain_segments;
                continue;
            }

            const StitchPoint *chain_points = &source->points[chain.point_offset];
            size_t local_segment = 0U;
            while (local_segment < chain_segments) {
                while (local_segment < chain_segments &&
                       consumed[flat_segment + local_segment] != 0U) {
                    local_segment += 1U;
                }
                if (local_segment >= chain_segments) {
                    break;
                }
                const size_t run_start = local_segment;
                while (local_segment < chain_segments &&
                       consumed[flat_segment + local_segment] == 0U) {
                    local_segment += 1U;
                }
                const size_t run_length = local_segment - run_start;
                const bool cut_at_start = (run_start > 0U);
                const bool cut_at_end = (local_segment < chain_segments);
                if ((cut_at_start || cut_at_end) &&
                    run_is_cut_artifact(chain_points, run_start, run_length, pitch)) {
                    continue;
                }
                if (!append_locked_subchain(
                        result,
                        chain_points,
                        run_start,
                        run_length + 1U,
                        block_index,
                        cut_at_start,
                        cut_at_end
                    )) {
                    goto cleanup;
                }
                if (result->chain_count > 0U) {
                    if (!cut_at_start && chain.start_was_cut) {
                        result->chains[result->chain_count - 1U].start_was_cut = true;
                    }
                    if (!cut_at_end && chain.end_was_cut) {
                        result->chains[result->chain_count - 1U].end_was_cut = true;
                    }
                }
                report.preserved_non_cross_chains += 1U;
            }
            flat_segment += chain_segments;
        }

        if (!source->blocks[block_index].enabled) {
            continue;
        }

        uint32_t pass_counts[MAX_CROSS_PASSES + 1] = {};
        size_t group_count = 0U;
        for (size_t slot_index = 0U; slot_index < table_capacity; slot_index += 1U) {
            const CrossCellStat stat = cell_table[slot_index];
            if (!stat.is_occupied ||
                stat.color_block_index != block_index ||
                stat.slash_count == 0U ||
                stat.backslash_count == 0U) {
                continue;
            }
            int32_t cell_passes = (int32_t)(((uint32_t)stat.slash_count + (uint32_t)stat.backslash_count + 1U) / 2U);
            if (cell_passes < MIN_CROSS_PASSES) {
                cell_passes = MIN_CROSS_PASSES;
            }
            if (cell_passes > MAX_CROSS_PASSES) {
                cell_passes = MAX_CROSS_PASSES;
            }
            pass_counts[cell_passes] += 1U;
            group_cells[group_count] = (CrossGridCell){
                .column = stat.cell_col,
                .row = stat.cell_row
            };
            group_count += 1U;
        }
        if (group_count == 0U) {
            continue;
        }

        int32_t block_passes = danish_base.cross_passes;
        uint32_t best_pass_votes = 0U;
        for (int32_t passes = MIN_CROSS_PASSES; passes <= MAX_CROSS_PASSES; passes += 1) {
            if (pass_counts[passes] > best_pass_votes) {
                best_pass_votes = pass_counts[passes];
                block_passes = passes;
            }
        }
        CrossGridInfo group_profile = danish_base;
        group_profile.cross_passes = block_passes;
        if (!build_danish_chains_for_cells(
                group_cells,
                group_count,
                group_profile,
                block_index,
                true,
                true,
                result
            )) {
            goto cleanup;
        }
    }

    if (result->chain_count == 0U || !compact_non_empty_blocks(result)) {
        goto cleanup;
    }
    recompute_design_bounds(result);

    const DesignStats after_stats = compute_design_stats(result);
    report.optimized_cross_count = eligible_cross_count;
    report.chains_after = after_stats.chain_count;
    report.stitches_after = after_stats.stitch_count;
    report.jumps_after = after_stats.jump_count;
    if (report_out != nullptr) {
        *report_out = report;
    }
    succeeded = true;

cleanup:
    free(group_cells);
    free(cell_table);
    free(consumed);
    if (!succeeded) {
        free_stitch_design(result);
    }
    return succeeded;
}

typedef struct {
    int16_t x0;
    int16_t y0;
    int16_t x1;
    int16_t y1;
} SampledRelSegment;

static size_t collect_template_strict_segments(
    const SampledCellTemplate *cell_template,
    SampledRelSegment *segments_out,
    size_t max_segments
) {
    if (cell_template == nullptr || !cell_template->valid || cell_template->cell_pitch_units < MIN_CROSS_PITCH_UNITS) {
        return 0U;
    }
    const int32_t pitch = cell_template->cell_pitch_units;
    size_t count = 0U;

    for (size_t visit_idx = 0U; visit_idx < (size_t)cell_template->visit_count; visit_idx += 1U) {
        const SampledCellVisit visit = cell_template->visits[visit_idx];
        if (visit.point_count < 2U ||
            (size_t)visit.point_offset + (size_t)visit.point_count > (size_t)cell_template->total_point_count) {
            continue;
        }
        for (size_t local_idx = 0U; local_idx + 1U < (size_t)visit.point_count; local_idx += 1U) {
            const SampledRelPoint p0 = cell_template->points[(size_t)visit.point_offset + local_idx];
            const SampledRelPoint p1 = cell_template->points[(size_t)visit.point_offset + local_idx + 1U];
            const int32_t mid_x = ((int32_t)p0.rel_x + (int32_t)p1.rel_x) / 2;
            const int32_t mid_y = ((int32_t)p0.rel_y + (int32_t)p1.rel_y) / 2;
            if (!point_is_strictly_inside_cell_box(mid_x, mid_y, 0, 0, pitch)) {
                continue;
            }
            if (count >= max_segments) {
                return count;
            }
            segments_out[count] = (SampledRelSegment){
                .x0 = p0.rel_x,
                .y0 = p0.rel_y,
                .x1 = p1.rel_x,
                .y1 = p1.rel_y
            };
            count += 1U;
        }
    }
    return count;
}

static bool sampled_templates_match_strict(
    const SampledCellTemplate *first,
    const SampledCellTemplate *second
) {
    if (first == nullptr || second == nullptr || !first->valid || !second->valid) {
        return false;
    }
    if (first->cell_pitch_units != second->cell_pitch_units) {
        return false;
    }
    SampledRelSegment segs_a[MAX_SAMPLED_POINTS] = {};
    SampledRelSegment segs_b[MAX_SAMPLED_POINTS] = {};
    const size_t count_a = collect_template_strict_segments(first, segs_a, MAX_SAMPLED_POINTS);
    const size_t count_b = collect_template_strict_segments(second, segs_b, MAX_SAMPLED_POINTS);
    if (count_a < 2U || count_a != count_b) {
        return false;
    }
    for (size_t seg_idx = 0U; seg_idx < count_a; seg_idx += 1U) {
        int32_t dx0 = (int32_t)segs_a[seg_idx].x0 - (int32_t)segs_b[seg_idx].x0;
        if (dx0 < 0) {
            dx0 = -dx0;
        }
        int32_t dy0 = (int32_t)segs_a[seg_idx].y0 - (int32_t)segs_b[seg_idx].y0;
        if (dy0 < 0) {
            dy0 = -dy0;
        }
        int32_t dx1 = (int32_t)segs_a[seg_idx].x1 - (int32_t)segs_b[seg_idx].x1;
        if (dx1 < 0) {
            dx1 = -dx1;
        }
        int32_t dy1 = (int32_t)segs_a[seg_idx].y1 - (int32_t)segs_b[seg_idx].y1;
        if (dy1 < 0) {
            dy1 = -dy1;
        }
        if (dx0 > 1 || dy0 > 1 || dx1 > 1 || dy1 > 1) {
            return false;
        }
    }
    return true;
}

static bool cell_has_sampled_motif_in_block(
    const StitchDesign *design,
    CrossGridInfo grid,
    int32_t cell_column,
    int32_t cell_row,
    size_t color_block_index
) {
    int32_t pitch = grid.sampled.cell_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = grid.cross_pitch_units;
    }
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    const int32_t cell_x = grid.grid_origin_x + cell_column * pitch;
    const int32_t cell_y = grid.grid_origin_y + cell_row * pitch;

    size_t strict_hits = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index != color_block_index || chain.point_count < 2U) {
            continue;
        }
        const StitchPoint *pts = &design->points[chain.point_offset];
        for (size_t local_idx = 0U; local_idx + 1U < chain.point_count; local_idx += 1U) {
            const StitchPoint p0 = pts[local_idx];
            const StitchPoint p1 = pts[local_idx + 1U];
            if (!point_within_cell_margin(p0, cell_x, cell_y, pitch, 2) ||
                !point_within_cell_margin(p1, cell_x, cell_y, pitch, 2)) {
                continue;
            }
            const int32_t mid_x = (int32_t)(((int64_t)p0.position_x + (int64_t)p1.position_x) / 2LL);
            const int32_t mid_y = (int32_t)(((int64_t)p0.position_y + (int64_t)p1.position_y) / 2LL);
            if (point_is_strictly_inside_cell_box(mid_x, mid_y, cell_x, cell_y, pitch)) {
                strict_hits += 1U;
                if (strict_hits >= 2U) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool append_sampled_transition(
    StitchDesign *destination,
    int32_t from_col,
    int32_t from_row,
    StitchPoint target_point,
    int32_t to_col,
    int32_t to_row,
    CrossGridInfo grid
) {
    constexpr int64_t MIN_SAFE_DIST_SQ =
        (int64_t)MIN_SAFE_STITCH_UNITS * (int64_t)MIN_SAFE_STITCH_UNITS;

    if (destination->point_count == 0U) {
        return true;
    }
    const StitchPoint from_point = destination->points[destination->point_count - 1U];
    const int64_t direct_dist_sq = point_distance_squared_i64(from_point, target_point);
    if (direct_dist_sq < MIN_SAFE_DIST_SQ) {
        return true;
    }

    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }

    int64_t abs_dx = (int64_t)target_point.position_x - (int64_t)from_point.position_x;
    if (abs_dx < 0LL) {
        abs_dx = -abs_dx;
    }
    int64_t abs_dy = (int64_t)target_point.position_y - (int64_t)from_point.position_y;
    if (abs_dy < 0LL) {
        abs_dy = -abs_dy;
    }

    if (from_col == to_col && from_row == to_row) {
        if (abs_dx <= 2LL || abs_dy <= 2LL) {
            return true;
        }
        const int32_t cell_x = grid.grid_origin_x + from_col * pitch;
        const int32_t cell_y = grid.grid_origin_y + from_row * pitch;
        const StitchPoint candidates[2] = {
            {.position_x = target_point.position_x, .position_y = from_point.position_y},
            {.position_x = from_point.position_x, .position_y = target_point.position_y}
        };
        for (size_t cand_idx = 0U; cand_idx < 2U; cand_idx += 1U) {
            const StitchPoint corner = candidates[cand_idx];
            const bool on_border =
                (corner.position_x == cell_x || corner.position_x == cell_x + pitch) &&
                (corner.position_y == cell_y || corner.position_y == cell_y + pitch);
            if (on_border &&
                point_distance_squared_i64(from_point, corner) >= MIN_SAFE_DIST_SQ &&
                point_distance_squared_i64(corner, target_point) >= MIN_SAFE_DIST_SQ) {
                return append_point_avoiding_micro(destination, corner.position_x, corner.position_y, true);
            }
        }
        return true;
    }

    if ((abs_dx <= 2LL && abs_dy <= (int64_t)pitch + 4LL) ||
        (abs_dy <= 2LL && abs_dx <= (int64_t)pitch + 4LL)) {
        return true;
    }

    const int32_t from_x = grid.grid_origin_x + from_col * pitch;
    const int32_t from_y = grid.grid_origin_y + from_row * pitch;
    const int32_t to_x = grid.grid_origin_x + to_col * pitch;
    const int32_t to_y = grid.grid_origin_y + to_row * pitch;
    const StitchPoint to_corners[4] = {
        {.position_x = to_x, .position_y = to_y},
        {.position_x = to_x + pitch, .position_y = to_y},
        {.position_x = to_x, .position_y = to_y + pitch},
        {.position_x = to_x + pitch, .position_y = to_y + pitch}
    };

    bool found_shared = false;
    StitchPoint best_shared = {};
    int64_t best_cost = INT64_MAX;
    bool best_axis_aligned = false;

    for (size_t corner_idx = 0U; corner_idx < 4U; corner_idx += 1U) {
        const StitchPoint corner = to_corners[corner_idx];
        if (!point_is_in_cell_box(corner, from_x, from_y, pitch, 2)) {
            continue;
        }
        const int64_t d1 = point_distance_squared_i64(from_point, corner);
        const int64_t d2 = point_distance_squared_i64(corner, target_point);
        if (d1 < MIN_SAFE_DIST_SQ || d2 < MIN_SAFE_DIST_SQ) {
            continue;
        }
        const int64_t cost = d1 + d2;
        const bool axis_aligned =
            (corner.position_x == from_point.position_x || corner.position_y == from_point.position_y) &&
            (corner.position_x == target_point.position_x || corner.position_y == target_point.position_y);
        if (!found_shared ||
            cost < best_cost ||
            (cost == best_cost && axis_aligned && !best_axis_aligned)) {
            found_shared = true;
            best_shared = corner;
            best_cost = cost;
            best_axis_aligned = axis_aligned;
        }
    }

    if (found_shared) {
        return append_point_avoiding_micro(destination, best_shared.position_x, best_shared.position_y, true);
    }
    return true;
}

static bool append_sampled_visit_in_cell(
    StitchDesign *destination,
    int32_t cell_col,
    int32_t cell_row,
    bool has_prev_cell,
    int32_t prev_col,
    int32_t prev_row,
    CrossGridInfo grid,
    size_t visit_index
) {
    const SampledCellTemplate *sampled = &grid.sampled;
    if (!sampled->valid || visit_index >= (size_t)sampled->visit_count) {
        return false;
    }
    const SampledCellVisit visit = sampled->visits[visit_index];
    if (visit.point_count < 2U ||
        (size_t)visit.point_offset + (size_t)visit.point_count > (size_t)sampled->total_point_count) {
        return false;
    }

    const int32_t pitch = grid.cross_pitch_units;
    const int32_t cell_x = grid.grid_origin_x + cell_col * pitch;
    const int32_t cell_y = grid.grid_origin_y + cell_row * pitch;

    const SampledRelPoint first_rel = sampled->points[visit.point_offset];
    const StitchPoint entry_pt = {
        .position_x = cell_x + (int32_t)first_rel.rel_x,
        .position_y = cell_y + (int32_t)first_rel.rel_y
    };
    if (has_prev_cell) {
        if (!append_sampled_transition(
                destination,
                prev_col,
                prev_row,
                entry_pt,
                cell_col,
                cell_row,
                grid
            )) {
            return false;
        }
    }

    for (size_t local_idx = 0U; local_idx < (size_t)visit.point_count; local_idx += 1U) {
        const SampledRelPoint rel = sampled->points[(size_t)visit.point_offset + local_idx];
        const int32_t world_x = cell_x + (int32_t)rel.rel_x;
        const int32_t world_y = cell_y + (int32_t)rel.rel_y;
        if (!append_point_avoiding_micro(destination, world_x, world_y, true)) {
            return false;
        }
    }
    return true;
}

static bool emit_sampled_run(
    StitchDesign *destination,
    DanishRun run,
    CrossGridInfo grid,
    bool *has_prev_cell_io,
    int32_t *prev_col_io,
    int32_t *prev_row_io
) {
    const SampledCellTemplate *sampled = &grid.sampled;
    if (!sampled->valid || sampled->visit_count == 0U) {
        return false;
    }
    const int32_t pitch = grid.cross_pitch_units;
    const int32_t run_len = run.span_end - run.span_start + 1;
    if (run_len <= 0) {
        return true;
    }

    int32_t first_col = run.span_start;
    int32_t first_row = run.fixed_axis;
    int32_t last_col = run.span_end;
    int32_t last_row = run.fixed_axis;
    if (run.is_vertical) {
        first_col = run.fixed_axis;
        first_row = run.span_start;
        last_col = run.fixed_axis;
        last_row = run.span_end;
    }

    for (size_t visit_idx = 0U; visit_idx < (size_t)sampled->visit_count; visit_idx += 1U) {
        const SampledCellVisit visit = sampled->visits[visit_idx];
        const SampledRelPoint entry_rel = sampled->points[visit.point_offset];
        const SampledRelPoint exit_rel =
            sampled->points[(size_t)visit.point_offset + (size_t)visit.point_count - 1U];

        int32_t axis_delta = (int32_t)exit_rel.rel_x - (int32_t)entry_rel.rel_x;
        if (run.is_vertical) {
            axis_delta = (int32_t)exit_rel.rel_y - (int32_t)entry_rel.rel_y;
        }

        bool run_reverse = (axis_delta < 0);
        if (destination->point_count > 0U && run_len > 1) {
            const StitchPoint cur_pt = destination->points[destination->point_count - 1U];
            const StitchPoint first_entry = {
                .position_x = grid.grid_origin_x + first_col * pitch + (int32_t)entry_rel.rel_x,
                .position_y = grid.grid_origin_y + first_row * pitch + (int32_t)entry_rel.rel_y
            };
            const StitchPoint last_entry = {
                .position_x = grid.grid_origin_x + last_col * pitch + (int32_t)entry_rel.rel_x,
                .position_y = grid.grid_origin_y + last_row * pitch + (int32_t)entry_rel.rel_y
            };
            const int64_t dist_first = point_distance_squared_i64(cur_pt, first_entry);
            const int64_t dist_last = point_distance_squared_i64(cur_pt, last_entry);
            if (dist_last < dist_first) {
                run_reverse = true;
            } else if (dist_first < dist_last) {
                run_reverse = false;
            }
        }

        for (int32_t step = 0; step < run_len; step += 1) {
            int32_t coord = run.span_start + step;
            if (run_reverse) {
                coord = run.span_end - step;
            }
            int32_t col = coord;
            int32_t row = run.fixed_axis;
            if (run.is_vertical) {
                col = run.fixed_axis;
                row = coord;
            }
            if (!append_sampled_visit_in_cell(
                    destination,
                    col,
                    row,
                    *has_prev_cell_io,
                    *prev_col_io,
                    *prev_row_io,
                    grid,
                    visit_idx
                )) {
                return false;
            }
            *has_prev_cell_io = true;
            *prev_col_io = col;
            *prev_row_io = row;
        }
    }
    return true;
}

static bool build_sampled_chain_for_component(
    const CrossGridCell *component_cells,
    size_t component_cell_count,
    CrossGridInfo grid,
    StitchDesign *chain_points_out
) {
    bool succeeded = false;
    CrossGridCell *sorted_h = nullptr;
    CrossGridCell *sorted_v = nullptr;
    DanishRun *runs = nullptr;
    DanishGridVertex *vertices = nullptr;
    int32_t *vertex_hash_slots = nullptr;
    int32_t *bfs_queue = nullptr;
    int32_t *bfs_parent = nullptr;
    uint32_t *bfs_stamp = nullptr;
    int32_t *path_vertices = nullptr;

    chain_points_out->point_count = 0U;
    if (component_cell_count == 0U) {
        return true;
    }

    size_t cell_bytes = 0U;
    if (ckd_mul(&cell_bytes, component_cell_count, sizeof(CrossGridCell))) {
        goto cleanup;
    }
    sorted_h = (CrossGridCell *)malloc(cell_bytes);
    sorted_v = (CrossGridCell *)malloc(cell_bytes);
    if (sorted_h == nullptr || sorted_v == nullptr) {
        goto cleanup;
    }
    memcpy(sorted_h, component_cells, cell_bytes);
    memcpy(sorted_v, component_cells, cell_bytes);
    qsort(sorted_h, component_cell_count, sizeof(CrossGridCell), compare_cells_horizontal);
    qsort(sorted_v, component_cell_count, sizeof(CrossGridCell), compare_cells_vertical);

    size_t horizontal_run_count = 0U;
    size_t scan_index = 0U;
    while (scan_index < component_cell_count) {
        const int32_t row = sorted_h[scan_index].row;
        int32_t end_col = sorted_h[scan_index].column;
        scan_index += 1U;
        while (scan_index < component_cell_count &&
               sorted_h[scan_index].row == row &&
               sorted_h[scan_index].column == end_col + 1) {
            end_col = sorted_h[scan_index].column;
            scan_index += 1U;
        }
        horizontal_run_count += 1U;
    }

    size_t vertical_run_count = 0U;
    scan_index = 0U;
    while (scan_index < component_cell_count) {
        const int32_t col = sorted_v[scan_index].column;
        int32_t end_row = sorted_v[scan_index].row;
        scan_index += 1U;
        while (scan_index < component_cell_count &&
               sorted_v[scan_index].column == col &&
               sorted_v[scan_index].row == end_row + 1) {
            end_row = sorted_v[scan_index].row;
            scan_index += 1U;
        }
        vertical_run_count += 1U;
    }

    const bool use_vertical_runs = (vertical_run_count < horizontal_run_count);
    size_t run_count = horizontal_run_count;
    if (use_vertical_runs) {
        run_count = vertical_run_count;
    }

    size_t run_bytes = 0U;
    if (ckd_mul(&run_bytes, run_count, sizeof(DanishRun))) {
        goto cleanup;
    }
    runs = (DanishRun *)calloc(run_count, sizeof(DanishRun));
    if (runs == nullptr) {
        goto cleanup;
    }

    size_t write_run = 0U;
    scan_index = 0U;
    if (!use_vertical_runs) {
        while (scan_index < component_cell_count && write_run < run_count) {
            const int32_t row = sorted_h[scan_index].row;
            const int32_t start_col = sorted_h[scan_index].column;
            int32_t end_col = start_col;
            scan_index += 1U;
            while (scan_index < component_cell_count &&
                   sorted_h[scan_index].row == row &&
                   sorted_h[scan_index].column == end_col + 1) {
                end_col = sorted_h[scan_index].column;
                scan_index += 1U;
            }
            runs[write_run] = (DanishRun){
                .fixed_axis = row,
                .span_start = start_col,
                .span_end = end_col,
                .is_vertical = false,
                .visited = false
            };
            write_run += 1U;
        }
    } else {
        while (scan_index < component_cell_count && write_run < run_count) {
            const int32_t col = sorted_v[scan_index].column;
            const int32_t start_row = sorted_v[scan_index].row;
            int32_t end_row = start_row;
            scan_index += 1U;
            while (scan_index < component_cell_count &&
                   sorted_v[scan_index].column == col &&
                   sorted_v[scan_index].row == end_row + 1) {
                end_row = sorted_v[scan_index].row;
                scan_index += 1U;
            }
            runs[write_run] = (DanishRun){
                .fixed_axis = col,
                .span_start = start_row,
                .span_end = end_row,
                .is_vertical = true,
                .visited = false
            };
            write_run += 1U;
        }
    }

    bool has_prev_cell = false;
    int32_t prev_col = 0;
    int32_t prev_row = 0;

    if (run_count == 1U) {
        if (!emit_sampled_run(chain_points_out, runs[0], grid, &has_prev_cell, &prev_col, &prev_row)) {
            goto cleanup;
        }
        succeeded = true;
        goto cleanup;
    }

    size_t max_vertices = 0U;
    size_t hash_target = 0U;
    if (ckd_mul(&max_vertices, component_cell_count, (size_t)4U) ||
        ckd_mul(&hash_target, max_vertices, (size_t)2U)) {
        goto cleanup;
    }
    const size_t hash_capacity = compute_power_of_two_buckets(hash_target, 4194304U);
    const size_t hash_mask = hash_capacity - 1U;

    size_t hash_bytes = 0U;
    size_t int_vertex_bytes = 0U;
    size_t stamp_bytes = 0U;
    if (ckd_mul(&hash_bytes, hash_capacity, sizeof(int32_t)) ||
        ckd_mul(&int_vertex_bytes, max_vertices, sizeof(int32_t)) ||
        ckd_mul(&stamp_bytes, max_vertices, sizeof(uint32_t))) {
        goto cleanup;
    }

    vertices = (DanishGridVertex *)calloc(max_vertices, sizeof(DanishGridVertex));
    vertex_hash_slots = (int32_t *)malloc(hash_bytes);
    bfs_queue = (int32_t *)malloc(int_vertex_bytes);
    bfs_parent = (int32_t *)malloc(int_vertex_bytes);
    bfs_stamp = (uint32_t *)calloc(max_vertices, sizeof(uint32_t));
    path_vertices = (int32_t *)malloc(int_vertex_bytes);
    if (vertices == nullptr || vertex_hash_slots == nullptr || bfs_queue == nullptr ||
        bfs_parent == nullptr || bfs_stamp == nullptr || path_vertices == nullptr) {
        goto cleanup;
    }

    for (size_t slot = 0U; slot < hash_capacity; slot += 1U) {
        vertex_hash_slots[slot] = -1;
    }
    size_t vertex_count = 0U;
    for (size_t cell_idx = 0U; cell_idx < component_cell_count; cell_idx += 1U) {
        const int32_t col = component_cells[cell_idx].column;
        const int32_t row = component_cells[cell_idx].row;
        if (insert_danish_vertex(vertices, &vertex_count, max_vertices, vertex_hash_slots, hash_mask, col, row, 1U | 4U) < 0 ||
            insert_danish_vertex(vertices, &vertex_count, max_vertices, vertex_hash_slots, hash_mask, col + 1, row, 2U | 4U) < 0 ||
            insert_danish_vertex(vertices, &vertex_count, max_vertices, vertex_hash_slots, hash_mask, col, row + 1, 1U | 8U) < 0 ||
            insert_danish_vertex(vertices, &vertex_count, max_vertices, vertex_hash_slots, hash_mask, col + 1, row + 1, 2U | 8U) < 0) {
            goto cleanup;
        }
    }

    if (!emit_sampled_run(chain_points_out, runs[0], grid, &has_prev_cell, &prev_col, &prev_row)) {
        goto cleanup;
    }
    runs[0].visited = true;

    uint32_t current_stamp = 0U;
    static const int32_t step_delta_x[4] = {1, -1, 0, 0};
    static const int32_t step_delta_y[4] = {0, 0, 1, -1};

    for (size_t visited = 1U; visited < run_count; visited += 1U) {
        size_t best_run = SIZE_MAX;
        int32_t best_target_col = 0;
        int32_t best_target_row = 0;
        int64_t best_cell_dist_sq = INT64_MAX;

        for (size_t run_idx = 0U; run_idx < run_count; run_idx += 1U) {
            if (runs[run_idx].visited) {
                continue;
            }
            int32_t cand_cols[2] = {runs[run_idx].span_start, runs[run_idx].span_end};
            int32_t cand_rows[2] = {runs[run_idx].fixed_axis, runs[run_idx].fixed_axis};
            if (runs[run_idx].is_vertical) {
                cand_cols[0] = runs[run_idx].fixed_axis;
                cand_cols[1] = runs[run_idx].fixed_axis;
                cand_rows[0] = runs[run_idx].span_start;
                cand_rows[1] = runs[run_idx].span_end;
            }
            for (size_t end_idx = 0U; end_idx < 2U; end_idx += 1U) {
                const int64_t dc = (int64_t)cand_cols[end_idx] - (int64_t)prev_col;
                const int64_t dr = (int64_t)cand_rows[end_idx] - (int64_t)prev_row;
                const int64_t dist_sq = dc * dc + dr * dr;
                if (dist_sq < best_cell_dist_sq) {
                    best_cell_dist_sq = dist_sq;
                    best_run = run_idx;
                    best_target_col = cand_cols[end_idx];
                    best_target_row = cand_rows[end_idx];
                }
            }
        }
        if (best_run == SIZE_MAX) {
            goto cleanup;
        }

        if (!cells_are_8_connected(prev_col, prev_row, best_target_col, best_target_row) &&
            chain_points_out->point_count > 0U) {
            /* Walk shortest orthogonal grid-edge path between non-adjacent runs in the same component. */
            const StitchPoint cur_pt = chain_points_out->points[chain_points_out->point_count - 1U];
            int32_t start_vertex = -1;
            int64_t best_start_dist = INT64_MAX;
            for (int32_t ox = 0; ox <= 1; ox += 1) {
                for (int32_t oy = 0; oy <= 1; oy += 1) {
                    const int32_t v_idx = lookup_danish_vertex(
                        vertices,
                        vertex_hash_slots,
                        hash_mask,
                        prev_col + ox,
                        prev_row + oy
                    );
                    if (v_idx >= 0) {
                        const StitchPoint v_pt = grid_corner_to_world_point(grid, prev_col + ox, prev_row + oy);
                        const int64_t d = point_distance_squared_i64(cur_pt, v_pt);
                        if (d < best_start_dist) {
                            best_start_dist = d;
                            start_vertex = v_idx;
                        }
                    }
                }
            }

            const int32_t goal_vertex = lookup_danish_vertex(
                vertices,
                vertex_hash_slots,
                hash_mask,
                best_target_col,
                best_target_row
            );
            if (start_vertex >= 0 && goal_vertex >= 0) {
                const StitchPoint start_corner = grid_corner_to_world_point(
                    grid,
                    vertices[start_vertex].grid_x,
                    vertices[start_vertex].grid_y
                );
                if (!append_point_avoiding_micro(
                        chain_points_out,
                        start_corner.position_x,
                        start_corner.position_y,
                        true
                    )) {
                    goto cleanup;
                }
                current_stamp += 1U;
                if (current_stamp == 0U) {
                    memset(bfs_stamp, 0, stamp_bytes);
                    current_stamp = 1U;
                }
                size_t queue_head = 0U;
                size_t queue_tail = 0U;
                bfs_queue[queue_tail] = start_vertex;
                queue_tail += 1U;
                bfs_stamp[start_vertex] = current_stamp;
                bfs_parent[start_vertex] = -1;
                bool reached_goal = (start_vertex == goal_vertex);

                while (queue_head < queue_tail && !reached_goal) {
                    const int32_t v_idx = bfs_queue[queue_head];
                    queue_head += 1U;
                    const DanishGridVertex v_data = vertices[v_idx];
                    for (size_t dir_idx = 0U; dir_idx < 4U; dir_idx += 1U) {
                        if ((v_data.edge_mask & (1U << dir_idx)) == 0U) {
                            continue;
                        }
                        const int32_t next_v = lookup_danish_vertex(
                            vertices,
                            vertex_hash_slots,
                            hash_mask,
                            v_data.grid_x + step_delta_x[dir_idx],
                            v_data.grid_y + step_delta_y[dir_idx]
                        );
                        if (next_v >= 0 && bfs_stamp[next_v] != current_stamp) {
                            bfs_stamp[next_v] = current_stamp;
                            bfs_parent[next_v] = v_idx;
                            if (next_v == goal_vertex) {
                                reached_goal = true;
                                break;
                            }
                            if (queue_tail < max_vertices) {
                                bfs_queue[queue_tail] = next_v;
                                queue_tail += 1U;
                            }
                        }
                    }
                }

                if (reached_goal && goal_vertex != start_vertex) {
                    size_t path_len = 0U;
                    int32_t trace_v = goal_vertex;
                    while (trace_v >= 0 && trace_v != start_vertex && path_len < vertex_count) {
                        path_vertices[path_len] = trace_v;
                        path_len += 1U;
                        trace_v = bfs_parent[trace_v];
                    }
                    for (size_t rev = path_len; rev > 0U; rev -= 1U) {
                        const DanishGridVertex step_v = vertices[path_vertices[rev - 1U]];
                        const StitchPoint step_pt = grid_corner_to_world_point(grid, step_v.grid_x, step_v.grid_y);
                        if (!append_point_avoiding_micro(
                                chain_points_out,
                                step_pt.position_x,
                                step_pt.position_y,
                                true
                            )) {
                            goto cleanup;
                        }
                    }
                    prev_col = best_target_col;
                    prev_row = best_target_row;
                }
            }
        }

        if (!emit_sampled_run(chain_points_out, runs[best_run], grid, &has_prev_cell, &prev_col, &prev_row)) {
            goto cleanup;
        }
        runs[best_run].visited = true;
    }

    succeeded = true;

cleanup:
    free(path_vertices);
    free(bfs_stamp);
    free(bfs_parent);
    free(bfs_queue);
    free(vertex_hash_slots);
    free(vertices);
    free(runs);
    free(sorted_v);
    free(sorted_h);
    return succeeded;
}

static bool build_sampled_chains_for_cells(
    const CrossGridCell *cells,
    size_t cell_count,
    CrossGridInfo grid,
    size_t color_block_index,
    bool lock_start,
    bool lock_end,
    StitchDesign *destination
) {
    bool succeeded = false;
    DanishCellHashSlot *cell_table = nullptr;
    size_t *bfs_queue = nullptr;
    CrossGridCell *component_cells = nullptr;
    size_t *component_offsets = nullptr;
    StitchDesign component_points = {};

    if (cell_count == 0U || !grid.sampled.valid) {
        return false;
    }

    size_t table_target = 0U;
    if (ckd_mul(&table_target, cell_count, (size_t)2U)) {
        goto cleanup;
    }
    const size_t table_capacity = compute_power_of_two_buckets(table_target, 65536U);
    const size_t table_mask = table_capacity - 1U;

    size_t queue_bytes = 0U;
    size_t cell_bytes = 0U;
    size_t offset_bytes = 0U;
    if (ckd_mul(&queue_bytes, cell_count, sizeof(size_t)) ||
        ckd_mul(&cell_bytes, cell_count, sizeof(CrossGridCell)) ||
        ckd_mul(&offset_bytes, cell_count + 1U, sizeof(size_t))) {
        goto cleanup;
    }

    cell_table = (DanishCellHashSlot *)calloc(table_capacity, sizeof(DanishCellHashSlot));
    bfs_queue = (size_t *)malloc(queue_bytes);
    component_cells = (CrossGridCell *)malloc(cell_bytes);
    component_offsets = (size_t *)malloc(offset_bytes);
    if (cell_table == nullptr || bfs_queue == nullptr ||
        component_cells == nullptr || component_offsets == nullptr) {
        goto cleanup;
    }

    size_t unique_count = 0U;
    for (size_t input_idx = 0U; input_idx < cell_count; input_idx += 1U) {
        const int32_t col = cells[input_idx].column;
        const int32_t row = cells[input_idx].row;
        size_t slot = (size_t)hash_two_int32(col, row) & table_mask;
        for (size_t probe = 0U; probe <= table_mask; probe += 1U) {
            if (!cell_table[slot].occupied) {
                cell_table[slot] = (DanishCellHashSlot){
                    .column = col,
                    .row = row,
                    .component_id = -1,
                    .cell_index = unique_count,
                    .occupied = true
                };
                unique_count += 1U;
                break;
            }
            if (cell_table[slot].column == col && cell_table[slot].row == row) {
                break;
            }
            slot = (slot + 1U) & table_mask;
        }
    }

    if (unique_count == 0U) {
        goto cleanup;
    }

    static const int32_t neighbor_dx[8] = {1, -1, 0, 0, 1, -1, 1, -1};
    static const int32_t neighbor_dy[8] = {0, 0, 1, -1, 1, 1, -1, -1};
    size_t component_count = 0U;
    size_t packed_count = 0U;
    component_offsets[0] = 0U;

    for (size_t seed_slot = 0U; seed_slot < table_capacity; seed_slot += 1U) {
        if (!cell_table[seed_slot].occupied || cell_table[seed_slot].component_id >= 0) {
            continue;
        }
        if (component_count >= cell_count || packed_count >= cell_count) {
            break;
        }
        const int32_t comp_id = (int32_t)component_count;
        size_t queue_head = 0U;
        size_t queue_tail = 0U;
        cell_table[seed_slot].component_id = comp_id;
        bfs_queue[queue_tail] = seed_slot;
        queue_tail += 1U;

        while (queue_head < queue_tail) {
            const size_t current_slot = bfs_queue[queue_head];
            queue_head += 1U;
            const int32_t col = cell_table[current_slot].column;
            const int32_t row = cell_table[current_slot].row;
            if (packed_count < cell_count) {
                component_cells[packed_count] = (CrossGridCell){.column = col, .row = row};
                packed_count += 1U;
            }

            for (size_t dir_idx = 0U; dir_idx < 8U; dir_idx += 1U) {
                const size_t nbr_slot = lookup_danish_cell_slot(
                    cell_table,
                    table_mask,
                    col + neighbor_dx[dir_idx],
                    row + neighbor_dy[dir_idx]
                );
                if (nbr_slot != SIZE_MAX &&
                    cell_table[nbr_slot].component_id < 0 &&
                    queue_tail < cell_count) {
                    cell_table[nbr_slot].component_id = comp_id;
                    bfs_queue[queue_tail] = nbr_slot;
                    queue_tail += 1U;
                }
            }
        }
        component_count += 1U;
        component_offsets[component_count] = packed_count;
    }

    for (size_t comp_idx = 0U; comp_idx < component_count; comp_idx += 1U) {
        const size_t comp_start = component_offsets[comp_idx];
        const size_t comp_len = component_offsets[comp_idx + 1U] - comp_start;
        if (!build_sampled_chain_for_component(
                &component_cells[comp_start],
                comp_len,
                grid,
                &component_points
            )) {
            goto cleanup;
        }
        if (component_points.point_count >= 2U) {
            if (!append_locked_subchain(
                    destination,
                    component_points.points,
                    0U,
                    component_points.point_count,
                    color_block_index,
                    lock_start,
                    lock_end
                )) {
                goto cleanup;
            }
        }
    }

    succeeded = true;

cleanup:
    free_stitch_design(&component_points);
    free(component_offsets);
    free(component_cells);
    free(bfs_queue);
    free(cell_table);
    return succeeded;
}

static bool extract_matching_sampled_cells_from_chain(
    const StitchDesign *design,
    size_t chain_index,
    CrossGridInfo grid,
    CrossGridCell **cells_io,
    size_t *cell_count_io,
    size_t *cell_capacity_io,
    int32_t target_col,
    int32_t target_row,
    bool *touches_target_out
) {
    constexpr size_t MAX_INLINE_SAMPLED_CELLS = 512U;

    *touches_target_out = false;
    const StitchChain chain = design->chains[chain_index];
    if (!chain.start_was_cut || !chain.end_was_cut || chain.point_count < 4U) {
        return false;
    }

    const StitchPoint *pts = &design->points[chain.point_offset];
    size_t body_start = 0U;
    size_t body_end = chain.point_count;
    bool has_start_lock = false;
    bool has_end_lock = false;
    detect_chain_lock_bounds(
        pts,
        chain.point_count,
        chain.start_was_cut,
        chain.end_was_cut,
        &body_start,
        &body_end,
        &has_start_lock,
        &has_end_lock
    );
    if (body_end <= body_start + 2U) {
        return false;
    }

    const int32_t pitch = grid.cross_pitch_units;
    CrossGridCell found_cells[MAX_INLINE_SAMPLED_CELLS] = {};
    size_t found_count = 0U;

    for (size_t local_idx = body_start; local_idx + 1U < body_end; local_idx += 1U) {
        const StitchPoint p0 = pts[local_idx];
        const StitchPoint p1 = pts[local_idx + 1U];
        const int32_t mid_x = (int32_t)(((int64_t)p0.position_x + (int64_t)p1.position_x) / 2LL);
        const int32_t mid_y = (int32_t)(((int64_t)p0.position_y + (int64_t)p1.position_y) / 2LL);
        int32_t col = 0;
        int32_t row = 0;
        world_to_grid_cell(mid_x, mid_y, grid, &col, &row);
        const int32_t cell_x = grid.grid_origin_x + col * pitch;
        const int32_t cell_y = grid.grid_origin_y + row * pitch;

        if (point_within_cell_margin(p0, cell_x, cell_y, pitch, 2) &&
            point_within_cell_margin(p1, cell_x, cell_y, pitch, 2) &&
            point_is_strictly_inside_cell_box(mid_x, mid_y, cell_x, cell_y, pitch)) {
            bool already_seen = false;
            for (size_t idx = 0U; idx < found_count; idx += 1U) {
                if (found_cells[idx].column == col && found_cells[idx].row == row) {
                    already_seen = true;
                    break;
                }
            }
            if (!already_seen) {
                if (found_count >= MAX_INLINE_SAMPLED_CELLS) {
                    return false;
                }
                found_cells[found_count] = (CrossGridCell){.column = col, .row = row};
                found_count += 1U;
            }
            continue;
        }

        int64_t abs_dx = (int64_t)p1.position_x - (int64_t)p0.position_x;
        if (abs_dx < 0LL) {
            abs_dx = -abs_dx;
        }
        int64_t abs_dy = (int64_t)p1.position_y - (int64_t)p0.position_y;
        if (abs_dy < 0LL) {
            abs_dy = -abs_dy;
        }
        if (abs_dx > (int64_t)pitch + 4LL || abs_dy > (int64_t)pitch + 4LL) {
            return false;
        }
    }

    if (found_count == 0U) {
        return false;
    }

    bool touches_target = false;
    for (size_t idx = 0U; idx < found_count; idx += 1U) {
        if (cells_are_8_connected(found_cells[idx].column, found_cells[idx].row, target_col, target_row)) {
            touches_target = true;
            break;
        }
    }
    if (!touches_target) {
        return true;
    }

    for (size_t idx = 0U; idx < found_count; idx += 1U) {
        SampledCellTemplate cell_tpl = {};
        if (!extract_cell_template_from_chain(
                design,
                chain_index,
                found_cells[idx].column,
                found_cells[idx].row,
                pitch,
                grid.grid_origin_x,
                grid.grid_origin_y,
                &cell_tpl,
                nullptr
            ) ||
            !sampled_templates_match_strict(&cell_tpl, &grid.sampled)) {
            return false;
        }
    }

    size_t needed_cells = 0U;
    if (ckd_add(&needed_cells, *cell_count_io, found_count) || needed_cells > MAX_INLINE_SAMPLED_CELLS) {
        return false;
    }
    if (needed_cells > *cell_capacity_io) {
        size_t next_cap = *cell_capacity_io;
        if (next_cap < 32U) {
            next_cap = 32U;
        }
        while (next_cap < needed_cells) {
            size_t doubled = 0U;
            if (ckd_mul(&doubled, next_cap, (size_t)2U)) {
                next_cap = needed_cells;
                break;
            }
            next_cap = doubled;
        }
        size_t alloc_bytes = 0U;
        if (ckd_mul(&alloc_bytes, next_cap, sizeof(CrossGridCell))) {
            return false;
        }
        CrossGridCell *grown = (CrossGridCell *)realloc(*cells_io, alloc_bytes);
        if (grown == nullptr) {
            return false;
        }
        *cells_io = grown;
        *cell_capacity_io = next_cap;
    }

    for (size_t idx = 0U; idx < found_count; idx += 1U) {
        (*cells_io)[*cell_count_io] = found_cells[idx];
        *cell_count_io += 1U;
    }
    *touches_target_out = true;
    return true;
}

static bool draw_sampled_cross_into_design(
    StitchDesign *design,
    CrossGridInfo grid,
    int32_t cell_column,
    int32_t cell_row,
    size_t color_block_index
) {
    constexpr size_t MAX_TOUCHING_CHAINS = 16U;

    bool succeeded = false;
    CrossGridCell *merged_cells = nullptr;
    size_t merged_count = 0U;
    size_t merged_capacity = 0U;
    StitchDesign rebuilt = {};
    size_t matched_chains[MAX_TOUCHING_CHAINS] = {};
    size_t matched_chain_count = 0U;

    if (!grid.sampled.valid || grid.sampled.visit_count == 0U) {
        return false;
    }
    if (grid.sampled.cell_pitch_units >= MIN_CROSS_PITCH_UNITS &&
        grid.sampled.cell_pitch_units <= MAX_CROSS_PITCH_UNITS) {
        grid.cross_pitch_units = grid.sampled.cell_pitch_units;
    }

    if (cell_has_sampled_motif_in_block(design, grid, cell_column, cell_row, color_block_index)) {
        goto cleanup;
    }
    if (!design_ensure_unique_points(design)) {
        goto cleanup;
    }

    const int32_t pitch = grid.cross_pitch_units;
    const int32_t cell_x = grid.grid_origin_x + cell_column * pitch;
    const int32_t cell_y = grid.grid_origin_y + cell_row * pitch;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index != color_block_index ||
            !chain.start_was_cut ||
            !chain.end_was_cut ||
            chain.point_count < 4U) {
            continue;
        }
        if (!chain_has_point_near_cell(design, chain, cell_x, cell_y, pitch)) {
            continue;
        }
        bool touches_target = false;
        if (!extract_matching_sampled_cells_from_chain(
                design,
                chain_index,
                grid,
                &merged_cells,
                &merged_count,
                &merged_capacity,
                cell_column,
                cell_row,
                &touches_target
            )) {
            continue;
        }
        if (touches_target && matched_chain_count < MAX_TOUCHING_CHAINS) {
            matched_chains[matched_chain_count] = chain_index;
            matched_chain_count += 1U;
        }
    }

    size_t updated_chain_index = SIZE_MAX;
    if (matched_chain_count > 0U) {
        if (merged_count + 1U > merged_capacity) {
            size_t alloc_bytes = 0U;
            if (ckd_mul(&alloc_bytes, merged_count + 1U, sizeof(CrossGridCell))) {
                goto cleanup;
            }
            CrossGridCell *grown = (CrossGridCell *)realloc(merged_cells, alloc_bytes);
            if (grown == nullptr) {
                goto cleanup;
            }
            merged_cells = grown;
            merged_capacity = merged_count + 1U;
        }
        merged_cells[merged_count] = (CrossGridCell){
            .column = cell_column,
            .row = cell_row
        };
        merged_count += 1U;

        if (!build_sampled_chains_for_cells(
                merged_cells,
                merged_count,
                grid,
                color_block_index,
                true,
                true,
                &rebuilt
            ) ||
            rebuilt.chain_count != 1U ||
            rebuilt.point_count < 2U) {
            goto cleanup;
        }

        const StitchChain new_meta = rebuilt.chains[0];
        const size_t primary_index = matched_chains[0];
        const StitchChain primary_chain = design->chains[primary_index];
        const bool can_replace_in_place =
            (matched_chain_count == 1U) &&
            (primary_chain.point_offset + primary_chain.point_count == design->point_count);

        size_t dest_offset = design->point_count;
        if (can_replace_in_place) {
            dest_offset = primary_chain.point_offset;
            design->point_count = primary_chain.point_offset;
        }

        size_t required_points = 0U;
        if (ckd_add(&required_points, dest_offset, new_meta.point_count) ||
            !design_reserve_points(design, required_points)) {
            if (can_replace_in_place) {
                design->point_count = primary_chain.point_offset + primary_chain.point_count;
            }
            goto cleanup;
        }
        memcpy(
            &design->points[dest_offset],
            &rebuilt.points[new_meta.point_offset],
            new_meta.point_count * sizeof(StitchPoint)
        );
        design->point_count = dest_offset + new_meta.point_count;
        design->chains[primary_index] = (StitchChain){
            .point_offset = dest_offset,
            .point_count = new_meta.point_count,
            .color_block_index = color_block_index,
            .start_was_cut = true,
            .end_was_cut = true
        };

        for (size_t rev_idx = matched_chain_count; rev_idx > 1U; rev_idx -= 1U) {
            const size_t drop_index = matched_chains[rev_idx - 1U];
            if (drop_index + 1U < design->chain_count) {
                memmove(
                    &design->chains[drop_index],
                    &design->chains[drop_index + 1U],
                    (design->chain_count - drop_index - 1U) * sizeof(StitchChain)
                );
            }
            design->chain_count -= 1U;
        }
        if (!can_replace_in_place) {
            maybe_compact_orphaned_points(design);
        }
        updated_chain_index = primary_index;
    } else {
        const CrossGridCell single_cell = {.column = cell_column, .row = cell_row};
        if (!build_sampled_chains_for_cells(
                &single_cell,
                1U,
                grid,
                color_block_index,
                true,
                true,
                design
            )) {
            goto cleanup;
        }
        updated_chain_index = design->chain_count - 1U;
        if (design->chain_count >= 2U) {
            const StitchChain new_chain = design->chains[design->chain_count - 1U];
            size_t insert_index = design->chain_count - 1U;
            while (insert_index > 0U &&
                   design->chains[insert_index - 1U].color_block_index > color_block_index) {
                insert_index -= 1U;
            }
            if (insert_index < design->chain_count - 1U) {
                const size_t move_count = (design->chain_count - 1U) - insert_index;
                memmove(
                    &design->chains[insert_index + 1U],
                    &design->chains[insert_index],
                    move_count * sizeof(StitchChain)
                );
                design->chains[insert_index] = new_chain;
                updated_chain_index = insert_index;
            }
        }
    }

    int64_t min_x = (int64_t)design->minimum_x;
    int64_t max_x = (int64_t)design->maximum_x;
    int64_t min_y = (int64_t)design->minimum_y;
    int64_t max_y = (int64_t)design->maximum_y;
    bool has_bounds = design->has_bounds;
    if (updated_chain_index < design->chain_count) {
        expand_bounds_from_chain(
            design,
            design->chains[updated_chain_index],
            &has_bounds,
            &min_x,
            &max_x,
            &min_y,
            &max_y
        );
        design->has_bounds = has_bounds;
        design->minimum_x = (int32_t)min_x;
        design->maximum_x = (int32_t)max_x;
        design->minimum_y = (int32_t)min_y;
        design->maximum_y = (int32_t)max_y;
    } else {
        recompute_design_bounds(design);
    }
    design_mark_mutated(design);
    succeeded = true;

cleanup:
    free_stitch_design(&rebuilt);
    free(merged_cells);
    return succeeded;
}

bool draw_single_cross_into_design(
    StitchDesign *design,
    CrossGridInfo grid,
    int32_t cell_column,
    int32_t cell_row,
    size_t color_block_index
) {
    bool succeeded = false;
    StitchDesign scratch = {};

    if (design == nullptr || color_block_index >= design->block_count) {
        goto cleanup;
    }

    int32_t pitch = grid.cross_pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = DEFAULT_CROSS_PITCH_UNITS;
    }
    if (pitch > MAX_CROSS_PITCH_UNITS) {
        pitch = MAX_CROSS_PITCH_UNITS;
    }
    int32_t passes = grid.cross_passes;
    if (passes < MIN_CROSS_PASSES) {
        passes = MIN_CROSS_PASSES;
    }
    if (passes > MAX_CROSS_PASSES) {
        passes = MAX_CROSS_PASSES;
    }
    grid.cross_pitch_units = pitch;
    grid.cross_passes = passes;

    if (grid.use_sampled_template && grid.sampled.valid) {
        succeeded = draw_sampled_cross_into_design(
            design,
            grid,
            cell_column,
            cell_row,
            color_block_index
        );
        goto cleanup;
    }

    if (cell_has_cross_in_block(design, grid, cell_column, cell_row, color_block_index)) {
        goto cleanup;
    }
    if (!design_ensure_unique_points(design)) {
        goto cleanup;
    }

    const int32_t cell_x = grid.grid_origin_x + cell_column * pitch;
    const int32_t cell_y = grid.grid_origin_y + cell_row * pitch;

    size_t updated_chain_index = SIZE_MAX;
    if (try_draw_cross_merging_danish_chains(
            design,
            grid,
            cell_column,
            cell_row,
            color_block_index,
            &updated_chain_index
        )) {
        int64_t min_x = (int64_t)design->minimum_x;
        int64_t max_x = (int64_t)design->maximum_x;
        int64_t min_y = (int64_t)design->minimum_y;
        int64_t max_y = (int64_t)design->maximum_y;
        bool has_bounds = design->has_bounds;
        if (updated_chain_index < design->chain_count) {
            expand_bounds_from_chain(
                design,
                design->chains[updated_chain_index],
                &has_bounds,
                &min_x,
                &max_x,
                &min_y,
                &max_y
            );
            design->has_bounds = has_bounds;
            design->minimum_x = (int32_t)min_x;
            design->maximum_x = (int32_t)max_x;
            design->minimum_y = (int32_t)min_y;
            design->maximum_y = (int32_t)max_y;
        } else {
            recompute_design_bounds(design);
        }
        design_mark_mutated(design);
        succeeded = true;
        goto cleanup;
    }

    bool has_tail = false;
    CrossChainAttachment tail_attach = {};
    bool has_bridge_head = false;
    CrossChainAttachment bridge_head_attach = {};
    bool has_any_head = false;
    CrossChainAttachment any_head_attach = {};
    find_adjacent_cross_attachments(
        design,
        grid,
        cell_column,
        cell_row,
        color_block_index,
        &has_tail,
        &tail_attach,
        &has_bridge_head,
        &bridge_head_attach,
        &has_any_head,
        &any_head_attach
    );

    if (has_tail && has_bridge_head) {
        /* Case 1: Bridge two separate chains into one continuous lock-free transition. */
        const StitchChain chain_a = design->chains[tail_attach.chain_index];
        const StitchChain chain_b = design->chains[bridge_head_attach.chain_index];
        const StitchPoint *pts_a = &design->points[chain_a.point_offset];
        const StitchPoint *pts_b = &design->points[chain_b.point_offset];

        size_t copy_a_start = 0U;
        if (chain_a.start_was_cut) {
            copy_a_start = tail_attach.body_start;
        }
        size_t copy_b_end = chain_b.point_count;
        if (chain_b.end_was_cut) {
            copy_b_end = bridge_head_attach.body_end;
        }

        if (!append_point_slice_safe(&scratch, pts_a, copy_a_start, tail_attach.body_end, false)) {
            goto cleanup;
        }

        StitchPoint new_b_start = {};
        StitchPoint new_b_end = {};
        StitchPoint new_t_start = {};
        StitchPoint new_t_end = {};
        StitchPoint new_exit = {};
        select_cross_leg_orientation(
            cell_x,
            cell_y,
            grid,
            true,
            tail_attach.end_point,
            true,
            bridge_head_attach.end_point,
            &new_b_start,
            &new_b_end,
            &new_t_start,
            &new_t_end,
            &new_exit
        );

        if (!append_cell_bridge_waypoint(
                &scratch,
                tail_attach.end_point,
                tail_attach.end_col,
                tail_attach.end_row,
                new_b_start,
                cell_column,
                cell_row,
                grid
            ) ||
            !append_cross_cell_stitches_styled(
                &scratch,
                cell_x,
                cell_y,
                grid,
                true,
                tail_attach.end_point,
                true,
                bridge_head_attach.end_point
            ) ||
            !append_cell_bridge_waypoint(
                &scratch,
                new_exit,
                cell_column,
                cell_row,
                bridge_head_attach.end_point,
                bridge_head_attach.end_col,
                bridge_head_attach.end_row,
                grid
            ) ||
            !append_point_slice_safe(&scratch, pts_b, bridge_head_attach.body_start, copy_b_end, true)) {
            goto cleanup;
        }

        if (!append_locked_subchain(
                design,
                scratch.points,
                0U,
                scratch.point_count,
                color_block_index,
                chain_a.start_was_cut,
                chain_b.end_was_cut
            )) {
            goto cleanup;
        }

        const StitchChain merged_chain = design->chains[design->chain_count - 1U];
        design->chain_count -= 1U;
        design->chains[tail_attach.chain_index] = merged_chain;

        const size_t drop_index = bridge_head_attach.chain_index;
        if (drop_index + 1U < design->chain_count) {
            memmove(
                &design->chains[drop_index],
                &design->chains[drop_index + 1U],
                (design->chain_count - drop_index - 1U) * sizeof(StitchChain)
            );
        }
        design->chain_count -= 1U;
        updated_chain_index = tail_attach.chain_index;
        if (drop_index < updated_chain_index) {
            updated_chain_index -= 1U;
        }
        maybe_compact_orphaned_points(design);
    } else if (has_tail) {
        /* Case 2: Append onto tail of an adjacent chain (with O(1) in-place fast path). */
        const StitchChain target = design->chains[tail_attach.chain_index];
        StitchPoint new_b_start = {};
        StitchPoint new_b_end = {};
        StitchPoint new_t_start = {};
        StitchPoint new_t_end = {};
        select_cross_leg_orientation(
            cell_x,
            cell_y,
            grid,
            true,
            tail_attach.end_point,
            false,
            (StitchPoint){},
            &new_b_start,
            &new_b_end,
            &new_t_start,
            &new_t_end,
            nullptr
        );

        const bool can_extend_in_place =
            (target.point_offset + target.point_count == design->point_count);
        if (can_extend_in_place) {
            const size_t saved_point_count = design->point_count;
            design->point_count = target.point_offset + tail_attach.body_end;

            if (!append_cell_bridge_waypoint(
                    design,
                    tail_attach.end_point,
                    tail_attach.end_col,
                    tail_attach.end_row,
                    new_b_start,
                    cell_column,
                    cell_row,
                    grid
                ) ||
                !append_cross_cell_stitches_styled(
                    design,
                    cell_x,
                    cell_y,
                    grid,
                    true,
                    tail_attach.end_point,
                    false,
                    (StitchPoint){}
                ) ||
                !append_trailing_lock_in_place(design, target.point_offset + tail_attach.body_start)) {
                design->point_count = saved_point_count;
                goto cleanup;
            }
            design->chains[tail_attach.chain_index].point_count =
                design->point_count - target.point_offset;
            design->chains[tail_attach.chain_index].end_was_cut = true;
            updated_chain_index = tail_attach.chain_index;
        } else {
            const StitchPoint *target_pts = &design->points[target.point_offset];
            size_t copy_start = 0U;
            if (target.start_was_cut) {
                copy_start = tail_attach.body_start;
            }
            if (!append_point_slice_safe(&scratch, target_pts, copy_start, tail_attach.body_end, false) ||
                !append_cell_bridge_waypoint(
                    &scratch,
                    tail_attach.end_point,
                    tail_attach.end_col,
                    tail_attach.end_row,
                    new_b_start,
                    cell_column,
                    cell_row,
                    grid
                ) ||
                !append_cross_cell_stitches_styled(
                    &scratch,
                    cell_x,
                    cell_y,
                    grid,
                    true,
                    tail_attach.end_point,
                    false,
                    (StitchPoint){}
                ) ||
                !append_locked_subchain(
                    design,
                    scratch.points,
                    0U,
                    scratch.point_count,
                    color_block_index,
                    target.start_was_cut,
                    true
                )) {
                goto cleanup;
            }
            const StitchChain replaced = design->chains[design->chain_count - 1U];
            design->chain_count -= 1U;
            design->chains[tail_attach.chain_index] = replaced;
            updated_chain_index = tail_attach.chain_index;
            maybe_compact_orphaned_points(design);
        }
    } else if (has_any_head) {
        /* Case 3: Prepend before head of an adjacent chain without reversing cross top order. */
        const StitchChain target = design->chains[any_head_attach.chain_index];
        const StitchPoint *target_pts = &design->points[target.point_offset];
        size_t copy_end = target.point_count;
        if (target.end_was_cut) {
            copy_end = any_head_attach.body_end;
        }

        StitchPoint new_b_start = {};
        StitchPoint new_b_end = {};
        StitchPoint new_t_start = {};
        StitchPoint new_t_end = {};
        StitchPoint new_exit = {};
        select_cross_leg_orientation(
            cell_x,
            cell_y,
            grid,
            false,
            (StitchPoint){},
            true,
            any_head_attach.end_point,
            &new_b_start,
            &new_b_end,
            &new_t_start,
            &new_t_end,
            &new_exit
        );

        if (!append_cross_cell_stitches_styled(
                &scratch,
                cell_x,
                cell_y,
                grid,
                false,
                (StitchPoint){},
                true,
                any_head_attach.end_point
            ) ||
            !append_cell_bridge_waypoint(
                &scratch,
                new_exit,
                cell_column,
                cell_row,
                any_head_attach.end_point,
                any_head_attach.end_col,
                any_head_attach.end_row,
                grid
            ) ||
            !append_point_slice_safe(&scratch, target_pts, any_head_attach.body_start, copy_end, true) ||
            !append_locked_subchain(
                design,
                scratch.points,
                0U,
                scratch.point_count,
                color_block_index,
                true,
                target.end_was_cut
            )) {
            goto cleanup;
        }

        const StitchChain replaced = design->chains[design->chain_count - 1U];
        design->chain_count -= 1U;
        design->chains[any_head_attach.chain_index] = replaced;
        updated_chain_index = any_head_attach.chain_index;
        maybe_compact_orphaned_points(design);
    } else {
        size_t splice_chain_index = SIZE_MAX;
        size_t splice_body_start = 0U;
        size_t splice_body_end = 0U;
        size_t splice_local_index = 0U;
        if (find_middle_corner_splice(
                design,
                grid,
                cell_column,
                cell_row,
                color_block_index,
                &splice_chain_index,
                &splice_body_start,
                &splice_body_end,
                &splice_local_index
            )) {
            /* Case 4: Splice T-junction / branch cleanly at an interior shared corner vertex. */
            const StitchChain target = design->chains[splice_chain_index];
            const StitchPoint *target_pts = &design->points[target.point_offset];
            const StitchPoint splice_vertex = target_pts[splice_local_index];

            size_t copy_start = 0U;
            if (target.start_was_cut) {
                copy_start = splice_body_start;
            }
            size_t copy_end = target.point_count;
            if (target.end_was_cut) {
                copy_end = splice_body_end;
            }

            if (!append_point_slice_safe(&scratch, target_pts, copy_start, splice_local_index + 1U, false) ||
                !append_cross_cell_stitches_styled(
                    &scratch,
                    cell_x,
                    cell_y,
                    grid,
                    true,
                    splice_vertex,
                    true,
                    splice_vertex
                ) ||
                !append_point_avoiding_micro(
                    &scratch,
                    splice_vertex.position_x,
                    splice_vertex.position_y,
                    true
                ) ||
                !append_point_slice_safe(&scratch, target_pts, splice_local_index + 1U, copy_end, true) ||
                !append_locked_subchain(
                    design,
                    scratch.points,
                    0U,
                    scratch.point_count,
                    color_block_index,
                    target.start_was_cut,
                    target.end_was_cut
                )) {
                goto cleanup;
            }

            const StitchChain replaced = design->chains[design->chain_count - 1U];
            design->chain_count -= 1U;
            design->chains[splice_chain_index] = replaced;
            updated_chain_index = splice_chain_index;
            maybe_compact_orphaned_points(design);
        } else {
            /* Case 5: Isolated cross starts its own locked chain inside its color block. */
            if (!append_cross_cell_stitches_styled(
                    &scratch,
                    cell_x,
                    cell_y,
                    grid,
                    false,
                    (StitchPoint){},
                    false,
                    (StitchPoint){}
                ) ||
                !append_locked_subchain(
                    design,
                    scratch.points,
                    0U,
                    scratch.point_count,
                    color_block_index,
                    true,
                    true
                )) {
                goto cleanup;
            }

            updated_chain_index = design->chain_count - 1U;
            if (design->chain_count >= 2U) {
                const StitchChain new_chain = design->chains[design->chain_count - 1U];
                size_t insert_index = design->chain_count - 1U;
                while (insert_index > 0U &&
                       design->chains[insert_index - 1U].color_block_index > color_block_index) {
                    insert_index -= 1U;
                }
                if (insert_index < design->chain_count - 1U) {
                    const size_t move_count = (design->chain_count - 1U) - insert_index;
                    memmove(
                        &design->chains[insert_index + 1U],
                        &design->chains[insert_index],
                        move_count * sizeof(StitchChain)
                    );
                    design->chains[insert_index] = new_chain;
                    updated_chain_index = insert_index;
                }
            }
        }
    }

    int64_t min_x = (int64_t)design->minimum_x;
    int64_t max_x = (int64_t)design->maximum_x;
    int64_t min_y = (int64_t)design->minimum_y;
    int64_t max_y = (int64_t)design->maximum_y;
    bool has_bounds = design->has_bounds;
    if (updated_chain_index < design->chain_count) {
        expand_bounds_from_chain(
            design,
            design->chains[updated_chain_index],
            &has_bounds,
            &min_x,
            &max_x,
            &min_y,
            &max_y
        );
        design->has_bounds = has_bounds;
        design->minimum_x = (int32_t)min_x;
        design->maximum_x = (int32_t)max_x;
        design->minimum_y = (int32_t)min_y;
        design->maximum_y = (int32_t)max_y;
    } else {
        recompute_design_bounds(design);
    }
    design_mark_mutated(design);
    succeeded = true;

cleanup:
    free_stitch_design(&scratch);
    return succeeded;
}

bool build_strip_design(const StripPattern *pattern, StitchDesign *result) {
    bool succeeded = false;
    uint8_t *expanded_cells = nullptr;
    CrossGridCell *color_cells = nullptr;
    init_stitch_design(result);

    if (pattern->width < 1 || pattern->width > STRIP_MAX_GRID_DIM ||
        pattern->height < 1 || pattern->height > STRIP_MAX_GRID_DIM ||
        pattern->repeat_x < 1 || pattern->repeat_x > STRIP_MAX_REPEAT ||
        pattern->repeat_y < 1 || pattern->repeat_y > STRIP_MAX_REPEAT) {
        (void)fprintf(stderr, "Invalid strip pattern dimensions\n");
        goto cleanup;
    }

    size_t total_columns = 0U;
    size_t total_rows = 0U;
    size_t total_cells = 0U;
    if (ckd_mul(&total_columns, (size_t)pattern->width, (size_t)pattern->repeat_x) ||
        ckd_mul(&total_rows, (size_t)pattern->height, (size_t)pattern->repeat_y) ||
        ckd_mul(&total_cells, total_columns, total_rows) ||
        total_cells > STRIP_MAX_EXPANDED_CELLS) {
        (void)fprintf(stderr, "Expanded strip exceeds cell limit\n");
        goto cleanup;
    }

    size_t color_cell_bytes = 0U;
    if (ckd_mul(&color_cell_bytes, total_cells, sizeof(CrossGridCell))) {
        goto cleanup;
    }
    expanded_cells = (uint8_t *)calloc(total_cells, sizeof(uint8_t));
    color_cells = (CrossGridCell *)malloc(color_cell_bytes);
    if (expanded_cells == nullptr || color_cells == nullptr) {
        (void)fprintf(stderr, "Failed to allocate strip expansion buffers\n");
        goto cleanup;
    }

    uint8_t used_colors[JANOME_PALETTE_COUNT] = {};
    size_t used_color_count = 0U;
    bool color_seen[JANOME_PALETTE_COUNT] = {};

    for (size_t row = 0U; row < total_rows; row += 1U) {
        const size_t source_row = row % (size_t)pattern->height;
        for (size_t column = 0U; column < total_columns; column += 1U) {
            const size_t source_column = column % (size_t)pattern->width;
            const uint8_t color_index =
                pattern->cells[source_row * STRIP_MAX_GRID_DIM + source_column];
            if (color_index > 0U && color_index < JANOME_PALETTE_COUNT) {
                expanded_cells[row * total_columns + column] = color_index;
                if (!color_seen[color_index]) {
                    color_seen[color_index] = true;
                    used_colors[used_color_count] = color_index;
                    used_color_count += 1U;
                }
            }
        }
    }

    if (used_color_count == 0U) {
        (void)fprintf(stderr, "Strip pattern contains no crosses\n");
        goto cleanup;
    }

    int32_t pitch = pattern->pitch_units;
    if (pitch < MIN_CROSS_PITCH_UNITS) {
        pitch = MIN_CROSS_PITCH_UNITS;
    }
    if (pitch > MAX_CROSS_PITCH_UNITS) {
        pitch = MAX_CROSS_PITCH_UNITS;
    }
    int32_t passes = pattern->passes;
    if (passes < MIN_CROSS_PASSES) {
        passes = MIN_CROSS_PASSES;
    }
    if (passes > MAX_CROSS_PASSES) {
        passes = MAX_CROSS_PASSES;
    }

    const CrossGridInfo strip_profile = {
        .cross_pitch_units = pitch,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = passes,
        .raw_detected_passes = passes,
        .top_diagonal = pattern->top_diagonal,
        .cross_style = pattern->cross_style,
        .route_mode = pattern->route_mode,
        .detected_from_design = true
    };

    for (size_t color_order = 0U; color_order < used_color_count; color_order += 1U) {
        const uint8_t active_color = used_colors[color_order];
        size_t block_index = 0U;
        if (!design_append_block(
                result,
                janome_palette[active_color],
                active_color,
                true,
                &block_index
            )) {
            goto cleanup;
        }

        size_t color_cell_count = 0U;
        for (size_t row = 0U; row < total_rows; row += 1U) {
            for (size_t column = 0U; column < total_columns; column += 1U) {
                if (expanded_cells[row * total_columns + column] == active_color) {
                    color_cells[color_cell_count] = (CrossGridCell){
                        .column = (int32_t)column,
                        .row = (int32_t)row
                    };
                    color_cell_count += 1U;
                }
            }
        }
        if (!build_danish_chains_for_cells(
                color_cells,
                color_cell_count,
                strip_profile,
                block_index,
                true,
                true,
                result
            )) {
            goto cleanup;
        }
    }

    /* Center by whole pitch cells so all cell corners stay exact multiples of pitch for grid snapping. */
    const int32_t center_shift_x = -(int32_t)(total_columns / 2U) * pitch;
    const int32_t center_shift_y = -(int32_t)(total_rows / 2U) * pitch;
    for (size_t point_index = 0U; point_index < result->point_count; point_index += 1U) {
        result->points[point_index].position_x += center_shift_x;
        result->points[point_index].position_y += center_shift_y;
    }
    result->has_manual_center_shift = false;
    recompute_design_bounds(result);
    succeeded = true;

cleanup:
    free(color_cells);
    free(expanded_cells);
    if (!succeeded) {
        free_stitch_design(result);
    }
    return succeeded;
}

bool insert_design_fragment(
    const StitchDesign *base_design,
    const StitchDesign *fragment,
    int32_t offset_x,
    int32_t offset_y,
    StitchDesign *result
) {
    bool succeeded = false;
    if (!clone_stitch_design(base_design, result)) {
        return false;
    }

    if (fragment->block_count == 0U || fragment->chain_count == 0U) {
        return true;
    }

    const size_t base_block_count = result->block_count;
    for (size_t block_index = 0U; block_index < fragment->block_count; block_index += 1U) {
        const ColorBlock block = fragment->blocks[block_index];
        if (!design_append_block(
                result,
                block.display_color,
                block.janome_color_index,
                block.enabled,
                nullptr
            )) {
            goto cleanup;
        }
    }

    for (size_t chain_index = 0U; chain_index < fragment->chain_count; chain_index += 1U) {
        const StitchChain chain = fragment->chains[chain_index];
        if (chain.color_block_index >= fragment->block_count ||
            !fragment->blocks[chain.color_block_index].enabled ||
            chain.point_count < 2U) {
            continue;
        }
        const size_t destination_point_offset = result->point_count;
        for (size_t local_index = 0U; local_index < chain.point_count; local_index += 1U) {
            const StitchPoint source_point = fragment->points[chain.point_offset + local_index];
            const int64_t placed_x = (int64_t)source_point.position_x + (int64_t)offset_x;
            const int64_t placed_y = (int64_t)source_point.position_y + (int64_t)offset_y;
            if (placed_x < -MAX_COORDINATE_MAGNITUDE || placed_x > MAX_COORDINATE_MAGNITUDE ||
                placed_y < -MAX_COORDINATE_MAGNITUDE || placed_y > MAX_COORDINATE_MAGNITUDE) {
                goto cleanup;
            }
            if (!design_append_point(result, (int32_t)placed_x, (int32_t)placed_y)) {
                goto cleanup;
            }
        }
        if (!design_append_chain(
                result,
                destination_point_offset,
                chain.point_count,
                base_block_count + chain.color_block_index,
                chain.start_was_cut,
                chain.end_was_cut
            )) {
            goto cleanup;
        }
    }

    if (!compact_non_empty_blocks(result)) {
        goto cleanup;
    }
    recompute_design_bounds(result);
    succeeded = true;

cleanup:
    if (!succeeded) {
        free_stitch_design(result);
    }
    return succeeded;
}

void rotate_design_90_clockwise(StitchDesign *design) {
    if (!design_ensure_unique_points(design)) {
        return;
    }
    for (size_t point_index = 0U; point_index < design->point_count; point_index += 1U) {
        const int32_t old_x = design->points[point_index].position_x;
        const int32_t old_y = design->points[point_index].position_y;
        design->points[point_index].position_x = -old_y;
        design->points[point_index].position_y = old_x;
    }
    design_mark_mutated(design);
    recompute_design_bounds(design);
}

void mirror_design_horizontal(StitchDesign *design) {
    if (!design_ensure_unique_points(design)) {
        return;
    }
    for (size_t point_index = 0U; point_index < design->point_count; point_index += 1U) {
        design->points[point_index].position_x = -design->points[point_index].position_x;
    }
    design_mark_mutated(design);
    recompute_design_bounds(design);
}

void mirror_design_vertical(StitchDesign *design) {
    if (!design_ensure_unique_points(design)) {
        return;
    }
    for (size_t point_index = 0U; point_index < design->point_count; point_index += 1U) {
        design->points[point_index].position_y = -design->points[point_index].position_y;
    }
    design_mark_mutated(design);
    recompute_design_bounds(design);
}

void shift_design_center(StitchDesign *design, int32_t delta_x, int32_t delta_y) {
    if (!design_ensure_unique_points(design)) {
        return;
    }
    for (size_t point_index = 0U; point_index < design->point_count; point_index += 1U) {
        const int64_t next_x = (int64_t)design->points[point_index].position_x + (int64_t)delta_x;
        const int64_t next_y = (int64_t)design->points[point_index].position_y + (int64_t)delta_y;
        if (next_x < -MAX_COORDINATE_MAGNITUDE || next_x > MAX_COORDINATE_MAGNITUDE ||
            next_y < -MAX_COORDINATE_MAGNITUDE || next_y > MAX_COORDINATE_MAGNITUDE) {
            return;
        }
    }
    for (size_t point_index = 0U; point_index < design->point_count; point_index += 1U) {
        design->points[point_index].position_x += delta_x;
        design->points[point_index].position_y += delta_y;
    }
    design->has_manual_center_shift = true;
    design_mark_mutated(design);
    recompute_design_bounds(design);
}

static int64_t point_distance_squared_i64(StitchPoint first, StitchPoint second) {
    const int64_t delta_x = (int64_t)second.position_x - (int64_t)first.position_x;
    const int64_t delta_y = (int64_t)second.position_y - (int64_t)first.position_y;
    return delta_x * delta_x + delta_y * delta_y;
}

static int64_t floor_divide_int64(int64_t dividend, int64_t divisor) {
    int64_t quotient = dividend / divisor;
    const int64_t remainder = dividend % divisor;
    if (remainder != 0LL && ((remainder < 0LL) != (divisor < 0LL))) {
        quotient -= 1LL;
    }
    return quotient;
}

static double clamp_design_scale_factor(double requested_scale) {
    double clamped = requested_scale;
    if (!isfinite(clamped) || clamped <= 0.0) {
        return 1.0;
    }
    if (clamped < MIN_DESIGN_SCALE_FACTOR) {
        clamped = MIN_DESIGN_SCALE_FACTOR;
    }
    if (clamped > MAX_DESIGN_SCALE_FACTOR) {
        clamped = MAX_DESIGN_SCALE_FACTOR;
    }
    return clamped;
}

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
) {
    if (source == nullptr || !source->has_bounds) {
        return false;
    }

    const double clamped_scale = clamp_design_scale_factor(requested_scale);
    double effective_scale = clamped_scale;
    int32_t target_pitch = grid.cross_pitch_units;
    bool cross_grid_quantized = false;
    bool density_warning = false;

    if (grid.detected_from_design && grid.cross_pitch_units >= MIN_CROSS_PITCH_UNITS) {
        const int32_t old_pitch = grid.cross_pitch_units;
        const double raw_target_pitch = (double)old_pitch * clamped_scale;
        int32_t candidate_pitch = 0;
        if (floor_pitch_for_fit) {
            candidate_pitch = (int32_t)floor(raw_target_pitch + 1e-9);
        } else {
            candidate_pitch = (int32_t)llround(raw_target_pitch);
        }
        if (candidate_pitch > MAX_CROSS_PITCH_UNITS) {
            candidate_pitch = MAX_CROSS_PITCH_UNITS;
        }
        if (candidate_pitch >= 6) {
            cross_grid_quantized = true;
            target_pitch = candidate_pitch;
            effective_scale = (double)target_pitch / (double)old_pitch;
            density_warning = (target_pitch < MIN_CROSS_PITCH_UNITS);
        } else {
            cross_grid_quantized = false;
            target_pitch = MIN_CROSS_PITCH_UNITS;
            effective_scale = clamped_scale;
            density_warning = true;
        }
    } else if (target_pitch < MIN_CROSS_PITCH_UNITS) {
        target_pitch = DEFAULT_CROSS_PITCH_UNITS;
    }

    const int64_t source_width = (int64_t)source->maximum_x - (int64_t)source->minimum_x;
    const int64_t source_height = (int64_t)source->maximum_y - (int64_t)source->minimum_y;
    const int64_t scaled_width = llround((double)source_width * effective_scale);
    const int64_t scaled_height = llround((double)source_height * effective_scale);

    if (effective_scale_out != nullptr) {
        *effective_scale_out = effective_scale;
    }
    if (target_pitch_out != nullptr) {
        *target_pitch_out = target_pitch;
    }
    if (result_width_units_out != nullptr) {
        *result_width_units_out = (int32_t)scaled_width;
    }
    if (result_height_units_out != nullptr) {
        *result_height_units_out = (int32_t)scaled_height;
    }
    if (cross_grid_quantized_out != nullptr) {
        *cross_grid_quantized_out = cross_grid_quantized;
    }
    if (density_warning_out != nullptr) {
        *density_warning_out = density_warning;
    }
    return true;
}

static bool cluster_is_short_lock_range(
    const StitchPoint *points,
    size_t start_index,
    size_t end_index,
    StitchPoint anchor_point,
    int64_t max_step_squared
) {
    for (size_t point_index = start_index; point_index <= end_index; point_index += 1U) {
        if (point_distance_squared_i64(points[point_index], anchor_point) > max_step_squared) {
            return false;
        }
        if (point_index < end_index &&
            point_distance_squared_i64(points[point_index], points[point_index + 1U]) > max_step_squared) {
            return false;
        }
    }
    return true;
}

/* Detects and strips existing tie-in/tie-off lock stitches so scaling rebuilds safe 0.4 mm locks. */
static void detect_chain_lock_bounds(
    const StitchPoint *chain_points,
    size_t point_count,
    bool start_was_cut,
    bool end_was_cut,
    size_t *body_start_out,
    size_t *body_end_out,
    bool *has_start_lock_out,
    bool *has_end_lock_out
) {
    constexpr int64_t CUT_LOCK_MAX_SQ = 64LL;
    constexpr int64_t IMPORTED_LOCK_MAX_SQ = 36LL;

    size_t body_start = 0U;
    size_t body_end = point_count;
    bool has_start_lock = start_was_cut;
    bool has_end_lock = end_was_cut;

    if (start_was_cut && point_count >= 5U) {
        if (cluster_is_short_lock_range(chain_points, 0U, 3U, chain_points[3], CUT_LOCK_MAX_SQ)) {
            body_start = 3U;
        }
    } else if (!start_was_cut && point_count >= 5U) {
        for (size_t candidate_start = 3U; candidate_start >= 2U; candidate_start -= 1U) {
            if (candidate_start + 1U < point_count &&
                point_distance_squared_i64(chain_points[candidate_start], chain_points[candidate_start + 1U]) >
                    IMPORTED_LOCK_MAX_SQ &&
                cluster_is_short_lock_range(
                    chain_points,
                    0U,
                    candidate_start,
                    chain_points[candidate_start],
                    IMPORTED_LOCK_MAX_SQ
                )) {
                body_start = candidate_start;
                has_start_lock = true;
                break;
            }
        }
    }

    const size_t remaining_points = body_end - body_start;
    if (end_was_cut && remaining_points >= 5U) {
        const size_t anchor_index = body_end - 4U;
        if (cluster_is_short_lock_range(
                chain_points,
                anchor_index,
                body_end - 1U,
                chain_points[anchor_index],
                CUT_LOCK_MAX_SQ
            )) {
            body_end = anchor_index + 1U;
        }
    } else if (!end_was_cut && remaining_points >= 5U) {
        for (size_t trim_count = 3U; trim_count >= 2U; trim_count -= 1U) {
            if (body_end <= body_start + trim_count + 1U) {
                continue;
            }
            const size_t anchor_index = body_end - 1U - trim_count;
            if (point_distance_squared_i64(chain_points[anchor_index - 1U], chain_points[anchor_index]) >
                    IMPORTED_LOCK_MAX_SQ &&
                cluster_is_short_lock_range(
                    chain_points,
                    anchor_index,
                    body_end - 1U,
                    chain_points[anchor_index],
                    IMPORTED_LOCK_MAX_SQ
                )) {
                body_end = anchor_index + 1U;
                has_end_lock = true;
                break;
            }
        }
    }

    if (body_end <= body_start + 1U) {
        body_start = 0U;
        body_end = point_count;
    }

    *body_start_out = body_start;
    *body_end_out = body_end;
    *has_start_lock_out = has_start_lock;
    *has_end_lock_out = has_end_lock;
}

static bool scale_axis_preserving_grid(
    int32_t coordinate,
    int32_t grid_anchor,
    int32_t old_pitch,
    int32_t target_pitch,
    int32_t *scaled_out
) {
    const int64_t relative = (int64_t)coordinate - (int64_t)grid_anchor;
    const int64_t cell_index = floor_divide_int64(relative, (int64_t)old_pitch);
    const int64_t remainder = relative - cell_index * (int64_t)old_pitch;
    int64_t scaled_remainder = 0LL;

    if (remainder == 0LL) {
        scaled_remainder = 0LL;
    } else if (remainder == (int64_t)(old_pitch / 2)) {
        scaled_remainder = (int64_t)(target_pitch / 2);
    } else {
        scaled_remainder = llround((double)remainder * (double)target_pitch / (double)old_pitch);
    }

    const int64_t scaled_coord =
        (int64_t)grid_anchor + cell_index * (int64_t)target_pitch + scaled_remainder;
    if (scaled_coord < -MAX_COORDINATE_MAGNITUDE || scaled_coord > MAX_COORDINATE_MAGNITUDE) {
        return false;
    }
    *scaled_out = (int32_t)scaled_coord;
    return true;
}

static bool ensure_point_scratch_capacity(
    StitchPoint **buffer_io,
    size_t *capacity_io,
    size_t required_count
) {
    if (required_count <= *capacity_io) {
        return true;
    }
    size_t next_capacity = *capacity_io;
    if (next_capacity < 256U) {
        next_capacity = 256U;
    }
    while (next_capacity < required_count) {
        size_t doubled = 0U;
        if (ckd_mul(&doubled, next_capacity, (size_t)2U)) {
            next_capacity = required_count;
            break;
        }
        next_capacity = doubled;
    }
    size_t alloc_bytes = 0U;
    if (ckd_mul(&alloc_bytes, next_capacity, sizeof(StitchPoint))) {
        return false;
    }
    StitchPoint *grown = (StitchPoint *)realloc(*buffer_io, alloc_bytes);
    if (grown == nullptr) {
        return false;
    }
    *buffer_io = grown;
    *capacity_io = next_capacity;
    return true;
}

static bool append_subdivided_body_points(
    const StitchPoint *filtered_points,
    size_t filtered_count,
    StitchPoint **subdivided_io,
    size_t *subdivided_capacity_io,
    size_t *subdivided_count_out,
    size_t *subdivided_stitches_counter
) {
    constexpr int64_t MAX_SAFE_DIST_SQ =
        (int64_t)MAX_SAFE_STITCH_UNITS * (int64_t)MAX_SAFE_STITCH_UNITS;

    if (filtered_count < 2U) {
        *subdivided_count_out = 0U;
        return true;
    }
    if (!ensure_point_scratch_capacity(subdivided_io, subdivided_capacity_io, filtered_count)) {
        return false;
    }

    size_t out_count = 0U;
    (*subdivided_io)[out_count] = filtered_points[0];
    out_count += 1U;

    for (size_t point_index = 0U; point_index + 1U < filtered_count; point_index += 1U) {
        const StitchPoint start_point = filtered_points[point_index];
        const StitchPoint end_point = filtered_points[point_index + 1U];
        const int64_t delta_x = (int64_t)end_point.position_x - (int64_t)start_point.position_x;
        const int64_t delta_y = (int64_t)end_point.position_y - (int64_t)start_point.position_y;
        int64_t abs_x = delta_x;
        if (abs_x < 0LL) {
            abs_x = -abs_x;
        }
        int64_t abs_y = delta_y;
        if (abs_y < 0LL) {
            abs_y = -abs_y;
        }
        const int64_t dist_sq = delta_x * delta_x + delta_y * delta_y;

        if (abs_x > (int64_t)MAX_SAFE_STITCH_UNITS ||
            abs_y > (int64_t)MAX_SAFE_STITCH_UNITS ||
            dist_sq > MAX_SAFE_DIST_SQ) {
            const double segment_length = sqrt((double)dist_sq);
            size_t step_count = (size_t)ceil(segment_length / (double)MAX_SAFE_STITCH_UNITS);
            if (step_count < 2U) {
                step_count = 2U;
            }
            if (step_count > 16384U) {
                return false;
            }
            size_t needed_count = 0U;
            if (ckd_add(&needed_count, out_count, step_count) ||
                !ensure_point_scratch_capacity(subdivided_io, subdivided_capacity_io, needed_count)) {
                return false;
            }
            for (size_t step_index = 1U; step_index < step_count; step_index += 1U) {
                const double ratio = (double)step_index / (double)step_count;
                const int64_t mid_x = (int64_t)start_point.position_x + llround((double)delta_x * ratio);
                const int64_t mid_y = (int64_t)start_point.position_y + llround((double)delta_y * ratio);
                (*subdivided_io)[out_count] = (StitchPoint){
                    .position_x = (int32_t)mid_x,
                    .position_y = (int32_t)mid_y
                };
                out_count += 1U;
            }
            *subdivided_stitches_counter += (step_count - 1U);
        }

        size_t needed_after = 0U;
        if (ckd_add(&needed_after, out_count, (size_t)1U) ||
            !ensure_point_scratch_capacity(subdivided_io, subdivided_capacity_io, needed_after)) {
            return false;
        }
        (*subdivided_io)[out_count] = end_point;
        out_count += 1U;
    }

    *subdivided_count_out = out_count;
    return true;
}

bool scale_stitch_design(
    const StitchDesign *source,
    CrossGridInfo grid,
    double requested_scale,
    bool floor_pitch_for_fit,
    bool recenter_at_origin,
    StitchDesign *result,
    ScaleDesignReport *report_out
) {
    constexpr int64_t MIN_SAFE_DIST_SQ =
        (int64_t)MIN_SAFE_STITCH_UNITS * (int64_t)MIN_SAFE_STITCH_UNITS;

    bool succeeded = false;
    StitchPoint *scaled_body = nullptr;
    size_t scaled_capacity = 0U;
    StitchPoint *filtered_body = nullptr;
    size_t filtered_capacity = 0U;
    StitchPoint *subdivided_body = nullptr;
    size_t subdivided_capacity = 0U;
    ScaleDesignReport report = {};

    init_stitch_design(result);
    if (report_out != nullptr) {
        *report_out = report;
    }
    if (source == nullptr || source->chain_count == 0U || !source->has_bounds) {
        goto cleanup;
    }

    double effective_scale = 1.0;
    int32_t target_pitch = grid.cross_pitch_units;
    bool cross_grid_quantized = false;
    bool density_warning = false;
    if (!preview_design_scale_metrics(
            source,
            grid,
            requested_scale,
            floor_pitch_for_fit,
            &effective_scale,
            &target_pitch,
            nullptr,
            nullptr,
            &cross_grid_quantized,
            &density_warning
        )) {
        goto cleanup;
    }

    report.applied_scale = effective_scale;
    report.target_cross_pitch_units = target_pitch;
    report.cross_grid_quantized = cross_grid_quantized;
    report.density_warning = density_warning;

    if (source->block_count > 0U) {
        size_t block_bytes = 0U;
        if (ckd_mul(&block_bytes, source->block_count, sizeof(ColorBlock)) ||
            !design_reserve_blocks(result, source->block_count)) {
            goto cleanup;
        }
        memcpy(result->blocks, source->blocks, block_bytes);
        result->block_count = source->block_count;
    }

    size_t reserve_points = 0U;
    size_t reserve_chains = 0U;
    if (ckd_add(&reserve_points, source->point_count, (size_t)512U) ||
        ckd_add(&reserve_chains, source->chain_count, (size_t)64U) ||
        !design_reserve_points(result, reserve_points) ||
        !design_reserve_chains(result, reserve_chains)) {
        goto cleanup;
    }

    const int32_t center_x =
        (int32_t)(((int64_t)source->minimum_x + (int64_t)source->maximum_x) / 2LL);
    const int32_t center_y =
        (int32_t)(((int64_t)source->minimum_y + (int64_t)source->maximum_y) / 2LL);
    int32_t grid_anchor_x = center_x;
    int32_t grid_anchor_y = center_y;
    const int32_t old_pitch = grid.cross_pitch_units;
    if (cross_grid_quantized && old_pitch >= MIN_CROSS_PITCH_UNITS) {
        grid_anchor_x =
            grid.grid_origin_x + floor_divide_int32(center_x - grid.grid_origin_x, old_pitch) * old_pitch;
        grid_anchor_y =
            grid.grid_origin_y + floor_divide_int32(center_y - grid.grid_origin_y, old_pitch) * old_pitch;
    }

    for (size_t chain_index = 0U; chain_index < source->chain_count; chain_index += 1U) {
        const StitchChain chain = source->chains[chain_index];
        if (chain.point_count < 2U || chain.color_block_index >= source->block_count) {
            continue;
        }
        const StitchPoint *chain_points = &source->points[chain.point_offset];

        size_t body_start = 0U;
        size_t body_end = chain.point_count;
        bool has_start_lock = false;
        bool has_end_lock = false;
        detect_chain_lock_bounds(
            chain_points,
            chain.point_count,
            chain.start_was_cut,
            chain.end_was_cut,
            &body_start,
            &body_end,
            &has_start_lock,
            &has_end_lock
        );
        const size_t body_count = body_end - body_start;
        if (body_count < 2U) {
            continue;
        }

        if (!ensure_point_scratch_capacity(&scaled_body, &scaled_capacity, body_count) ||
            !ensure_point_scratch_capacity(&filtered_body, &filtered_capacity, body_count)) {
            goto cleanup;
        }

        for (size_t local_index = 0U; local_index < body_count; local_index += 1U) {
            const StitchPoint source_point = chain_points[body_start + local_index];
            int32_t next_x = 0;
            int32_t next_y = 0;
            if (cross_grid_quantized) {
                if (!scale_axis_preserving_grid(source_point.position_x, grid_anchor_x, old_pitch, target_pitch, &next_x) ||
                    !scale_axis_preserving_grid(source_point.position_y, grid_anchor_y, old_pitch, target_pitch, &next_y)) {
                    goto cleanup;
                }
            } else {
                const int64_t scaled_x =
                    (int64_t)center_x + llround((double)((int64_t)source_point.position_x - (int64_t)center_x) * effective_scale);
                const int64_t scaled_y =
                    (int64_t)center_y + llround((double)((int64_t)source_point.position_y - (int64_t)center_y) * effective_scale);
                if (scaled_x < -MAX_COORDINATE_MAGNITUDE || scaled_x > MAX_COORDINATE_MAGNITUDE ||
                    scaled_y < -MAX_COORDINATE_MAGNITUDE || scaled_y > MAX_COORDINATE_MAGNITUDE) {
                    goto cleanup;
                }
                next_x = (int32_t)scaled_x;
                next_y = (int32_t)scaled_y;
            }
            scaled_body[local_index] = (StitchPoint){.position_x = next_x, .position_y = next_y};
        }

        /* Filter dangerous interior micro-stitches (< 0.5 mm) while preserving exact chain anchors. */
        size_t filtered_count = 0U;
        filtered_body[filtered_count] = scaled_body[0];
        filtered_count += 1U;
        for (size_t local_index = 1U; local_index + 1U < body_count; local_index += 1U) {
            if (point_distance_squared_i64(filtered_body[filtered_count - 1U], scaled_body[local_index]) <
                MIN_SAFE_DIST_SQ) {
                report.filtered_micro_stitches += 1U;
                continue;
            }
            filtered_body[filtered_count] = scaled_body[local_index];
            filtered_count += 1U;
        }

        const StitchPoint final_point = scaled_body[body_count - 1U];
        while (filtered_count >= 2U &&
               point_distance_squared_i64(filtered_body[filtered_count - 1U], final_point) <
                   MIN_SAFE_DIST_SQ) {
            filtered_count -= 1U;
            report.filtered_micro_stitches += 1U;
        }
        if (point_distance_squared_i64(filtered_body[filtered_count - 1U], final_point) >=
            MIN_SAFE_DIST_SQ) {
            filtered_body[filtered_count] = final_point;
            filtered_count += 1U;
        } else {
            report.filtered_micro_stitches += 1U;
        }

        if (filtered_count < 2U) {
            continue;
        }

        size_t subdivided_count = 0U;
        if (!append_subdivided_body_points(
                filtered_body,
                filtered_count,
                &subdivided_body,
                &subdivided_capacity,
                &subdivided_count,
                &report.subdivided_long_stitches
            )) {
            goto cleanup;
        }
        if (subdivided_count < 2U) {
            continue;
        }

        if (!append_locked_subchain(
                result,
                subdivided_body,
                0U,
                subdivided_count,
                chain.color_block_index,
                has_start_lock,
                has_end_lock
            )) {
            goto cleanup;
        }
        if (has_start_lock) {
            report.preserved_lock_ends += 1U;
        }
        if (has_end_lock) {
            report.preserved_lock_ends += 1U;
        }
    }

    if (result->chain_count == 0U || !compact_non_empty_blocks(result)) {
        goto cleanup;
    }
    recompute_design_bounds(result);
    if (recenter_at_origin) {
        center_stitch_design(result);
    }

    if (report_out != nullptr) {
        *report_out = report;
    }
    succeeded = true;

cleanup:
    free(subdivided_body);
    free(filtered_body);
    free(scaled_body);
    if (!succeeded) {
        free_stitch_design(result);
    }
    return succeeded;
}

bool fit_design_to_hoop(
    const StitchDesign *source,
    CrossGridInfo grid,
    int32_t hoop_width_units,
    int32_t hoop_height_units,
    int32_t margin_units,
    StitchDesign *result,
    ScaleDesignReport *report_out
) {
    init_stitch_design(result);
    if (source == nullptr || source->chain_count == 0U || !source->has_bounds) {
        return false;
    }
    if (margin_units < 0 ||
        hoop_width_units <= margin_units * 2 ||
        hoop_height_units <= margin_units * 2) {
        return false;
    }

    const int32_t inner_width = hoop_width_units - margin_units * 2;
    const int32_t inner_height = hoop_height_units - margin_units * 2;
    const int64_t source_width = (int64_t)source->maximum_x - (int64_t)source->minimum_x;
    const int64_t source_height = (int64_t)source->maximum_y - (int64_t)source->minimum_y;
    if (source_width <= 0LL && source_height <= 0LL) {
        return false;
    }

    double scale_x = MAX_DESIGN_SCALE_FACTOR;
    double scale_y = MAX_DESIGN_SCALE_FACTOR;
    if (source_width > 0LL) {
        scale_x = (double)inner_width / (double)source_width;
    }
    if (source_height > 0LL) {
        scale_y = (double)inner_height / (double)source_height;
    }
    double target_scale = scale_x;
    if (scale_y < target_scale) {
        target_scale = scale_y;
    }
    target_scale = clamp_design_scale_factor(target_scale);

    const int32_t half_inner_w = inner_width / 2;
    const int32_t half_inner_h = inner_height / 2;

    for (size_t attempt = 0U; attempt < 4U; attempt += 1U) {
        StitchDesign candidate = {};
        ScaleDesignReport candidate_report = {};
        if (!scale_stitch_design(
                source,
                grid,
                target_scale,
                true,
                true,
                &candidate,
                &candidate_report
            )) {
            return false;
        }

        const bool fits_inner =
            candidate.has_bounds &&
            candidate.minimum_x >= -half_inner_w &&
            candidate.maximum_x <= half_inner_w &&
            candidate.minimum_y >= -half_inner_h &&
            candidate.maximum_y <= half_inner_h;

        if (fits_inner || attempt == 3U) {
            *result = candidate;
            if (report_out != nullptr) {
                *report_out = candidate_report;
            }
            return true;
        }

        free_stitch_design(&candidate);
        if (candidate_report.cross_grid_quantized &&
            grid.cross_pitch_units >= MIN_CROSS_PITCH_UNITS &&
            candidate_report.target_cross_pitch_units > 6) {
            target_scale =
                (double)(candidate_report.target_cross_pitch_units - 1) / (double)grid.cross_pitch_units;
        } else {
            target_scale *= 0.98;
        }
        target_scale = clamp_design_scale_factor(target_scale);
    }

    return false;
}

void history_init(EditHistory *history) {
    *history = (EditHistory){};
}

void history_clear(EditHistory *history) {
    for (size_t state_index = 0U; state_index < history->state_count; state_index += 1U) {
        free_stitch_design(&history->states[state_index]);
    }
    history->state_count = 0U;
    history->current_index = 0U;
}

/* Sum metadata + unique SharedPointBuffer memory across all stored history snapshots. */
size_t history_estimated_bytes(const EditHistory *history) {
    size_t total_bytes = 0U;
    for (size_t state_index = 0U; state_index < history->state_count; state_index += 1U) {
        const StitchDesign *entry = &history->states[state_index];
        const size_t metadata = design_metadata_bytes(entry);
        if (ckd_add(&total_bytes, total_bytes, metadata)) {
            return SIZE_MAX;
        }
        if (entry->point_buffer == nullptr) {
            continue;
        }
        bool already_counted = false;
        for (size_t prior = 0U; prior < state_index; prior += 1U) {
            if (history->states[prior].point_buffer == entry->point_buffer) {
                already_counted = true;
                break;
            }
        }
        if (!already_counted) {
            const size_t point_bytes = design_point_buffer_bytes(entry);
            if (ckd_add(&total_bytes, total_bytes, point_bytes)) {
                return SIZE_MAX;
            }
        }
    }
    return total_bytes;
}

static void history_evict_oldest(EditHistory *history) {
    if (history->state_count <= 1U) {
        return;
    }
    free_stitch_design(&history->states[0]);
    for (size_t shift_index = 1U; shift_index < history->state_count; shift_index += 1U) {
        history->states[shift_index - 1U] = history->states[shift_index];
    }
    init_stitch_design(&history->states[history->state_count - 1U]);
    history->state_count -= 1U;
    if (history->current_index > 0U) {
        history->current_index -= 1U;
    }
}

bool history_push(EditHistory *history, const StitchDesign *design) {
    StitchDesign snapshot = {};
    if (!clone_stitch_design(design, &snapshot)) {
        return false;
    }

    if (history->state_count > 0U && history->current_index + 1U < history->state_count) {
        for (size_t drop_index = history->current_index + 1U;
             drop_index < history->state_count;
             drop_index += 1U) {
            free_stitch_design(&history->states[drop_index]);
        }
        history->state_count = history->current_index + 1U;
    }

    if (history->state_count == MAX_HISTORY_STATES) {
        history_evict_oldest(history);
    }

    history->states[history->state_count] = snapshot;
    history->current_index = history->state_count;
    history->state_count += 1U;

    while (history->state_count > 1U && history_estimated_bytes(history) > MAX_HISTORY_BYTES) {
        history_evict_oldest(history);
    }
    return true;
}

bool history_can_undo(const EditHistory *history) {
    return history->state_count > 0U && history->current_index > 0U;
}

bool history_can_redo(const EditHistory *history) {
    return history->current_index + 1U < history->state_count;
}

/* Transactional undo: clone target snapshot first so current design is preserved on OOM. */
bool history_undo(EditHistory *history, StitchDesign *design) {
    if (!history_can_undo(history)) {
        return false;
    }
    const size_t target_index = history->current_index - 1U;
    StitchDesign restored = {};
    if (!clone_stitch_design(&history->states[target_index], &restored)) {
        return false;
    }
    free_stitch_design(design);
    *design = restored;
    history->current_index = target_index;
    return true;
}

/* Transactional redo: clone target snapshot first so current design is preserved on OOM. */
bool history_redo(EditHistory *history, StitchDesign *design) {
    if (!history_can_redo(history)) {
        return false;
    }
    const size_t target_index = history->current_index + 1U;
    StitchDesign restored = {};
    if (!clone_stitch_design(&history->states[target_index], &restored)) {
        return false;
    }
    free_stitch_design(design);
    *design = restored;
    history->current_index = target_index;
    return true;
}
