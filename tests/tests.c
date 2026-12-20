#define _POSIX_C_SOURCE 200809L

#include "formats.h"
#include "model.h"
#include "ops.h"
#include "render.h"
#include "ui.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool assert_condition(bool condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "TEST FAILED: %s\n", message);
        return false;
    }
    return true;
}

static bool write_binary_file(const char *file_path, const uint8_t *data, size_t data_size) {
    bool succeeded = false;
    FILE *output_file = fopen(file_path, "wb");
    if (output_file == nullptr) {
        fprintf(stderr, "TEST FAILED: cannot open %s for writing\n", file_path);
        goto cleanup;
    }
    if (data_size > 0U && fwrite(data, 1U, data_size, output_file) != data_size) {
        fprintf(stderr, "TEST FAILED: short write on %s\n", file_path);
        goto cleanup;
    }
    if (fclose(output_file) != 0) {
        output_file = nullptr;
        fprintf(stderr, "TEST FAILED: failed to close %s\n", file_path);
        goto cleanup;
    }
    output_file = nullptr;
    succeeded = true;

cleanup:
    if (output_file != nullptr) {
        fclose(output_file);
    }
    return succeeded;
}

static bool read_binary_file(const char *file_path, uint8_t **buffer_out, size_t *size_out) {
    bool succeeded = false;
    FILE *input_file = fopen(file_path, "rb");
    uint8_t *buffer = nullptr;

    *buffer_out = nullptr;
    *size_out = 0U;

    if (input_file == nullptr) {
        goto cleanup;
    }
    if (fseek(input_file, 0L, SEEK_END) != 0) {
        goto cleanup;
    }
    const long length_long = ftell(input_file);
    if (length_long <= 0L) {
        goto cleanup;
    }
    if (fseek(input_file, 0L, SEEK_SET) != 0) {
        goto cleanup;
    }

    const size_t file_size = (size_t)length_long;
    buffer = (uint8_t *)malloc(file_size);
    if (buffer == nullptr) {
        goto cleanup;
    }
    if (fread(buffer, 1U, file_size, input_file) != file_size) {
        goto cleanup;
    }

    *buffer_out = buffer;
    *size_out = file_size;
    buffer = nullptr;
    succeeded = true;

cleanup:
    free(buffer);
    if (input_file != nullptr) {
        fclose(input_file);
    }
    return succeeded;
}

static bool reload_and_verify_jef(
    const char *file_path,
    size_t minimum_stitches,
    size_t minimum_colors
) {
    StitchDesign reloaded = {};
    if (!load_embroidery_file(file_path, &reloaded)) {
        fprintf(stderr, "TEST FAILED: could not reload exported JEF %s\n", file_path);
        return false;
    }
    const DesignStats stats = compute_design_stats(&reloaded);
    const bool valid =
        reloaded.has_bounds &&
        stats.stitch_count >= minimum_stitches &&
        stats.color_count >= minimum_colors;
    if (!valid) {
        fprintf(
            stderr,
            "TEST FAILED: reloaded JEF %s invalid (stitches=%zu colors=%zu)\n",
            file_path,
            stats.stitch_count,
            stats.color_count
        );
    }
    free_stitch_design(&reloaded);
    return valid;
}

static size_t count_segments_with_midpoint_in_box(
    const StitchDesign *design,
    CutRectangle query_box,
    bool strict_bounds
) {
    size_t count = 0U;
    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.color_block_index >= design->block_count ||
            !design->blocks[chain.color_block_index].enabled ||
            chain.point_count < 2U) {
            continue;
        }
        const StitchPoint *points = &design->points[chain.point_offset];
        for (size_t local_index = 0U; local_index + 1U < chain.point_count; local_index += 1U) {
            const int32_t midpoint_x =
                (int32_t)(((int64_t)points[local_index].position_x +
                           (int64_t)points[local_index + 1U].position_x) / 2LL);
            const int32_t midpoint_y =
                (int32_t)(((int64_t)points[local_index].position_y +
                           (int64_t)points[local_index + 1U].position_y) / 2LL);
            if (strict_bounds) {
                if (point_is_strictly_inside_rectangle(midpoint_x, midpoint_y, query_box)) {
                    count += 1U;
                }
            } else {
                const StitchPoint midpoint = {midpoint_x, midpoint_y};
                if (point_is_inside_rectangle(midpoint, query_box)) {
                    count += 1U;
                }
            }
        }
    }
    return count;
}

static void encode_dst_triplet(
    int32_t delta_x,
    int32_t delta_y,
    uint8_t control_bits,
    uint8_t triplet_out[3]
) {
    /* DST stores +Y upward, while our model uses +Y downward. */
    int32_t remaining_x = delta_x;
    int32_t remaining_y = -delta_y;

    uint8_t byte_zero = 0U;
    uint8_t byte_one = 0U;
    uint8_t byte_two = (uint8_t)(control_bits | 0x03U);

    if (remaining_x >= 41) {
        byte_two |= 0x04U;
        remaining_x -= 81;
    } else if (remaining_x <= -41) {
        byte_two |= 0x08U;
        remaining_x += 81;
    }
    if (remaining_x >= 14) {
        byte_one |= 0x04U;
        remaining_x -= 27;
    } else if (remaining_x <= -14) {
        byte_one |= 0x08U;
        remaining_x += 27;
    }
    if (remaining_x >= 5) {
        byte_zero |= 0x04U;
        remaining_x -= 9;
    } else if (remaining_x <= -5) {
        byte_zero |= 0x08U;
        remaining_x += 9;
    }
    if (remaining_x >= 2) {
        byte_one |= 0x01U;
        remaining_x -= 3;
    } else if (remaining_x <= -2) {
        byte_one |= 0x02U;
        remaining_x += 3;
    }
    if (remaining_x >= 1) {
        byte_zero |= 0x01U;
    } else if (remaining_x <= -1) {
        byte_zero |= 0x02U;
    }

    if (remaining_y >= 41) {
        byte_two |= 0x20U;
        remaining_y -= 81;
    } else if (remaining_y <= -41) {
        byte_two |= 0x10U;
        remaining_y += 81;
    }
    if (remaining_y >= 14) {
        byte_one |= 0x20U;
        remaining_y -= 27;
    } else if (remaining_y <= -14) {
        byte_one |= 0x10U;
        remaining_y += 27;
    }
    if (remaining_y >= 5) {
        byte_zero |= 0x20U;
        remaining_y -= 9;
    } else if (remaining_y <= -5) {
        byte_zero |= 0x10U;
        remaining_y += 9;
    }
    if (remaining_y >= 2) {
        byte_one |= 0x80U;
        remaining_y -= 3;
    } else if (remaining_y <= -2) {
        byte_one |= 0x40U;
        remaining_y += 3;
    }
    if (remaining_y >= 1) {
        byte_zero |= 0x80U;
    } else if (remaining_y <= -1) {
        byte_zero |= 0x40U;
    }

    triplet_out[0] = byte_zero;
    triplet_out[1] = byte_one;
    triplet_out[2] = byte_two;
}

static size_t build_synthetic_pec_payload(uint8_t *buffer, size_t capacity) {
    if (capacity < PEC_HEADER_SIZE + 64U) {
        return 0U;
    }
    memset(buffer, 0, PEC_HEADER_SIZE);
    memcpy(buffer, "LA:SYNTHETIC    ", 16U);
    buffer[48] = 1U; /* 2 colors */
    buffer[49] = 5U; /* Brother red */
    buffer[50] = 20U; /* Brother black */

    size_t cursor = PEC_HEADER_SIZE;
    static const uint8_t stitch_stream[] = {
        /* First color block: 1-byte deltas forming a cross */
        0x00U, 0x00U,
        18U, 18U,
        0U, (uint8_t)(128U - 18U),
        (uint8_t)(128U - 18U), 18U,
        /* 2-byte jump (+36, 0) using jump flag 0x10 */
        0x90U, 0x24U, 0x80U, 0x00U,
        /* Color change */
        0xFEU, 0xB0U, 0x01U,
        /* Second color block: 1-byte and 2-byte signed stitches */
        0x00U, 0x00U,
        18U, 18U,
        0U, (uint8_t)(128U - 18U),
        0x8FU, 0xEEU, 0x80U, 0x12U,
        /* End of PEC */
        0xFFU
    };
    memcpy(buffer + cursor, stitch_stream, sizeof(stitch_stream));
    cursor += sizeof(stitch_stream);
    return cursor;
}

static bool write_synthetic_pes_and_pec(const char *pes_path, const char *pec_path) {
    uint8_t pec_payload[PEC_HEADER_SIZE + 64U] = {};
    const size_t pec_length = build_synthetic_pec_payload(pec_payload, sizeof(pec_payload));
    if (pec_length == 0U) {
        return false;
    }

    uint8_t pec_file[8U + sizeof(pec_payload)] = {};
    memcpy(pec_file, "#PEC0001", 8U);
    memcpy(pec_file + 8U, pec_payload, pec_length);
    if (!write_binary_file(pec_path, pec_file, 8U + pec_length)) {
        return false;
    }

    uint8_t pes_file[16U + sizeof(pec_payload)] = {};
    memcpy(pes_file, "#PES0060", 8U);
    pes_file[8] = 16U;
    pes_file[9] = 0U;
    pes_file[10] = 0U;
    pes_file[11] = 0U;
    memcpy(pes_file + 16U, pec_payload, pec_length);
    return write_binary_file(pes_path, pes_file, 16U + pec_length);
}

static bool write_synthetic_dst(const char *dst_path) {
    uint8_t dst_file[DST_HEADER_SIZE + 36U] = {};
    memset(dst_file, ' ', DST_HEADER_SIZE);
    memcpy(dst_file, "LA:SYNTHETIC_DST", 16U);
    dst_file[DST_HEADER_SIZE - 1U] = 0x1AU;

    size_t cursor = DST_HEADER_SIZE;
    const int32_t deltas[][3] = {
        {0, 0, 0x00},
        {18, 18, 0x00},
        {0, -18, 0x00},
        {-18, 18, 0x00},
        {36, 0, 0x80},
        {0, 0, 0xC0},
        {0, 0, 0x00},
        {18, 18, 0x00},
        {0, -18, 0x00},
        {-18, 18, 0x00}
    };
    const size_t step_count = sizeof(deltas) / sizeof(deltas[0]);
    for (size_t step_index = 0U; step_index < step_count; step_index += 1U) {
        encode_dst_triplet(
            deltas[step_index][0],
            deltas[step_index][1],
            (uint8_t)deltas[step_index][2],
            dst_file + cursor
        );
        cursor += 3U;
    }
    dst_file[cursor] = 0x00U;
    dst_file[cursor + 1U] = 0x00U;
    dst_file[cursor + 2U] = 0xF3U;
    cursor += 3U;

    return write_binary_file(dst_path, dst_file, cursor);
}

static bool build_synthetic_cross_grid_design(StitchDesign *design_out) {
    /* 10 columns x 14 rows of 5x crosses at 1.8 mm pitch, 2 alternating colors. */
    StripPattern pattern = {};
    pattern.width = 10;
    pattern.height = 14;
    pattern.repeat_x = 1;
    pattern.repeat_y = 1;
    pattern.pitch_units = 18;
    pattern.passes = 5;

    for (int32_t row = 0; row < pattern.height; row += 1) {
        for (int32_t column = 0; column < pattern.width; column += 1) {
            uint8_t color_index = 10U;
            if ((column + row) % 3 == 0) {
                color_index = 1U;
            } else if ((column + row) % 3 == 1) {
                color_index = 4U;
            }
            pattern.cells[row * STRIP_MAX_GRID_DIM + column] = color_index;
        }
    }
    return build_strip_design(&pattern, design_out);
}

static bool test_invalid_and_corrupt_inputs(void) {
    StitchDesign scratch = {};

    const uint8_t truncated_jef[16] = {0x74U, 0x00U, 0x00U, 0x00U, 0x0AU, 0x00U, 0x00U, 0x00U};
    if (!assert_condition(
            !parse_jef_design(truncated_jef, sizeof(truncated_jef), &scratch),
            "truncated JEF must fail safely"
        )) {
        free_stitch_design(&scratch);
        return false;
    }
    free_stitch_design(&scratch);

    uint8_t bad_offset_jef[JEF_HEADER_SIZE + 8U] = {};
    bad_offset_jef[0] = 0xFFU;
    bad_offset_jef[1] = 0xFFU;
    if (!assert_condition(
            !parse_jef_design(bad_offset_jef, sizeof(bad_offset_jef), &scratch),
            "out-of-bounds JEF stitch offset must fail safely"
        )) {
        free_stitch_design(&scratch);
        return false;
    }
    free_stitch_design(&scratch);

    const uint8_t truncated_pes[12] = {'#', 'P', 'E', 'S', '0', '0', '6', '0', 0xFFU, 0xFFU, 0x00U, 0x00U};
    if (!assert_condition(
            !parse_pes_design(truncated_pes, sizeof(truncated_pes), &scratch),
            "truncated PES must fail safely"
        )) {
        free_stitch_design(&scratch);
        return false;
    }
    free_stitch_design(&scratch);

    const uint8_t invalid_pec[32] = {'B', 'A', 'D', '!'};
    if (!assert_condition(
            !parse_pec_design(invalid_pec, sizeof(invalid_pec), &scratch),
            "invalid PEC header must fail safely"
        )) {
        free_stitch_design(&scratch);
        return false;
    }
    free_stitch_design(&scratch);

    const uint8_t truncated_dst[128] = {};
    if (!assert_condition(
            !parse_dst_design(truncated_dst, sizeof(truncated_dst), &scratch),
            "truncated DST must fail safely"
        )) {
        free_stitch_design(&scratch);
        return false;
    }
    free_stitch_design(&scratch);

    printf("[PASS] corrupt and truncated inputs rejected cleanly\n");
    return true;
}

static bool test_synthetic_format_parsers(void) {
    bool passed = false;
    const char *jef_path = "/tmp/embroidery_studio_test_synth.jef";
    const char *jef_plus_path = "/tmp/embroidery_studio_test_synth.jef+";
    const char *pes_path = "/tmp/embroidery_studio_test_synth.pes";
    const char *pec_path = "/tmp/embroidery_studio_test_synth.pec";
    const char *dst_path = "/tmp/embroidery_studio_test_synth.dst";

    StitchDesign base_design = {};
    StitchDesign loaded = {};
    uint8_t *jef_bytes = nullptr;
    uint8_t *jef_plus_bytes = nullptr;
    size_t jef_size = 0U;

    if (!assert_condition(build_synthetic_cross_grid_design(&base_design), "build synthetic base design") ||
        !assert_condition(write_jef_file(&base_design, jef_path), "write synthetic JEF")) {
        goto cleanup;
    }

    if (!assert_condition(read_binary_file(jef_path, &jef_bytes, &jef_size), "read synthetic JEF bytes")) {
        goto cleanup;
    }
    const size_t metadata_bytes = 64U;
    jef_plus_bytes = (uint8_t *)malloc(jef_size + metadata_bytes);
    if (!assert_condition(jef_plus_bytes != nullptr, "allocate JEF+ buffer")) {
        goto cleanup;
    }
    memcpy(jef_plus_bytes, jef_bytes, jef_size);
    memset(jef_plus_bytes + jef_size, 0x5AU, metadata_bytes);
    if (!assert_condition(
            write_binary_file(jef_plus_path, jef_plus_bytes, jef_size + metadata_bytes),
            "write synthetic JEF+"
        )) {
        goto cleanup;
    }

    if (!assert_condition(write_synthetic_pes_and_pec(pes_path, pec_path), "write synthetic PES and PEC") ||
        !assert_condition(write_synthetic_dst(dst_path), "write synthetic DST")) {
        goto cleanup;
    }

    const char *format_paths[5] = {jef_path, jef_plus_path, pes_path, pec_path, dst_path};
    const size_t min_colors[5] = {3U, 3U, 2U, 2U, 2U};
    const size_t min_stitches[5] = {500U, 500U, 6U, 6U, 6U};

    for (size_t format_index = 0U; format_index < 5U; format_index += 1U) {
        free_stitch_design(&loaded);
        if (!assert_condition(
                load_embroidery_file(format_paths[format_index], &loaded),
                "load synthetic embroidery format"
            )) {
            goto cleanup;
        }
        const DesignStats stats = compute_design_stats(&loaded);
        if (!assert_condition(
                loaded.has_bounds &&
                stats.stitch_count >= min_stitches[format_index] &&
                stats.color_count >= min_colors[format_index],
                "synthetic format stitch and color counts valid"
            )) {
            goto cleanup;
        }
    }

    printf("[PASS] standalone synthetic parsers (.jef, .jef+, .pes, .pec, .dst)\n");
    passed = true;

cleanup:
    free(jef_plus_bytes);
    free(jef_bytes);
    free_stitch_design(&loaded);
    free_stitch_design(&base_design);
    remove(jef_path);
    remove(jef_plus_path);
    remove(pes_path);
    remove(pec_path);
    remove(dst_path);
    return passed;
}

/* Regression test: 1-cross-wide x 10-row-high Cut must leave neighbors intact. */
static bool test_narrow_cut_regression(const StitchDesign *original, CrossGridInfo grid) {
    bool passed = false;
    const char *cut_path = "/tmp/embroidery_studio_test_narrow_cut.jef";
    const char *crop_path = "/tmp/embroidery_studio_test_narrow_crop.jef";
    uint8_t *keep_mask = nullptr;
    StitchDesign cut_result = {};
    StitchDesign crop_result = {};

    const int32_t pitch = grid.cross_pitch_units;
    const int32_t target_left = original->minimum_x + 4 * pitch;
    const int32_t target_top = original->minimum_y + 2 * pitch;
    const CutRectangle narrow_box = {target_left, target_top, target_left + pitch, target_top + 10 * pitch};
    const CutRectangle left_neighbor_box = {target_left - pitch, target_top, target_left, target_top + 10 * pitch};
    const CutRectangle right_neighbor_box = {target_left + pitch, target_top, target_left + 2 * pitch, target_top + 10 * pitch};
    const CutRectangle above_box = {original->minimum_x, original->minimum_y, original->maximum_x, target_top};
    const CutRectangle below_box = {original->minimum_x, target_top + 10 * pitch, original->maximum_x, original->maximum_y};

    const size_t total_segments = count_design_segments(original);
    keep_mask = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    if (!assert_condition(keep_mask != nullptr, "allocate regression keep mask")) {
        goto cleanup;
    }

    if (!assert_condition(
            build_edit_segment_mask(
                original,
                grid,
                EDIT_CUT_OUT,
                narrow_box,
                0,
                false,
                keep_mask,
                total_segments
            ),
            "build_edit_segment_mask for narrow 1x10 Cut"
        )) {
        goto cleanup;
    }

    size_t removed_inside = 0U;
    size_t removed_left = 0U;
    size_t removed_right = 0U;
    size_t removed_below = 0U;
    size_t removed_above = 0U;
    size_t flat_segment = 0U;

    for (size_t chain_index = 0U; chain_index < original->chain_count; chain_index += 1U) {
        const StitchChain chain = original->chains[chain_index];
        if (chain.point_count < 2U) {
            continue;
        }
        const size_t chain_segments = chain.point_count - 1U;
        if (chain.color_block_index >= original->block_count ||
            !original->blocks[chain.color_block_index].enabled) {
            flat_segment += chain_segments;
            continue;
        }
        const StitchPoint *points = &original->points[chain.point_offset];
        for (size_t local_index = 0U; local_index < chain_segments; local_index += 1U) {
            if (keep_mask[flat_segment + local_index] == 0U) {
                const int32_t midpoint_x =
                    (int32_t)(((int64_t)points[local_index].position_x +
                               (int64_t)points[local_index + 1U].position_x) / 2LL);
                const int32_t midpoint_y =
                    (int32_t)(((int64_t)points[local_index].position_y +
                               (int64_t)points[local_index + 1U].position_y) / 2LL);
                if (point_is_strictly_inside_rectangle(midpoint_x, midpoint_y, narrow_box)) {
                    removed_inside += 1U;
                } else if (point_is_strictly_inside_rectangle(midpoint_x, midpoint_y, left_neighbor_box)) {
                    removed_left += 1U;
                } else if (point_is_strictly_inside_rectangle(midpoint_x, midpoint_y, right_neighbor_box)) {
                    removed_right += 1U;
                } else if (midpoint_y > narrow_box.maximum_y) {
                    removed_below += 1U;
                } else if (midpoint_y < narrow_box.minimum_y) {
                    removed_above += 1U;
                }
            }
        }
        flat_segment += chain_segments;
    }

    if (!assert_condition(
            removed_inside >= 100U &&
            removed_left == 0U &&
            removed_right == 0U &&
            removed_below == 0U &&
            removed_above == 0U,
            "narrow 1x10 Cut removes ONLY crosses inside box with 0 collateral damage"
        )) {
        goto cleanup;
    }

    const size_t before_left = count_segments_with_midpoint_in_box(original, left_neighbor_box, true);
    const size_t before_right = count_segments_with_midpoint_in_box(original, right_neighbor_box, true);
    const size_t before_below = count_segments_with_midpoint_in_box(original, below_box, true);
    const size_t before_above = count_segments_with_midpoint_in_box(original, above_box, true);

    if (!assert_condition(
            apply_edit_operation(original, grid, EDIT_CUT_OUT, narrow_box, 0, false, &cut_result),
            "apply_edit_operation narrow 1x10 Cut"
        )) {
        goto cleanup;
    }

    const size_t after_inside = count_segments_with_midpoint_in_box(&cut_result, narrow_box, true);
    const size_t after_left = count_segments_with_midpoint_in_box(&cut_result, left_neighbor_box, true);
    const size_t after_right = count_segments_with_midpoint_in_box(&cut_result, right_neighbor_box, true);
    const size_t after_below = count_segments_with_midpoint_in_box(&cut_result, below_box, true);
    const size_t after_above = count_segments_with_midpoint_in_box(&cut_result, above_box, true);

    if (!assert_condition(
            after_inside == 0U &&
            after_left >= before_left &&
            after_right >= before_right &&
            after_below >= before_below &&
            after_above >= before_above,
            "committed 1x10 Cut keeps 100% of left, right, above, and below stitches intact"
        )) {
        goto cleanup;
    }

    if (!assert_condition(write_jef_file(&cut_result, cut_path), "write narrow cut JEF") ||
        !reload_and_verify_jef(cut_path, 500U, 3U)) {
        goto cleanup;
    }

    if (!assert_condition(
            apply_edit_operation(original, grid, EDIT_CROP_KEEP, narrow_box, 0, false, &crop_result),
            "apply_edit_operation narrow 1x10 Crop Keep"
        )) {
        goto cleanup;
    }
    const int32_t crop_width = crop_result.maximum_x - crop_result.minimum_x;
    const int32_t crop_height = crop_result.maximum_y - crop_result.minimum_y;
    if (!assert_condition(
            crop_width <= pitch + 4 && crop_height <= 10 * pitch + 4 &&
            compute_design_stats(&crop_result).stitch_count >= 100U,
            "narrow 1x10 Crop Keep isolates exact 1-column x 10-row strip"
        )) {
        goto cleanup;
    }
    if (!assert_condition(write_jef_file(&crop_result, crop_path), "write narrow crop JEF") ||
        !reload_and_verify_jef(crop_path, 100U, 1U)) {
        goto cleanup;
    }

    printf("[PASS] 1x10 narrow Cut & Crop regression test (removed=%zu, collateral=0)\n", removed_inside);
    passed = true;

cleanup:
    free_stitch_design(&crop_result);
    free_stitch_design(&cut_result);
    free(keep_mask);
    remove(cut_path);
    remove(crop_path);
    return passed;
}

static bool test_core_editing_workflows(void) {
    bool passed = false;
    const char *base_path = "/tmp/embroidery_studio_test_workflow_base.jef";
    const char *work_path = "/tmp/embroidery_studio_test_workflow_out.jef";
    const char *split_one_path = "/tmp/embroidery_studio_test_split1.jef";
    const char *split_two_path = "/tmp/embroidery_studio_test_split2.jef";

    StitchDesign built = {};
    StitchDesign original = {};
    StitchDesign edited = {};
    StitchDesign part_one = {};
    StitchDesign part_two = {};
    StitchDesign strip_design = {};
    StitchDesign combined = {};
    uint8_t *segment_mask = nullptr;
    uint8_t *shifted_mask = nullptr;
    uint8_t *second_shifted_mask = nullptr;

    if (!assert_condition(build_synthetic_cross_grid_design(&built), "build synthetic workflow grid") ||
        !assert_condition(write_jef_file(&built, base_path), "export synthetic workflow JEF") ||
        !assert_condition(load_embroidery_file(base_path, &original), "reload synthetic workflow JEF")) {
        goto cleanup;
    }

    const DesignStats original_stats = compute_design_stats(&original);
    const CrossGridInfo grid = detect_cross_stitch_grid(&original);
    if (!assert_condition(
            grid.detected_from_design && grid.cross_pitch_units == 18 && grid.cross_passes == 5,
            "auto-detect pitch=18 passes=5x on synthetic grid"
        )) {
        goto cleanup;
    }

    if (!test_narrow_cut_regression(&original, grid)) {
        goto cleanup;
    }

    /* 1. Sel X: select one cross cell and delete with locks. */
    const size_t total_segments = count_design_segments(&original);
    segment_mask = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    if (!assert_condition(segment_mask != nullptr, "allocate segment mask")) {
        goto cleanup;
    }

    const int32_t sample_x = original.minimum_x + 3 * grid.cross_pitch_units + grid.cross_pitch_units / 2;
    const int32_t sample_y = original.minimum_y + 5 * grid.cross_pitch_units + grid.cross_pitch_units / 2;
    CutRectangle resolved_cross_box = {};
    const size_t cell_hits = select_cross_at_point_in_mask(
        &original,
        grid,
        sample_x,
        sample_y,
        segment_mask,
        total_segments,
        false,
        &resolved_cross_box
    );
    if (!assert_condition(cell_hits >= 2U, "Sel X matches segments in cell")) {
        goto cleanup;
    }
    if (!assert_condition(
            delete_masked_segments(&original, grid.cross_pitch_units, segment_mask, total_segments, &edited),
            "Sel X delete masked cell"
        )) {
        goto cleanup;
    }
    const DesignStats after_sel_x = compute_design_stats(&edited);
    if (!assert_condition(
            after_sel_x.stitch_count < original_stats.stitch_count && after_sel_x.lock_count >= 1U,
            "Sel X delete reduces stitches and inserts tie-off locks"
        )) {
        goto cleanup;
    }
    if (!assert_condition(write_jef_file(&edited, work_path), "write sel_x JEF") ||
        !reload_and_verify_jef(work_path, 500U, 2U)) {
        goto cleanup;
    }
    free_stitch_design(&edited);
    printf("[PASS] Sel X single-cross selection & locked deletion\n");

    /* 2. Sel Elem: spatial-hash BFS, recolor, chained arrow shift, delete. */
    memset(segment_mask, 0, total_segments);
    size_t seed_chain = 0U;
    if (!assert_condition(
            find_nearest_chain_at_point(&original, sample_x, sample_y, grid.cross_pitch_units, &seed_chain),
            "find_nearest_chain_at_point finds seed chain"
        )) {
        goto cleanup;
    }
    const size_t element_segments = select_connected_element_in_mask(
        &original,
        grid,
        seed_chain,
        segment_mask,
        total_segments,
        false
    );
    if (!assert_condition(element_segments >= cell_hits, "Sel Elem selects connected element")) {
        goto cleanup;
    }
    if (!assert_condition(
            recolor_masked_segments(&original, segment_mask, total_segments, 12U, &edited),
            "Sel Elem recolor to JEF palette index 12"
        )) {
        goto cleanup;
    }
    if (!assert_condition(write_jef_file(&edited, work_path), "write recolor JEF") ||
        !reload_and_verify_jef(work_path, 500U, 2U)) {
        goto cleanup;
    }
    free_stitch_design(&edited);

    size_t shifted_mask_length = 0U;
    if (!assert_condition(
            shift_masked_segments(
                &original,
                segment_mask,
                total_segments,
                grid.cross_pitch_units,
                0,
                &edited,
                &shifted_mask,
                &shifted_mask_length
            ),
            "Sel Elem first arrow shift"
        )) {
        goto cleanup;
    }
    size_t second_mask_length = 0U;
    if (!assert_condition(
            shift_masked_segments(
                &edited,
                shifted_mask,
                shifted_mask_length,
                0,
                grid.cross_pitch_units,
                &combined,
                &second_shifted_mask,
                &second_mask_length
            ),
            "Sel Elem second arrow shift with updated mask"
        )) {
        goto cleanup;
    }
    if (!assert_condition(write_jef_file(&combined, work_path), "write shift JEF") ||
        !reload_and_verify_jef(work_path, 500U, 2U)) {
        goto cleanup;
    }
    free_stitch_design(&edited);
    free_stitch_design(&combined);

    if (!assert_condition(
            delete_masked_segments(&original, grid.cross_pitch_units, segment_mask, total_segments, &edited),
            "Sel Elem delete element"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            compute_design_stats(&edited).stitch_count < original_stats.stitch_count,
            "Sel Elem delete reduces stitches"
        )) {
        goto cleanup;
    }
    free_stitch_design(&edited);
    printf("[PASS] Sel Elem BFS, recolor, chained arrow shift, and delete\n");

    /* 3. Strip builder with 1x, 5x, and 6x passes + insert + Merge Colors. */
    constexpr int32_t TEST_PASS_MODES[3] = {1, 5, 6};
    for (size_t mode_index = 0U; mode_index < 3U; mode_index += 1U) {
        StripPattern pattern = {};
        pattern.width = 3;
        pattern.height = 5;
        pattern.repeat_x = 1;
        pattern.repeat_y = 6;
        pattern.pitch_units = grid.cross_pitch_units;
        pattern.passes = TEST_PASS_MODES[mode_index];
        pattern.cells[0 * STRIP_MAX_GRID_DIM + 1] = 10U;
        pattern.cells[1 * STRIP_MAX_GRID_DIM + 0] = 10U;
        pattern.cells[1 * STRIP_MAX_GRID_DIM + 2] = 10U;
        pattern.cells[2 * STRIP_MAX_GRID_DIM + 0] = 10U;
        pattern.cells[2 * STRIP_MAX_GRID_DIM + 1] = 1U;
        pattern.cells[2 * STRIP_MAX_GRID_DIM + 2] = 10U;
        pattern.cells[3 * STRIP_MAX_GRID_DIM + 0] = 10U;
        pattern.cells[3 * STRIP_MAX_GRID_DIM + 2] = 10U;
        pattern.cells[4 * STRIP_MAX_GRID_DIM + 1] = 10U;

        free_stitch_design(&strip_design);
        if (!assert_condition(build_strip_design(&pattern, &strip_design), "build strip design")) {
            goto cleanup;
        }
        const CrossGridInfo strip_grid = detect_cross_stitch_grid(&strip_design);
        if (!assert_condition(
                strip_grid.cross_pitch_units == 18 &&
                strip_grid.cross_passes == TEST_PASS_MODES[mode_index],
                "strip pass count round-trip 1x/5x/6x"
            )) {
            goto cleanup;
        }
    }

    if (!assert_condition(
            insert_design_fragment(&original, &strip_design, 12 * grid.cross_pitch_units, 0, &combined),
            "insert strip fragment"
        )) {
        goto cleanup;
    }
    const size_t blocks_before_merge = combined.block_count;
    const size_t stitches_before_merge = compute_design_stats(&combined).stitch_count;
    if (!assert_condition(merge_duplicate_color_blocks(&combined), "merge duplicate color blocks")) {
        goto cleanup;
    }
    if (!assert_condition(
            combined.block_count <= blocks_before_merge &&
            compute_design_stats(&combined).stitch_count == stitches_before_merge,
            "Merge Colors preserves exact stitch count"
        )) {
        goto cleanup;
    }
    if (!assert_condition(write_jef_file(&combined, work_path), "write merged JEF") ||
        !reload_and_verify_jef(work_path, original_stats.stitch_count, 3U)) {
        goto cleanup;
    }
    free_stitch_design(&combined);
    printf("[PASS] Strip generator (1x/5x/6x passes), fragment insert, and Merge Colors\n");

    /* 4. Crop Keep, Cut Out, Split V/H, Clone, Transforms, Color Order/Delete. */
    const CutRectangle crop_box = {
        original.minimum_x + 2 * grid.cross_pitch_units,
        original.minimum_y + 2 * grid.cross_pitch_units,
        original.maximum_x - 2 * grid.cross_pitch_units,
        original.maximum_y - 2 * grid.cross_pitch_units
    };
    if (!assert_condition(
            apply_edit_operation(&original, grid, EDIT_CROP_KEEP, crop_box, 0, false, &edited),
            "Crop Keep"
        ) ||
        !assert_condition(
            insert_design_fragment(&original, &edited, 12 * grid.cross_pitch_units, 0, &combined),
            "Clone fragment insert"
        )) {
        goto cleanup;
    }
    free_stitch_design(&combined);
    free_stitch_design(&edited);

    const CutRectangle empty_box = {};
    const int32_t split_x = (original.minimum_x + original.maximum_x) / 2;
    const int32_t split_y = (original.minimum_y + original.maximum_y) / 2;

    if (!assert_condition(
            apply_edit_operation(&original, grid, EDIT_SPLIT_VERTICAL, empty_box, split_x, false, &part_one) &&
            apply_edit_operation(&original, grid, EDIT_SPLIT_VERTICAL, empty_box, split_x, true, &part_two),
            "Split Vertical"
        ) ||
        !assert_condition(
            write_jef_file(&part_one, split_one_path) &&
            write_jef_file(&part_two, split_two_path),
            "write Split V JEFs"
        ) ||
        !reload_and_verify_jef(split_one_path, 100U, 1U) ||
        !reload_and_verify_jef(split_two_path, 100U, 1U)) {
        goto cleanup;
    }
    free_stitch_design(&part_one);
    free_stitch_design(&part_two);

    if (!assert_condition(
            apply_edit_operation(&original, grid, EDIT_SPLIT_HORIZONTAL, empty_box, split_y, false, &part_one) &&
            apply_edit_operation(&original, grid, EDIT_SPLIT_HORIZONTAL, empty_box, split_y, true, &part_two),
            "Split Horizontal"
        ) ||
        !assert_condition(
            write_jef_file(&part_one, split_one_path) &&
            write_jef_file(&part_two, split_two_path),
            "write Split H JEFs"
        ) ||
        !reload_and_verify_jef(split_one_path, 100U, 1U) ||
        !reload_and_verify_jef(split_two_path, 100U, 1U)) {
        goto cleanup;
    }
    free_stitch_design(&part_one);
    free_stitch_design(&part_two);

    if (!assert_condition(clone_stitch_design(&original, &edited), "clone for transforms")) {
        goto cleanup;
    }
    rotate_design_90_clockwise(&edited);
    mirror_design_horizontal(&edited);
    mirror_design_vertical(&edited);
    if (!assert_condition(move_color_block_order(&edited, 0U, 1), "move color block down") ||
        !assert_condition(move_color_block_order(&edited, 1U, -1), "move color block up") ||
        !assert_condition(remove_color_block_at(&edited, edited.block_count - 1U), "remove last block")) {
        goto cleanup;
    }
    shift_design_center(&edited, 20, -20);
    center_stitch_design(&edited);
    if (!assert_condition(write_jef_file(&edited, work_path), "write transform JEF") ||
        !reload_and_verify_jef(work_path, 200U, 1U)) {
        goto cleanup;
    }
    free_stitch_design(&edited);
    printf("[PASS] Crop, Clone, Split V/H, Rotate/Flip, Color Order/Delete\n");

    passed = true;

cleanup:
    free(second_shifted_mask);
    free(shifted_mask);
    free(segment_mask);
    free_stitch_design(&combined);
    free_stitch_design(&strip_design);
    free_stitch_design(&part_two);
    free_stitch_design(&part_one);
    free_stitch_design(&edited);
    free_stitch_design(&original);
    free_stitch_design(&built);
    remove(base_path);
    remove(work_path);
    remove(split_one_path);
    remove(split_two_path);
    return passed;
}

static bool test_draw_x_and_unique_paths(void) {
    bool passed = false;
    const char *base_stem_path = "/tmp/embroidery_studio_test_draw.jef";
    char first_path[256] = {};
    char second_path[256] = {};
    StitchDesign drawn = {};

    size_t red_block = 0U;
    if (!assert_condition(
            design_append_block(&drawn, janome_palette[10], 10U, true, &red_block),
            "append red color block"
        )) {
        goto cleanup;
    }

    CrossGridInfo grid = {};
    grid.cross_pitch_units = 18;
    grid.cross_passes = 5;

    for (int32_t column = 0; column < 4; column += 1) {
        if (!assert_condition(
                draw_single_cross_into_design(&drawn, grid, column, 0, red_block),
                "draw single 5x cross"
            )) {
            goto cleanup;
        }
    }

    const int32_t width_units = drawn.maximum_x - drawn.minimum_x;
    const int32_t height_units = drawn.maximum_y - drawn.minimum_y;
    if (!assert_condition(width_units == 72 && height_units == 18, "Draw X 4 crosses = 7.2 x 1.8 mm")) {
        goto cleanup;
    }

    remove("/tmp/embroidery_studio_test_draw_draw_x.jef");
    remove("/tmp/embroidery_studio_test_draw_draw_x_2.jef");
    if (!assert_condition(
            build_unique_suffixed_jef_path(base_stem_path, "_draw_x", first_path, sizeof(first_path)),
            "build first unique path"
        ) ||
        !assert_condition(write_jef_file(&drawn, first_path), "write first Draw X JEF") ||
        !assert_condition(
            build_unique_suffixed_jef_path(base_stem_path, "_draw_x", second_path, sizeof(second_path)),
            "build second unique path"
        ) ||
        !assert_condition(strcmp(first_path, second_path) != 0, "unique path avoids overwriting") ||
        !reload_and_verify_jef(first_path, 20U, 1U)) {
        goto cleanup;
    }

    const size_t total_segments = count_design_segments(&drawn);
    uint8_t *mask = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    if (!assert_condition(mask != nullptr, "allocate rect mask")) {
        goto cleanup;
    }
    const CutRectangle box = {-5, -5, 40, 25};
    const size_t box_selected = select_crosses_in_rectangle_mask(&drawn, grid, box, mask, total_segments);
    free(mask);
    if (!assert_condition(box_selected > 0U, "select_crosses_in_rectangle_mask selects crosses")) {
        goto cleanup;
    }

    printf("[PASS] Draw X (5x), unique JEF path generation, and rectangle cross selection\n");
    passed = true;

cleanup:
    if (first_path[0] != '\0') {
        remove(first_path);
    }
    free_stitch_design(&drawn);
    return passed;
}

static bool has_supported_extension(const char *file_name) {
    const char *last_dot = strrchr(file_name, '.');
    if (last_dot == nullptr || last_dot[1] == '\0') {
        return false;
    }
    const char *extension = last_dot + 1;
    return strings_equal_ignore_case(extension, "jef") ||
           strings_equal_ignore_case(extension, "jef+") ||
           strings_equal_ignore_case(extension, "pes") ||
           strings_equal_ignore_case(extension, "pec") ||
           strings_equal_ignore_case(extension, "dst");
}

static bool test_optional_real_directory(void) {
    const char *test_dir = getenv("EMB_TEST_DIR");
    if (test_dir == nullptr || test_dir[0] == '\0') {
        return true;
    }

    DIR *directory = opendir(test_dir);
    if (directory == nullptr) {
        fprintf(stderr, "TEST FAILED: cannot open EMB_TEST_DIR=%s\n", test_dir);
        return false;
    }

    size_t checked_files = 0U;
    bool all_ok = true;
    for (struct dirent *entry = readdir(directory); entry != nullptr; entry = readdir(directory)) {
        if (entry->d_name[0] == '.' || !has_supported_extension(entry->d_name)) {
            continue;
        }
        char full_path[1024] = {};
        const int written = snprintf(full_path, sizeof(full_path), "%s/%s", test_dir, entry->d_name);
        if (written <= 0 || (size_t)written >= sizeof(full_path)) {
            continue;
        }
        struct stat file_info = {};
        if (stat(full_path, &file_info) != 0 || !S_ISREG(file_info.st_mode)) {
            continue;
        }
        StitchDesign design = {};
        if (!load_embroidery_file(full_path, &design)) {
            fprintf(stderr, "TEST FAILED: EMB_TEST_DIR failed to load %s\n", full_path);
            all_ok = false;
            free_stitch_design(&design);
            break;
        }
        const CrossGridInfo grid = detect_cross_stitch_grid(&design);
        const DesignStats stats = compute_design_stats(&design);
        printf(
            "[INFO] EMB_TEST_DIR %s: stitches=%zu colors=%zu pitch=%.1fmm %dx\n",
            entry->d_name,
            stats.stitch_count,
            stats.color_count,
            (double)grid.cross_pitch_units * 0.1,
            grid.cross_passes
        );
        free_stitch_design(&design);
        checked_files += 1U;
    }

    closedir(directory);
    if (all_ok) {
        printf("[PASS] EMB_TEST_DIR checked %zu real embroidery file(s)\n", checked_files);
    }
    return all_ok;
}

static bool test_stage1_security_and_correctness_regressions(void) {
    bool passed = false;
    const char *unsorted_jef_path = "/tmp/embroidery_studio_test_unsorted.jef";
    char temp_probe_path[256] = {};
    StitchDesign unsorted = {};
    StitchDesign reloaded = {};
    StitchDesign corrupt_blocks = {};
    StitchDesign duplicate_blocks = {};
    StitchDesign pitch28_source = {};
    StitchDesign pitch28_deleted = {};
    StitchDesign zero_chain_design = {};
    StitchDesign history_work = {};
    StitchDesign dir_test = {};
    EditHistory history = {};

    /* 1. write_jef_file with unsorted/interleaved color blocks + atomic overwrite. */
    size_t red_block = 0U;
    size_t blue_block = 0U;
    if (!assert_condition(
            design_append_block(&unsorted, janome_palette[10], 10U, true, &red_block) &&
            design_append_block(&unsorted, janome_palette[12], 12U, true, &blue_block),
            "create 2 color blocks for interleaved JEF export"
        )) {
        goto cleanup;
    }

    const size_t chain_blocks[3] = {red_block, blue_block, red_block};
    for (size_t chain_slot = 0U; chain_slot < 3U; chain_slot += 1U) {
        const size_t offset = unsorted.point_count;
        const int32_t base_x = (int32_t)chain_slot * 36;
        if (!design_append_point(&unsorted, base_x, 0) ||
            !design_append_point(&unsorted, base_x + 18, 18) ||
            !design_append_point(&unsorted, base_x + 18, 0) ||
            !design_append_point(&unsorted, base_x, 18) ||
            !design_append_chain(&unsorted, offset, 4U, chain_blocks[chain_slot], false, false)) {
            goto cleanup;
        }
    }
    recompute_design_bounds(&unsorted);

    if (!assert_condition(
            write_jef_file(&unsorted, unsorted_jef_path) &&
            write_jef_file(&unsorted, unsorted_jef_path),
            "write_jef_file handles interleaved chains and atomic overwrite safely"
        )) {
        goto cleanup;
    }
    (void)snprintf(temp_probe_path, sizeof(temp_probe_path), "%s.tmp.%ld", unsorted_jef_path, (long)getpid());
    if (!assert_condition(!file_already_exists(temp_probe_path), "atomic save leaves no temporary file behind")) {
        goto cleanup;
    }
    if (!assert_condition(load_embroidery_file(unsorted_jef_path, &reloaded), "reload interleaved JEF")) {
        goto cleanup;
    }
    const DesignStats reloaded_stats = compute_design_stats(&reloaded);
    if (!assert_condition(
            reloaded_stats.color_count == 2U && reloaded_stats.stitch_count >= 9U,
            "interleaved JEF grouped into 2 color blocks with stitches intact"
        )) {
        goto cleanup;
    }

    /* 2. build_edit_segment_mask with short mask_length < total_segments (must terminate). */
    const CrossGridInfo default_grid = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 3,
        .raw_detected_passes = 3,
        .diagonal_stitch_count = 0U,
        .detected_from_design = true
    };
    const CutRectangle cut_box = {-10, -10, 20, 20};
    uint8_t tiny_mask[3] = {};
    if (!assert_condition(
            build_edit_segment_mask(&unsorted, default_grid, EDIT_CUT_OUT, cut_box, 0, false, tiny_mask, sizeof(tiny_mask)) &&
            build_edit_segment_mask(&unsorted, default_grid, EDIT_CUT_OUT, cut_box, 0, false, tiny_mask, 1U) &&
            build_edit_segment_mask(&unsorted, default_grid, EDIT_CUT_OUT, cut_box, 0, false, nullptr, 0U),
            "build_edit_segment_mask terminates cleanly on short or empty mask"
        )) {
        goto cleanup;
    }

    /* 3. compact_non_empty_blocks & merge_duplicate_color_blocks OOB index guards + point compaction. */
    if (!assert_condition(clone_stitch_design(&unsorted, &corrupt_blocks), "clone design for OOB block guard")) {
        goto cleanup;
    }
    const size_t points_before_compact = corrupt_blocks.point_count;
    corrupt_blocks.chains[2].color_block_index = 999U;
    if (!assert_condition(
            compact_non_empty_blocks(&corrupt_blocks) &&
            corrupt_blocks.chain_count == 2U &&
            corrupt_blocks.point_count < points_before_compact,
            "compact_non_empty_blocks guards OOB block index and compacts orphaned points"
        )) {
        goto cleanup;
    }

    const size_t points_before_remove = corrupt_blocks.point_count;
    if (!assert_condition(
            remove_color_block_at(&corrupt_blocks, 0U) &&
            corrupt_blocks.block_count == 1U &&
            corrupt_blocks.point_count < points_before_remove,
            "remove_color_block_at compacts orphaned points"
        )) {
        goto cleanup;
    }

    size_t dup_block_zero = 0U;
    size_t dup_block_one = 0U;
    size_t dup_block_two = 0U;
    if (!design_append_block(&duplicate_blocks, janome_palette[10], 10U, true, &dup_block_zero) ||
        !design_append_block(&duplicate_blocks, janome_palette[12], 12U, true, &dup_block_one) ||
        !design_append_block(&duplicate_blocks, janome_palette[10], 10U, true, &dup_block_two)) {
        goto cleanup;
    }
    for (size_t item_index = 0U; item_index < 3U; item_index += 1U) {
        const size_t offset = duplicate_blocks.point_count;
        const size_t block_target = item_index;
        if (!design_append_point(&duplicate_blocks, (int32_t)item_index * 20, 0) ||
            !design_append_point(&duplicate_blocks, (int32_t)item_index * 20 + 18, 18) ||
            !design_append_chain(&duplicate_blocks, offset, 2U, block_target, false, false)) {
            goto cleanup;
        }
    }
    /* Append a chain with an out-of-range color_block_index to verify guard. */
    const size_t bad_offset = duplicate_blocks.point_count;
    if (!design_append_point(&duplicate_blocks, 100, 100) ||
        !design_append_point(&duplicate_blocks, 118, 118) ||
        !design_append_chain(&duplicate_blocks, bad_offset, 2U, 777U, false, false)) {
        goto cleanup;
    }
    const size_t dup_points_before = duplicate_blocks.point_count;
    if (!assert_condition(
            merge_duplicate_color_blocks(&duplicate_blocks) &&
            duplicate_blocks.block_count == 2U &&
            duplicate_blocks.chain_count == 3U &&
            duplicate_blocks.point_count < dup_points_before,
            "merge_duplicate_color_blocks guards OOB block index and compacts points"
        )) {
        goto cleanup;
    }

    /* 4. append_locked_subchain underflow guard & reorder_cutout_chains_by_side zero-point guard. */
    const StitchPoint single_point[1] = {{10, 20}};
    if (!assert_condition(
            !append_locked_subchain(&zero_chain_design, single_point, 0U, 1U, 0U, true, true) &&
            !append_locked_subchain(&zero_chain_design, single_point, 0U, 0U, 0U, true, true),
            "append_locked_subchain rejects run_point_count < 2 without underflow"
        )) {
        goto cleanup;
    }
    if (!design_append_block(&zero_chain_design, janome_palette[10], 10U, true, nullptr) ||
        !design_append_point(&zero_chain_design, -40, 0) ||
        !design_append_point(&zero_chain_design, -22, 18) ||
        !design_append_point(&zero_chain_design, 40, 0) ||
        !design_append_point(&zero_chain_design, 58, 18) ||
        !design_append_chain(&zero_chain_design, 0U, 0U, 0U, false, false) ||
        !design_append_chain(&zero_chain_design, 0U, 2U, 0U, false, false) ||
        !design_append_chain(&zero_chain_design, 2U, 2U, 0U, false, false)) {
        goto cleanup;
    }
    const CutRectangle center_cut = {-10, -10, 10, 10};
    if (!assert_condition(
            reorder_cutout_chains_by_side(&zero_chain_design, center_cut),
            "reorder_cutout_chains_by_side handles zero-point chain without division by zero"
        )) {
        goto cleanup;
    }

    /* 5. Transactional EditHistory undo/redo round-trip. */
    history_init(&history);
    if (!assert_condition(clone_stitch_design(&unsorted, &history_work), "clone initial history state") ||
        !assert_condition(history_push(&history, &history_work), "push history state 0")) {
        goto cleanup;
    }
    const size_t initial_stitches = compute_design_stats(&history_work).stitch_count;
    if (!assert_condition(remove_color_block_at(&history_work, 1U), "mutate history state 1") ||
        !assert_condition(history_push(&history, &history_work), "push history state 1")) {
        goto cleanup;
    }
    const size_t mutated_stitches = compute_design_stats(&history_work).stitch_count;
    if (!assert_condition(mutated_stitches < initial_stitches, "mutated state has fewer stitches") ||
        !assert_condition(history_undo(&history, &history_work), "transactional undo succeeds") ||
        !assert_condition(compute_design_stats(&history_work).stitch_count == initial_stitches, "undo restores exact stitches") ||
        !assert_condition(!history_undo(&history, &history_work), "undo at index 0 safely returns false") ||
        !assert_condition(compute_design_stats(&history_work).stitch_count == initial_stitches, "failed undo preserves design") ||
        !assert_condition(history_redo(&history, &history_work), "transactional redo succeeds") ||
        !assert_condition(compute_design_stats(&history_work).stitch_count == mutated_stitches, "redo restores mutated stitches")) {
        goto cleanup;
    }

    /* 6. delete_masked_segments with real pitch=28 preserves valid 2.8 mm diagonal stitch. */
    size_t pitch28_block = 0U;
    if (!design_append_block(&pitch28_source, janome_palette[10], 10U, true, &pitch28_block) ||
        !design_append_point(&pitch28_source, 0, 0) ||
        !design_append_point(&pitch28_source, 28, 28) ||
        !design_append_point(&pitch28_source, 28, 0) ||
        !design_append_point(&pitch28_source, 0, 28) ||
        !design_append_chain(&pitch28_source, 0U, 4U, pitch28_block, false, false)) {
        goto cleanup;
    }
    const uint8_t pitch28_mask[3] = {0U, 1U, 1U};
    if (!assert_condition(
            delete_masked_segments(&pitch28_source, 28, pitch28_mask, 3U, &pitch28_deleted) &&
            pitch28_deleted.chain_count == 1U &&
            compute_design_stats(&pitch28_deleted).stitch_count >= 1U,
            "delete_masked_segments with pitch=28 preserves single 2.8mm cross diagonal"
        )) {
        goto cleanup;
    }

    /* 7. is_cross_diagonal_for_pitch integer math matches sqrt() reference across pitches 10..50. */
    for (int32_t pitch = MIN_CROSS_PITCH_UNITS; pitch <= MAX_CROSS_PITCH_UNITS; pitch += 1) {
        for (int32_t delta_x = 0; delta_x <= pitch + 15; delta_x += 1) {
            for (int32_t delta_y = delta_x - 4; delta_y <= delta_x + 4; delta_y += 1) {
                if (delta_y < 0) {
                    continue;
                }
                const StitchPoint start_pt = {0, 0};
                const StitchPoint end_pt = {delta_x, delta_y};
                const bool integer_result = is_cross_diagonal_for_pitch(start_pt, end_pt, pitch);

                int32_t axis_diff = delta_x - delta_y;
                if (axis_diff < 0) {
                    axis_diff = -axis_diff;
                }
                bool float_result = false;
                if (axis_diff <= 3) {
                    const double seg_len = sqrt((double)delta_x * (double)delta_x + (double)delta_y * (double)delta_y);
                    const double exp_diag = (double)pitch * sqrt(2.0);
                    float_result = (seg_len >= exp_diag * 0.80 - 1e-9 && seg_len <= exp_diag * 1.20 + 1e-9);
                }
                if (!assert_condition(
                        integer_result == float_result,
                        "is_cross_diagonal_for_pitch integer math matches sqrt reference"
                    )) {
                    goto cleanup;
                }
            }
        }
    }
    const StitchPoint huge_start = {-50000000, -50000000};
    const StitchPoint huge_end = {50000000, 50000000};
    if (!assert_condition(
            !is_cross_diagonal_for_pitch(huge_start, huge_end, 18),
            "is_cross_diagonal_for_pitch rejects huge coordinates without overflow"
        )) {
        goto cleanup;
    }

    /* 8. load_embroidery_file rejects directories via fstat + S_ISREG. */
    if (!assert_condition(
            !load_embroidery_file("/tmp", &dir_test),
            "load_embroidery_file rejects non-regular directory path"
        )) {
        goto cleanup;
    }

    printf("[PASS] Stage 1 security & correctness regressions (8/8 checks)\n");
    passed = true;

cleanup:
    history_clear(&history);
    free_stitch_design(&dir_test);
    free_stitch_design(&history_work);
    free_stitch_design(&zero_chain_design);
    free_stitch_design(&pitch28_deleted);
    free_stitch_design(&pitch28_source);
    free_stitch_design(&duplicate_blocks);
    free_stitch_design(&corrupt_blocks);
    free_stitch_design(&reloaded);
    free_stitch_design(&unsorted);
    remove(unsorted_jef_path);
    return passed;
}

static size_t count_non_background_pixels(const PixelCanvas *canvas, uint32_t background_pixel) {
    size_t drawn_pixels = 0U;
    const size_t total_pixels = (size_t)canvas->width * (size_t)canvas->height;
    for (size_t pixel_index = 0U; pixel_index < total_pixels; pixel_index += 1U) {
        if (canvas->pixels[pixel_index] != background_pixel) {
            drawn_pixels += 1U;
        }
    }
    return drawn_pixels;
}

static bool test_headless_render_modes(void) {
    bool passed = false;
    StitchDesign design = {};
    PixelCanvas canvas = {};
    PixelCanvas ui_canvas = {};
    BlockDedupTable dedup = {};
    EditorState ui_state = {};
    uint8_t *keep_mask = nullptr;
    uint8_t *selection_mask = nullptr;
    uint8_t *hover_mask = nullptr;

    if (!assert_condition(build_synthetic_cross_grid_design(&design), "build design for headless render")) {
        goto cleanup;
    }

    /* Add a non-diagonal contour backstitch chain to test Blocks Pass 2 rendering. */
    const size_t contour_offset = design.point_count;
    if (!design_append_point(&design, design.minimum_x, design.minimum_y) ||
        !design_append_point(&design, design.maximum_x, design.minimum_y) ||
        !design_append_point(&design, design.maximum_x, design.maximum_y) ||
        !design_append_chain(&design, contour_offset, 3U, 0U, true, true)) {
        goto cleanup;
    }
    recompute_design_bounds(&design);

    const CrossGridInfo grid = detect_cross_stitch_grid(&design);
    const size_t total_segments = count_design_segments(&design);
    keep_mask = (uint8_t *)malloc(total_segments);
    selection_mask = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    hover_mask = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    if (!assert_condition(
            keep_mask != nullptr && selection_mask != nullptr && hover_mask != nullptr,
            "allocate headless render masks"
        )) {
        goto cleanup;
    }
    for (size_t segment_index = 0U; segment_index < total_segments; segment_index += 1U) {
        if ((segment_index % 4U) == 0U) {
            keep_mask[segment_index] = 0U;
        } else {
            keep_mask[segment_index] = 1U;
        }
        if (segment_index < 20U) {
            selection_mask[segment_index] = 1U;
        } else if (segment_index < 40U) {
            hover_mask[segment_index] = 1U;
        }
    }

    if (!assert_condition(init_pixel_canvas(&canvas, 320, 240), "init 320x240 headless PixelCanvas") ||
        !assert_condition(init_block_dedup_table(&dedup), "init headless BlockDedupTable")) {
        goto cleanup;
    }

    const uint32_t background = pack_rgb_pixel(245U, 246U, 248U);
    const RenderViewport viewport = {0, 0, canvas.width, canvas.height};
    const CameraView camera = {
        .center_x = ((double)design.minimum_x + (double)design.maximum_x) * 0.5,
        .center_y = ((double)design.minimum_y + (double)design.maximum_y) * 0.5,
        .pixels_per_unit = 0.85
    };

    const StitchViewMode modes[3] = {VIEW_MODE_THREAD, VIEW_MODE_BLOCKS, VIEW_MODE_LINE};
    size_t drawn_counts[3] = {};

    for (size_t mode_index = 0U; mode_index < 3U; mode_index += 1U) {
        reset_canvas_clip(&canvas);
        draw_filled_rectangle(&canvas, 0, 0, canvas.width, canvas.height, background);

        DesignRenderParams params = {
            .viewport = viewport,
            .camera = camera,
            .grid = grid,
            .view_mode = modes[mode_index],
            .thread_thickness_index = 2U,
            .show_jumps = true,
            .show_locks = true,
            .draw_overlays = true,
            .world_offset_x = 0,
            .world_offset_y = 0,
            .keep_preview_mask = keep_mask,
            .keep_preview_mask_length = total_segments,
            .selection_mask = selection_mask,
            .selection_mask_length = total_segments,
            .hover_mask = hover_mask,
            .hover_mask_length = total_segments,
            .maximum_stitches_to_draw = total_segments / 2U,
            .block_dedup = &dedup
        };
        render_design_chains(&canvas, &design, &params);
        drawn_counts[mode_index] = count_non_background_pixels(&canvas, background);
    }

    if (!assert_condition(
            drawn_counts[0] > 500U && drawn_counts[1] > 500U && drawn_counts[2] > 500U,
            "headless Thread, Blocks, and Line modes all draw stitch pixels without SDL"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            drawn_counts[0] > drawn_counts[2] && drawn_counts[1] > drawn_counts[2],
            "Thread and Blocks cover more pixels than 1px Line mode"
        )) {
        goto cleanup;
    }

    /* Exercise full headless UI frame rendering (toolbar, panels, grid, hoop, stitches) without SDL. */
    if (!assert_condition(init_pixel_canvas(&ui_canvas, 1280, 720), "init 1280x720 headless UI canvas")) {
        goto cleanup;
    }
    init_default_editor_state(&ui_state);
    if (!assert_condition(clone_stitch_design(&design, &ui_state.design), "clone design into headless EditorState")) {
        goto cleanup;
    }
    ui_state.grid = grid;
    fit_camera_to_design(&ui_state, ui_canvas.width, ui_canvas.height);
    render_editor_frame(&ui_canvas, &ui_state);
    const EditorLayout ui_layout = compute_editor_layout(&ui_state, ui_canvas.width, ui_canvas.height);
    if (!assert_condition(
            ui_layout.top_button_count >= 10U &&
            ui_layout.rail_button_count == 15U &&
            hit_test_editor_buttons(&ui_layout, ui_layout.top_buttons[0].left_x + 4, ui_layout.top_buttons[0].top_y + 4) == COMMAND_OPEN_FILE_DIALOG,
            "headless render_editor_frame and unified hit_test_editor_buttons succeed without SDL"
        )) {
        goto cleanup;
    }

    printf(
        "[PASS] Headless render (no SDL): Thread=%zu px, Blocks=%zu px, Line=%zu px + UI frame\n",
        drawn_counts[0],
        drawn_counts[1],
        drawn_counts[2]
    );
    passed = true;

cleanup:
    free_editor_state(&ui_state);
    free_pixel_canvas(&ui_canvas);
    free_block_dedup_table(&dedup);
    free_pixel_canvas(&canvas);
    free(hover_mask);
    free(selection_mask);
    free(keep_mask);
    free_stitch_design(&design);
    return passed;
}

static bool test_stage2_caches_and_cow_history(void) {
    bool passed = false;
    StitchDesign design = {};
    StitchDesign snapshot_copy = {};
    EditHistory history = {};
    ScratchArena scratch = {};
    DesignSpatialIndex spatial = {};
    CrossClusterCache cross_cache = {};
    uint8_t *mask_plain = nullptr;
    uint8_t *mask_cached = nullptr;
    uint8_t *sel_plain = nullptr;
    uint8_t *sel_indexed = nullptr;
    EditorState editor = {};
    PixelCanvas canvas = {};

    history_init(&history);
    scratch_arena_init(&scratch);
    spatial_index_init(&spatial);
    cross_cluster_cache_init(&cross_cache);
    init_default_editor_state(&editor);

    if (!build_synthetic_cross_grid_design(&design)) {
        goto cleanup;
    }
    const CrossGridInfo grid = detect_cross_stitch_grid(&design);
    const size_t total_segments = count_design_segments(&design);
    if (!assert_condition(total_segments > 500U, "sample grid has enough segments for Stage 2 checks")) {
        goto cleanup;
    }

    /* 1. SharedPointBuffer CoW + EditHistory deduplicated memory accounting. */
    const SharedPointBuffer *initial_buffer = design.point_buffer;
    if (!assert_condition(initial_buffer != nullptr && initial_buffer->ref_count == 1U, "fresh design owns unique SharedPointBuffer")) {
        goto cleanup;
    }
    for (size_t step = 0U; step < 10U; step += 1U) {
        if (!assert_condition(history_push(&history, &design), "history_push with shared points")) {
            goto cleanup;
        }
    }
    if (!assert_condition(
            design.point_buffer == initial_buffer && initial_buffer->ref_count == 11U,
            "10 history snapshots share one SharedPointBuffer with ref_count=11"
        )) {
        goto cleanup;
    }
    const size_t single_point_bytes = design_point_buffer_bytes(&design);
    const size_t expected_history_bytes =
        single_point_bytes + 10U * design_metadata_bytes(&history.states[0]);
    const size_t estimated_bytes = history_estimated_bytes(&history);
    if (!assert_condition(
            estimated_bytes == expected_history_bytes,
            "history_estimated_bytes counts shared SharedPointBuffer only once"
        )) {
        goto cleanup;
    }

    /* Geometry mutation must detach CoW buffer without altering history snapshots. */
    const StitchPoint saved_first_point = history.states[0].points[0];
    rotate_design_90_clockwise(&design);
    if (!assert_condition(
            design.point_buffer != initial_buffer &&
            initial_buffer->ref_count == 10U &&
            history.states[0].points[0].position_x == saved_first_point.position_x &&
            history.states[0].points[0].position_y == saved_first_point.position_y,
            "rotate_design_90_clockwise detaches CoW buffer and preserves history snapshots"
        )) {
        goto cleanup;
    }
    if (!assert_condition(history_undo(&history, &design), "undo restores original unrotated design")) {
        goto cleanup;
    }

    /* 2. SpatialIndex exact equivalence with unindexed ops. */
    if (!assert_condition(
            spatial_index_build(&spatial, &design, grid.cross_pitch_units, &scratch),
            "spatial_index_build succeeds"
        )) {
        goto cleanup;
    }
    const int32_t probe_x = design.minimum_x + 5 * 18 + 9;
    const int32_t probe_y = design.minimum_y + 4 * 18 + 9;
    bool snapped_plain = false;
    bool snapped_indexed = false;
    const CutRectangle box_plain = resolve_cross_box_at_point(&design, grid, probe_x, probe_y, &snapped_plain);
    const CutRectangle box_indexed =
        resolve_cross_box_at_point_indexed(&design, &spatial, grid, probe_x, probe_y, &snapped_indexed);
    if (!assert_condition(
            snapped_plain == snapped_indexed &&
            box_plain.minimum_x == box_indexed.minimum_x &&
            box_plain.maximum_x == box_indexed.maximum_x &&
            box_plain.minimum_y == box_indexed.minimum_y &&
            box_plain.maximum_y == box_indexed.maximum_y,
            "resolve_cross_box_at_point_indexed matches unindexed exactly"
        )) {
        goto cleanup;
    }

    size_t chain_plain = SIZE_MAX;
    size_t chain_indexed = SIZE_MAX;
    const bool found_plain = find_nearest_chain_at_point(&design, probe_x, probe_y, 24, &chain_plain);
    const bool found_indexed = find_nearest_chain_at_point_indexed(&design, &spatial, probe_x, probe_y, 24, &chain_indexed);
    if (!assert_condition(found_plain && found_indexed && chain_plain == chain_indexed, "find_nearest_chain_at_point_indexed matches unindexed")) {
        goto cleanup;
    }

    sel_plain = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    sel_indexed = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    if (sel_plain == nullptr || sel_indexed == nullptr) {
        goto cleanup;
    }
    const size_t elem_plain = select_connected_element_in_mask(&design, grid, chain_plain, sel_plain, total_segments, false);
    const size_t elem_indexed = select_connected_element_in_mask_indexed(&design, &spatial, chain_indexed, sel_indexed, total_segments, false);
    if (!assert_condition(
            elem_plain > 0U && elem_plain == elem_indexed && memcmp(sel_plain, sel_indexed, total_segments) == 0,
            "select_connected_element_in_mask_indexed matches unindexed BFS bit-for-bit"
        )) {
        goto cleanup;
    }

    memset(sel_plain, 0, total_segments);
    memset(sel_indexed, 0, total_segments);
    const size_t cross_plain = select_cross_box_in_mask(&design, box_plain, sel_plain, total_segments, false);
    const size_t cross_indexed = select_cross_box_in_mask_indexed(&design, &spatial, box_indexed, sel_indexed, total_segments, false);
    if (!assert_condition(
            cross_plain > 0U && cross_plain == cross_indexed && memcmp(sel_plain, sel_indexed, total_segments) == 0,
            "select_cross_box_in_mask_indexed matches unindexed bit-for-bit"
        )) {
        goto cleanup;
    }

    /* 3. CrossClusterCache exact bit-for-bit match across Cut/Crop/Split. */
    mask_plain = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    mask_cached = (uint8_t *)calloc(total_segments, sizeof(uint8_t));
    if (mask_plain == nullptr || mask_cached == nullptr) {
        goto cleanup;
    }
    const CutRectangle edit_box = {
        design.minimum_x + 3 * 18,
        design.minimum_y + 2 * 18,
        design.minimum_x + 7 * 18,
        design.minimum_y + 8 * 18
    };
    const EditOperationKind ops[4] = {
        EDIT_CUT_OUT, EDIT_CROP_KEEP, EDIT_SPLIT_VERTICAL, EDIT_SPLIT_HORIZONTAL
    };
    for (size_t op_index = 0U; op_index < 4U; op_index += 1U) {
        if (!assert_condition(
                build_edit_segment_mask(&design, grid, ops[op_index], edit_box, probe_x, false, mask_plain, total_segments) &&
                build_edit_segment_mask_cached(&cross_cache, &design, grid, ops[op_index], edit_box, probe_x, false, mask_cached, total_segments, &scratch) &&
                memcmp(mask_plain, mask_cached, total_segments) == 0,
                "build_edit_segment_mask_cached matches uncached bit-for-bit"
            )) {
            goto cleanup;
        }
    }

    /* 4. Two-layer StitchLayerCache + headless hover update. */
    if (!assert_condition(init_pixel_canvas(&canvas, 1280, 720), "init canvas for Stage 2 render cache test")) {
        goto cleanup;
    }
    if (!assert_condition(clone_stitch_design(&design, &editor.design), "clone design into editor")) {
        goto cleanup;
    }
    editor.grid = grid;
    editor_mark_design_changed(&editor, false);
    fit_camera_to_design(&editor, canvas.width, canvas.height);
    render_editor_frame(&canvas, &editor);
    if (!assert_condition(editor.stitch_cache.valid, "first frame populates StitchLayerCache")) {
        goto cleanup;
    }
    const int32_t hover_screen_x = editor_world_to_screen_x(&editor, canvas.width, canvas.height, probe_x);
    const int32_t hover_screen_y = editor_world_to_screen_y(&editor, canvas.width, canvas.height, probe_y);
    editor_update_canvas_hover(&editor, hover_screen_x, hover_screen_y, canvas.width, canvas.height);
    if (!assert_condition(
            editor.hover_component_id < editor.spatial_index.component_count,
            "Sel Elem hover resolves precomputed component ID without hover_mask allocation"
        )) {
        goto cleanup;
    }
    editor.mouse_screen_x = hover_screen_x;
    editor.mouse_screen_y = hover_screen_y;
    render_editor_frame(&canvas, &editor);

    /* Move hover elsewhere and verify dirty-rect incremental frame matches a fresh full canvas pixel-for-pixel. */
    editor.active_tool = TOOL_SELECT_CROSS;
    clear_hover_preview(&editor);
    editor_update_canvas_hover(&editor, hover_screen_x + 24, hover_screen_y + 12, canvas.width, canvas.height);
    editor.mouse_screen_x = hover_screen_x + 24;
    editor.mouse_screen_y = hover_screen_y + 12;
    render_editor_frame(&canvas, &editor);

    PixelCanvas reference_canvas = {};
    if (!assert_condition(init_pixel_canvas(&reference_canvas, canvas.width, canvas.height), "init reference canvas")) {
        goto cleanup;
    }
    render_editor_frame(&reference_canvas, &editor);
    const size_t frame_bytes = (size_t)canvas.width * (size_t)canvas.height * sizeof(uint32_t);
    const bool pixel_exact = (memcmp(canvas.pixels, reference_canvas.pixels, frame_bytes) == 0);
    free_pixel_canvas(&reference_canvas);
    if (!assert_condition(pixel_exact, "dirty-rect incremental hover frame matches fresh full render pixel-for-pixel")) {
        goto cleanup;
    }

    printf("[PASS] Stage 2 caches, CoW SharedPointBuffer, SpatialIndex, and StitchLayerCache\n");
    passed = true;

cleanup:
    free_pixel_canvas(&canvas);
    free_editor_state(&editor);
    free(sel_indexed);
    free(sel_plain);
    free(mask_cached);
    free(mask_plain);
    cross_cluster_cache_free(&cross_cache);
    spatial_index_free(&spatial);
    scratch_arena_free(&scratch);
    history_clear(&history);
    free_stitch_design(&snapshot_copy);
    free_stitch_design(&design);
    return passed;
}

static bool buttons_overlap(const UiButton *first, const UiButton *second) {
    return first->left_x < second->left_x + second->width &&
           first->left_x + first->width > second->left_x &&
           first->top_y < second->top_y + second->height &&
           first->top_y + first->height > second->top_y;
}

static bool verify_button_group_bounds_and_disjoint(
    const UiFont *font,
    const UiButton *buttons,
    size_t count,
    UiRect container,
    const char *label
) {
    for (size_t first_index = 0U; first_index < count; first_index += 1U) {
        const UiButton *btn = &buttons[first_index];
        if (btn->width <= 0 || btn->height <= 0 ||
            btn->left_x < container.x ||
            btn->top_y < container.y ||
            btn->left_x + btn->width > container.x + container.width ||
            btn->top_y + btn->height > container.y + container.height) {
            fprintf(stderr, "Layout bounds violation in %s (button %zu '%s')\n", label, first_index, btn->label);
            return false;
        }
        const int32_t label_width = measure_ui_text_width(font, btn->label);
        if (label_width > btn->width - 4) {
            fprintf(
                stderr,
                "Label overflow in %s (button %zu '%s': text=%d px > width=%d px)\n",
                label,
                first_index,
                btn->label,
                label_width,
                btn->width
            );
            return false;
        }
        for (size_t second_index = first_index + 1U; second_index < count; second_index += 1U) {
            if (buttons_overlap(btn, &buttons[second_index])) {
                fprintf(
                    stderr,
                    "Layout overlap in %s ('%s' vs '%s')\n",
                    label,
                    btn->label,
                    buttons[second_index].label
                );
                return false;
            }
        }
    }
    return true;
}

static size_t count_antialiased_pixels(
    const PixelCanvas *canvas,
    uint32_t background_pixel,
    uint32_t foreground_pixel
) {
    size_t aa_count = 0U;
    const size_t total_pixels = (size_t)canvas->width * (size_t)canvas->height;
    for (size_t pixel_index = 0U; pixel_index < total_pixels; pixel_index += 1U) {
        const uint32_t pixel = canvas->pixels[pixel_index];
        if (pixel != background_pixel && pixel != foreground_pixel) {
            aa_count += 1U;
        }
    }
    return aa_count;
}

static bool test_stage3_headless_layouts_and_cyrillic(void) {
    bool passed = false;
    EditorState state = {};
    PixelCanvas canvas = {};
    UiFont fallback_font = {};
    init_default_editor_state(&state);

    if (!build_synthetic_cross_grid_design(&state.design)) {
        goto cleanup;
    }
    state.grid = detect_cross_stitch_grid(&state.design);
    editor_mark_design_changed(&state, true);
    (void)snprintf(state.current_file_path, sizeof(state.current_file_path), "/tmp/Вишиванка_Ґанок_Їжачок.jef");
    state.has_file_path = true;
    set_status_message(&state, "Готово: Вишивка Єднає Її Ґанок!");

    const int32_t widths[3] = {1920, 1280, 960};
    const int32_t heights[3] = {1080, 720, 1080};

    for (size_t res_index = 0U; res_index < 3U; res_index += 1U) {
        const int32_t width = widths[res_index];
        const int32_t height = heights[res_index];
        free_pixel_canvas(&canvas);
        if (!assert_condition(init_pixel_canvas(&canvas, width, height), "init layout test canvas")) {
            goto cleanup;
        }

        for (size_t collapse_step = 0U; collapse_step < 2U; collapse_step += 1U) {
            state.right_panel_collapsed = (collapse_step == 1U);
            const EditorLayout layout = compute_editor_layout(&state, width, height);

            if (!assert_condition(
                    layout.top_bar.height == TOP_BAR_HEIGHT &&
                    layout.left_rail.width == LEFT_RAIL_WIDTH &&
                    layout.bottom_bar.height == BOTTOM_BAR_HEIGHT,
                    "panel heights and widths match compact spec"
                )) {
                goto cleanup;
            }
            if (!assert_condition(
                    layout.viewport.width >= 600 && layout.viewport.height >= 600,
                    "viewport retains generous area across 1920x1080, 1280x720, 960x1080"
                )) {
                goto cleanup;
            }
            if (state.right_panel_collapsed) {
                if (!assert_condition(
                        layout.right_panel.width == 0 && layout.viewport.width == width - LEFT_RAIL_WIDTH,
                        "collapsed right panel gives full remaining width to viewport"
                    )) {
                    goto cleanup;
                }
            } else {
                if (!assert_condition(
                        layout.right_panel.width == RIGHT_PANEL_WIDTH &&
                        layout.prop_button_count >= 12U &&
                        verify_button_group_bounds_and_disjoint(&state.ui_font, layout.prop_buttons, layout.prop_button_count, layout.right_panel, "right_panel"),
                        "right panel prop buttons fit inside panel with zero overlap or text overflow"
                    )) {
                    goto cleanup;
                }
            }
            if (!assert_condition(
                    layout.top_button_count >= 11U &&
                    verify_button_group_bounds_and_disjoint(&state.ui_font, layout.top_buttons, layout.top_button_count, layout.top_bar, "top_bar"),
                    "single-row top bar buttons fit with zero overflow and zero overlap"
                )) {
                goto cleanup;
            }
            if (!assert_condition(
                    layout.rail_button_count == 15U &&
                    verify_button_group_bounds_and_disjoint(&state.ui_font, layout.rail_buttons, layout.rail_button_count, layout.left_rail, "left_rail"),
                    "left tool rail buttons (9 tools + 4 transforms + 2 actions) fit cleanly"
                )) {
                goto cleanup;
            }
            if (!assert_condition(
                    layout.slider_track.width >= 80 &&
                    layout.slider_track.y >= layout.bottom_bar.y &&
                    layout.slider_track.y + layout.slider_track.height <= layout.bottom_bar.y + layout.bottom_bar.height,
                    "bottom simulator slider fits inside bottom bar"
                )) {
                goto cleanup;
            }

            /* Exercise full render including Cut box dimensions badge and Ukrainian Cyrillic status. */
            state.active_tool = TOOL_CUT_OUT;
            state.has_box_selection = true;
            state.is_dragging_box = true;
            state.box_start_x = state.design.minimum_x;
            state.box_start_y = state.design.minimum_y;
            state.box_end_x = state.design.minimum_x + 18 * 6;
            state.box_end_y = state.design.minimum_y + 18 * 4;
            fit_camera_to_design(&state, width, height);
            render_editor_frame(&canvas, &state);
            state.is_dragging_box = false;
            state.has_box_selection = false;
        }
    }

    /* Verify antialiased FreeType Latin + Ukrainian Cyrillic measurement and rendering. */
    free_pixel_canvas(&canvas);
    if (!assert_condition(init_pixel_canvas(&canvas, 480, 64), "init Cyrillic text canvas")) {
        goto cleanup;
    }
    const char *ukrainian_sample = "Вишивка Є Ї Ґ є і ї ґ";
    const int32_t measured_width = measure_ui_text_width(&state.ui_font, ukrainian_sample);
    if (!assert_condition(
            measured_width >= 100 && measured_width <= 420,
            "UTF-8 Cyrillic string measures to reasonable proportional width"
        )) {
        goto cleanup;
    }
    const uint32_t bg = pack_rgb_pixel(20U, 22U, 26U);
    const uint32_t fg = pack_rgb_pixel(255U, 255U, 255U);
    draw_filled_rectangle(&canvas, 0, 0, canvas.width, canvas.height, bg);
    draw_ui_text_vcentered(&canvas, &state.ui_font, 10, 0, canvas.height, ukrainian_sample, fg);
    const size_t lit_pixels = count_non_background_pixels(&canvas, bg);
    const size_t aa_pixels = count_antialiased_pixels(&canvas, bg, fg);
    if (!assert_condition(lit_pixels > 400U, "Ukrainian Cyrillic glyphs render visible pixels")) {
        goto cleanup;
    }
    if (state.ui_font.using_freetype) {
        if (!assert_condition(
                aa_pixels > 200U,
                "FreeType UI font produces smooth antialiased edge pixels"
            )) {
            goto cleanup;
        }
    }

    /* Verify HiDPI 2.0x scaling rebakes native 32px glyphs and keeps layout clean. */
    const int32_t base_cap_height = state.ui_font.cap_height;
    state.right_panel_collapsed = false;
    editor_set_ui_scale(&state, 2.0);
    if (!assert_condition(
            state.ui_font.pixel_size == UI_FONT_BASE_PIXEL_SIZE * 2 &&
            state.ui_font.cap_height > base_cap_height,
            "HiDPI 2x scales native font rasterization and cap height"
        )) {
        goto cleanup;
    }
    const EditorLayout hidpi_layout = compute_editor_layout(&state, 3840, 2160);
    if (!assert_condition(
            hidpi_layout.top_bar.height == TOP_BAR_HEIGHT * 2 &&
            hidpi_layout.left_rail.width == LEFT_RAIL_WIDTH * 2 &&
            hidpi_layout.right_panel.width == RIGHT_PANEL_WIDTH * 2 &&
            hidpi_layout.bottom_bar.height == BOTTOM_BAR_HEIGHT * 2 &&
            verify_button_group_bounds_and_disjoint(&state.ui_font, hidpi_layout.top_buttons, hidpi_layout.top_button_count, hidpi_layout.top_bar, "hidpi_top_bar") &&
            verify_button_group_bounds_and_disjoint(&state.ui_font, hidpi_layout.rail_buttons, hidpi_layout.rail_button_count, hidpi_layout.left_rail, "hidpi_left_rail") &&
            verify_button_group_bounds_and_disjoint(&state.ui_font, hidpi_layout.prop_buttons, hidpi_layout.prop_button_count, hidpi_layout.right_panel, "hidpi_right_panel"),
            "HiDPI 2x layout scales panels and fits all labels with zero overflow"
        )) {
        goto cleanup;
    }

    /* Verify built-in 8x8 bitmap fallback when no system font path is available. */
    const bool loaded_missing =
        init_ui_font_with_path(&fallback_font, "/nonexistent/embroidery_missing_font.ttf", UI_FONT_BASE_PIXEL_SIZE);
    if (!assert_condition(
            !loaded_missing && !fallback_font.using_freetype && fallback_font.alpha_pixels == nullptr,
            "missing font path cleanly activates built-in 8x8 fallback without errors"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            measure_ui_text_width(&fallback_font, ukrainian_sample) == 21 * 14,
            "fallback 8x8 font measures UTF-8 Ukrainian text by codepoint count"
        )) {
        goto cleanup;
    }
    draw_filled_rectangle(&canvas, 0, 0, canvas.width, canvas.height, bg);
    draw_ui_text(&canvas, &fallback_font, 10, 16, ukrainian_sample, fg);
    const size_t fallback_pixels = count_non_background_pixels(&canvas, bg);
    if (!assert_condition(fallback_pixels > 500U, "fallback 8x8 font renders visible Ukrainian glyphs")) {
        goto cleanup;
    }

    printf(
        "[PASS] Stage 3 layouts (1920x1080, 1280x720, 960x1080, HiDPI 2x) + UI font (ft=%d, lit=%zu px, aa=%zu px, fallback=%zu px)\n",
        (int)state.ui_font.using_freetype,
        lit_pixels,
        aa_pixels,
        fallback_pixels
    );
    passed = true;

cleanup:
    free_ui_font(&fallback_font);
    free_pixel_canvas(&canvas);
    free_editor_state(&state);
    return passed;
}

static bool is_valid_sdl_dialog_filter_char(char character) {
    const bool is_lower = (character >= 'a' && character <= 'z');
    const bool is_upper = (character >= 'A' && character <= 'Z');
    const bool is_digit = (character >= '0' && character <= '9');
    const bool is_punct = (character == '_' || character == '.' || character == '-');
    return is_lower || is_upper || is_digit || is_punct;
}

/* Matches SDL3 SDL_DialogFileFilter validation: single "*" or ";"-delimited [a-zA-Z0-9_.-]+ tokens. */
static bool is_valid_sdl_dialog_filter_pattern(const char *pattern) {
    if (pattern == nullptr || pattern[0] == '\0') {
        return false;
    }
    if (strcmp(pattern, "*") == 0) {
        return true;
    }

    size_t token_length = 0U;
    for (size_t char_index = 0U; pattern[char_index] != '\0'; char_index += 1U) {
        const char character = pattern[char_index];
        if (character == ';') {
            if (token_length == 0U) {
                return false;
            }
            token_length = 0U;
            continue;
        }
        if (!is_valid_sdl_dialog_filter_char(character)) {
            return false;
        }
        token_length += 1U;
    }
    return token_length > 0U;
}

static bool test_sdl_dialog_file_filters(void) {
    for (size_t filter_index = 0U; filter_index < OPEN_DIALOG_FILTER_COUNT; filter_index += 1U) {
        const DialogFilterSpec spec = open_dialog_filters[filter_index];
        if (!assert_condition(
                spec.name != nullptr && spec.name[0] != '\0' &&
                is_valid_sdl_dialog_filter_pattern(spec.pattern),
                "open dialog filter obeys SDL3 SDL_DialogFileFilter pattern rules"
            )) {
            return false;
        }
    }
    for (size_t filter_index = 0U; filter_index < SAVE_DIALOG_FILTER_COUNT; filter_index += 1U) {
        const DialogFilterSpec spec = save_dialog_filters[filter_index];
        if (!assert_condition(
                spec.name != nullptr && spec.name[0] != '\0' &&
                is_valid_sdl_dialog_filter_pattern(spec.pattern),
                "save dialog filter obeys SDL3 SDL_DialogFileFilter pattern rules"
            )) {
            return false;
        }
    }

    if (!assert_condition(
            strcmp(open_dialog_filters[0].name, "Embroidery files") == 0 &&
            strcmp(open_dialog_filters[0].pattern, "jef;pes;pec;dst") == 0 &&
            strcmp(open_dialog_filters[1].name, "All files") == 0 &&
            strcmp(open_dialog_filters[1].pattern, "*") == 0,
            "open dialog filters match expected Embroidery files + All files specs"
        )) {
        return false;
    }
    if (!assert_condition(
            SAVE_DIALOG_FILTER_COUNT == 3U &&
            strcmp(save_dialog_filters[0].name, "Janome JEF") == 0 &&
            strcmp(save_dialog_filters[0].pattern, "jef") == 0 &&
            strcmp(save_dialog_filters[1].name, "Brother PES") == 0 &&
            strcmp(save_dialog_filters[1].pattern, "pes") == 0 &&
            strcmp(save_dialog_filters[2].name, "All files") == 0 &&
            strcmp(save_dialog_filters[2].pattern, "*") == 0,
            "save dialog filters match expected Janome JEF + Brother PES + All files specs"
        )) {
        return false;
    }

    static const char *const invalid_patterns[9] = {
        nullptr,
        "",
        "jef;jef+;pes;pec;dst",
        ";jef",
        "jef;",
        "jef;;pes",
        "*.jef",
        "*;jef",
        "jef pes"
    };
    for (size_t case_index = 0U; case_index < 9U; case_index += 1U) {
        if (!assert_condition(
                !is_valid_sdl_dialog_filter_pattern(invalid_patterns[case_index]),
                "SDL3 dialog filter validator rejects invalid pattern"
            )) {
            return false;
        }
    }

    printf("[PASS] SDL3 dialog file filter pattern validation\n");
    return true;
}

static size_t count_set_bits_in_bytes(const uint8_t *bytes, size_t byte_count) {
    size_t set_bits = 0U;
    for (size_t byte_index = 0U; byte_index < byte_count; byte_index += 1U) {
        uint8_t value = bytes[byte_index];
        while (value != 0U) {
            set_bits += (size_t)(value & 1U);
            value >>= 1U;
        }
    }
    return set_bits;
}

static bool test_pes_export_and_save_helpers(void) {
    bool passed = false;
    StitchDesign source = {};
    StitchDesign reloaded = {};
    uint8_t *raw_pes = nullptr;
    size_t raw_pes_size = 0U;
    const char *pes_path = "/tmp/embroidery_test_roundtrip.pes";

    init_stitch_design(&source);
    size_t red_block = 0U;
    size_t blue_block = 0U;
    size_t green_block = 0U;
    if (!design_append_block(&source, janome_palette[10], 10U, true, &red_block) ||
        !design_append_block(&source, janome_palette[12], 12U, true, &blue_block) ||
        !design_append_block(&source, janome_palette[6], 6U, true, &green_block)) {
        goto cleanup;
    }

    /* Block 0 (red): two disconnected chains with short & long (>63) stitches to test jump/trim + 2-byte stitch. */
    const size_t chain0_offset = source.point_count;
    if (!design_append_point(&source, -120, -80) ||
        !design_append_point(&source, -100, -60) ||
        !design_append_point(&source, -20, -60) ||
        !design_append_point(&source, -20, -40) ||
        !design_append_chain(&source, chain0_offset, 4U, red_block, false, true)) {
        goto cleanup;
    }
    const size_t chain1_offset = source.point_count;
    if (!design_append_point(&source, 60, -80) ||
        !design_append_point(&source, 80, -60) ||
        !design_append_point(&source, 100, -80) ||
        !design_append_chain(&source, chain1_offset, 3U, red_block, true, false)) {
        goto cleanup;
    }

    /* Block 1 (blue): cross motif. */
    const size_t chain2_offset = source.point_count;
    if (!design_append_point(&source, -40, 20) ||
        !design_append_point(&source, -20, 40) ||
        !design_append_point(&source, -40, 40) ||
        !design_append_point(&source, -20, 20) ||
        !design_append_chain(&source, chain2_offset, 4U, blue_block, false, false)) {
        goto cleanup;
    }

    /* Block 2 (green): exercises alternating 0xFE 0xB0 0x02 / 0x01 color change bytes. */
    const size_t chain3_offset = source.point_count;
    if (!design_append_point(&source, 80, 60) ||
        !design_append_point(&source, 120, 100) ||
        !design_append_point(&source, 120, 60) ||
        !design_append_chain(&source, chain3_offset, 3U, green_block, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&source);

    const DesignStats source_stats = compute_design_stats(&source);
    const int32_t source_width = source.maximum_x - source.minimum_x;
    const int32_t source_height = source.maximum_y - source.minimum_y;

    if (!assert_condition(write_pes_file(&source, pes_path), "write_pes_file succeeds atomically")) {
        goto cleanup;
    }
    if (!assert_condition(read_binary_file(pes_path, &raw_pes, &raw_pes_size), "read exported PES binary")) {
        goto cleanup;
    }
    if (!assert_condition(
            raw_pes_size > 600U && memcmp(raw_pes, "#PES0001", 8U) == 0,
            "exported PES starts with #PES0001 header"
        )) {
        goto cleanup;
    }

    const uint32_t pec_offset = read_uint32_little_endian(raw_pes, 8U);
    if (!assert_condition(
            pec_offset > 22U && (size_t)pec_offset + PEC_HEADER_SIZE < raw_pes_size,
            "PES pec_offset points cleanly to PEC section after CEmbOne/CSewSeg"
        )) {
        goto cleanup;
    }
    const uint8_t *pec = raw_pes + pec_offset;
    if (!assert_condition(
            memcmp(pec, "LA:", 3U) == 0 &&
            pec[19] == 0x0DU &&
            pec[32] == 0xFFU && pec[33] == 0x00U &&
            pec[34] == 0x06U && pec[35] == 0x26U &&
            pec[48] == 2U &&
            pec[517] == 0x31U && pec[518] == 0xFFU && pec[519] == 0xF0U,
            "PEC header markers, 48x38 graphic metadata, and color count match spec"
        )) {
        goto cleanup;
    }

    const uint32_t pec_width = (uint32_t)pec[520] | ((uint32_t)pec[521] << 8U);
    const uint32_t pec_height = (uint32_t)pec[522] | ((uint32_t)pec[523] << 8U);
    if (!assert_condition(
            pec_width == (uint32_t)source_width && pec_height == (uint32_t)source_height,
            "PEC header width/height match design bounding box"
        )) {
        goto cleanup;
    }

    const uint32_t graphics_offset =
        (uint32_t)pec[514] | ((uint32_t)pec[515] << 8U) | ((uint32_t)pec[516] << 16U);
    const size_t graphics_start = (size_t)pec_offset + 512U + (size_t)graphics_offset;
    const size_t expected_graphics_bytes = (1U + 3U) * PEC_GRAPHIC_BYTES;
    if (!assert_condition(
            graphics_start > (size_t)pec_offset + PEC_HEADER_SIZE &&
            graphics_start < raw_pes_size &&
            raw_pes[graphics_start - 1U] == 0xFFU &&
            raw_pes_size - graphics_start == expected_graphics_bytes,
            "PEC graphics_offset aligns with 0xFF end marker and 4x228-byte 48x38 thumbnails"
        )) {
        goto cleanup;
    }
    for (size_t thumb_index = 0U; thumb_index < 4U; thumb_index += 1U) {
        const size_t lit_bits =
            count_set_bits_in_bytes(raw_pes + graphics_start + thumb_index * PEC_GRAPHIC_BYTES, PEC_GRAPHIC_BYTES);
        if (!assert_condition(lit_bits > 0U, "PEC 48x38 composite and per-color previews are rasterized")) {
            goto cleanup;
        }
    }

    /* Round-trip reload via parse_pes_design / load_embroidery_file. */
    if (!assert_condition(load_embroidery_file(pes_path, &reloaded), "reload exported PES via load_embroidery_file")) {
        goto cleanup;
    }
    const DesignStats reloaded_stats = compute_design_stats(&reloaded);
    const int32_t reloaded_width = reloaded.maximum_x - reloaded.minimum_x;
    const int32_t reloaded_height = reloaded.maximum_y - reloaded.minimum_y;
    if (!assert_condition(
            reloaded.has_bounds &&
            reloaded.block_count == 3U &&
            reloaded_stats.color_count == 3U &&
            reloaded_stats.stitch_count == source_stats.stitch_count &&
            reloaded_width == source_width &&
            reloaded_height == source_height,
            "PES round-trip preserves exact bounds, stitch count, and color blocks"
        )) {
        goto cleanup;
    }

    const uint8_t expected_brother[3] = {
        find_nearest_brother_color(janome_palette[10]),
        find_nearest_brother_color(janome_palette[12]),
        find_nearest_brother_color(janome_palette[6])
    };
    for (size_t block_index = 0U; block_index < 3U; block_index += 1U) {
        const RgbColor expected_rgb = brother_palette[expected_brother[block_index]];
        const RgbColor actual_rgb = reloaded.blocks[block_index].display_color;
        if (!assert_condition(
                pec[49U + block_index] == expected_brother[block_index] &&
                actual_rgb.red == expected_rgb.red &&
                actual_rgb.green == expected_rgb.green &&
                actual_rgb.blue == expected_rgb.blue,
                "PES round-trip preserves Brother palette color mapping"
            )) {
            goto cleanup;
        }
    }

    /* Verify Save/SaveAs format resolution and USB machine filename warnings. */
    if (!assert_condition(
            detect_writable_format_from_path("/a/b/design.jef") == FORMAT_JEF &&
            detect_writable_format_from_path("/a/b/design.PES") == FORMAT_PES &&
            detect_writable_format_from_path("/a/b/design.jef+") == FORMAT_UNKNOWN &&
            detect_writable_format_from_path("/a/b/design.pec") == FORMAT_UNKNOWN &&
            detect_writable_format_from_path("/a/b/design.dst") == FORMAT_UNKNOWN,
            "detect_writable_format_from_path allows only .jef/.pes and marks .jef+/.pec/.dst read-only"
        )) {
        goto cleanup;
    }

    char resolved_path[MAX_PATH_BUFFER] = {};
    EmbroideryFormat resolved_format = FORMAT_UNKNOWN;
    if (!assert_condition(
            resolve_save_path_and_format("/tmp/dir.v1/pattern", 1, FORMAT_JEF, resolved_path, sizeof(resolved_path), &resolved_format) &&
            resolved_format == FORMAT_PES &&
            strcmp(resolved_path, "/tmp/dir.v1/pattern.pes") == 0,
            "SaveAs auto-appends .pes for filter index 1 even when parent dir contains dot"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            resolve_save_path_and_format("/tmp/pattern.", 0, FORMAT_PES, resolved_path, sizeof(resolved_path), &resolved_format) &&
            resolved_format == FORMAT_JEF &&
            strcmp(resolved_path, "/tmp/pattern.jef") == 0,
            "SaveAs strips trailing dot and applies selected .jef filter"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            resolve_save_path_and_format("/tmp/pattern.pes", 0, FORMAT_JEF, resolved_path, sizeof(resolved_path), &resolved_format) &&
            resolved_format == FORMAT_PES &&
            strcmp(resolved_path, "/tmp/pattern.pes") == 0,
            "SaveAs respects explicit .pes extension regardless of filter index"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            resolve_save_path_and_format("/tmp/pattern", -1, FORMAT_PES, resolved_path, sizeof(resolved_path), &resolved_format) &&
            resolved_format == FORMAT_PES &&
            strcmp(resolved_path, "/tmp/pattern.pes") == 0,
            "SaveAs falls back to preferred format when portal reports filter_index=-1"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            !filename_has_machine_warning("/tmp/Кирилиця/flower_01.pes") &&
            filename_has_machine_warning("/tmp/flower 01.pes") &&
            filename_has_machine_warning("/tmp/Вишиванка.jef"),
            "filename_has_machine_warning flags Cyrillic or spaces in basename only"
        )) {
        goto cleanup;
    }

    printf("[PASS] PES v1 export round-trip (geometry, 3 colors, 4x 48x38 previews) & Save/SaveAs helpers\n");
    passed = true;

cleanup:
    free(raw_pes);
    free_stitch_design(&reloaded);
    free_stitch_design(&source);
    (void)remove(pes_path);
    return passed;
}

static bool test_selection_drag_grid_snap_and_undo_redo(void) {
    bool passed = false;
    EditorState editor = {};
    PixelCanvas canvas = {};
    PixelCanvas reference_canvas = {};
    StitchDesign shifted = {};
    uint8_t *updated_mask = nullptr;
    size_t updated_mask_length = 0U;
    init_default_editor_state(&editor);

    /* 1. Verify grid-snapped vs free drag offset helper. */
    if (!assert_condition(
            compute_drag_step_offset(20, 18, false) == 18 &&
            compute_drag_step_offset(28, 18, false) == 36 &&
            compute_drag_step_offset(-20, 18, false) == -18 &&
            compute_drag_step_offset(7, 18, false) == 0 &&
            compute_drag_step_offset(13, 18, true) == 13 &&
            compute_drag_step_offset(-7, 18, true) == -7,
            "compute_drag_step_offset snaps symmetrically to cross pitch and allows free 0.1 mm shift"
        )) {
        goto cleanup;
    }

    if (!assert_condition(build_synthetic_cross_grid_design(&editor.design), "build design for drag test")) {
        goto cleanup;
    }
    editor.grid = detect_cross_stitch_grid(&editor.design);
    editor_mark_design_changed(&editor, false);
    history_clear(&editor.history);
    if (!assert_condition(history_push(&editor.history, &editor.design), "push initial drag history state")) {
        goto cleanup;
    }
    editor_ensure_spatial_index(&editor);

    /* 2. Select an area (left half of crosses) and test hit-testing + live drag preview pixel parity. */
    if (!assert_condition(ensure_selection_mask_allocated(&editor), "allocate drag selection mask")) {
        goto cleanup;
    }
    const CutRectangle area_box = {
        editor.design.minimum_x - 2,
        editor.design.minimum_y - 2,
        editor.design.minimum_x + 3 * editor.grid.cross_pitch_units,
        editor.design.maximum_y + 2
    };
    const size_t area_selected = select_segments_in_rectangle_mask(
        &editor.design,
        editor.grid,
        area_box,
        editor.selection_mask,
        editor.selection_mask_length
    );
    recount_selected_segments(&editor);
    if (!assert_condition(
            area_selected > 0U && editor.selected_segment_count == area_selected,
            "rectangle area selection marks crosses in selection_mask"
        )) {
        goto cleanup;
    }

    const int32_t hit_x = editor.design.minimum_x + editor.grid.cross_pitch_units;
    const int32_t hit_y = editor.design.minimum_y + editor.grid.cross_pitch_units;
    const int32_t miss_x = editor.design.maximum_x + 200;
    const int32_t miss_y = editor.design.maximum_y + 200;
    if (!assert_condition(
            point_hits_selected_segment_indexed(
                &editor.design,
                &editor.spatial_index,
                editor.selection_mask,
                editor.selection_mask_length,
                hit_x,
                hit_y,
                editor.grid.cross_pitch_units
            ) &&
            !point_hits_selected_segment_indexed(
                &editor.design,
                &editor.spatial_index,
                editor.selection_mask,
                editor.selection_mask_length,
                miss_x,
                miss_y,
                editor.grid.cross_pitch_units
            ),
            "point_hits_selected_segment_indexed detects hits inside selection and rejects outside"
        )) {
        goto cleanup;
    }

    if (!assert_condition(init_pixel_canvas(&canvas, 640, 480), "init drag preview canvas") ||
        !assert_condition(init_pixel_canvas(&reference_canvas, 640, 480), "init drag reference canvas")) {
        goto cleanup;
    }
    fit_camera_to_design(&editor, canvas.width, canvas.height);
    render_editor_frame(&canvas, &editor);

    if (!assert_condition(editor_begin_selection_drag(&editor, hit_x, hit_y), "begin live selection drag")) {
        goto cleanup;
    }
    render_editor_frame(&canvas, &editor);

    /* Snap drag (+2 pitches in X, -1 pitch in Y). */
    editor_update_selection_drag(&editor, hit_x + 34, hit_y - 16, false, false);
    if (!assert_condition(
            editor.drag_offset_x == 36 && editor.drag_offset_y == -18 && !editor.drag_free_mode,
            "live drag snaps offset to grid pitch (2, -1 crosses)"
        )) {
        goto cleanup;
    }
    render_editor_frame(&canvas, &editor);

    /* Free drag + axis lock checks. */
    editor_update_selection_drag(&editor, hit_x + 23, hit_y - 7, true, false);
    if (!assert_condition(
            editor.drag_offset_x == 23 && editor.drag_offset_y == -7 && editor.drag_free_mode,
            "free drag modifier disables grid snapping"
        )) {
        goto cleanup;
    }
    render_editor_frame(&canvas, &editor);

    editor_update_selection_drag(&editor, hit_x + 35, hit_y + 11, false, true);
    if (!assert_condition(
            editor.drag_offset_x == 36 && editor.drag_offset_y == 0,
            "axis lock constrains drag to dominant axis"
        )) {
        goto cleanup;
    }
    render_editor_frame(&canvas, &editor);

    /* Dirty-rect incremental drag render must match a fresh full render pixel-for-pixel. */
    invalidate_stitch_layer_cache(&editor.stitch_cache);
    render_editor_frame(&reference_canvas, &editor);
    const size_t frame_bytes = (size_t)canvas.width * (size_t)canvas.height * sizeof(uint32_t);
    if (!assert_condition(
            memcmp(canvas.pixels, reference_canvas.pixels, frame_bytes) == 0,
            "incremental dirty-rect live drag frame matches full render pixel-for-pixel"
        )) {
        goto cleanup;
    }

    /* 3. Commit drag via shift_masked_segments + verify exact coordinates + Undo/Redo round-trip. */
    const int32_t original_min_x = editor.design.minimum_x;
    const int32_t original_max_x = editor.design.maximum_x;
    const int32_t original_min_y = editor.design.minimum_y;
    const int32_t original_max_y = editor.design.maximum_y;
    const int32_t commit_dx = 36;
    const int32_t commit_dy = 18;
    editor_cancel_selection_drag(&editor);

    if (!assert_condition(
            shift_masked_segments(
                &editor.design,
                editor.selection_mask,
                editor.selection_mask_length,
                commit_dx,
                commit_dy,
                &shifted,
                &updated_mask,
                &updated_mask_length
            ),
            "commit selection drag with shift_masked_segments"
        )) {
        goto cleanup;
    }
    free_stitch_design(&editor.design);
    editor.design = shifted;
    init_stitch_design(&shifted);
    editor_mark_design_changed(&editor, true);
    if (!assert_condition(history_push(&editor.history, &editor.design), "push post-drag history snapshot")) {
        goto cleanup;
    }
    free(editor.selection_mask);
    editor.selection_mask = updated_mask;
    editor.selection_mask_length = updated_mask_length;
    updated_mask = nullptr;
    recount_selected_segments(&editor);

    if (!assert_condition(
            editor.selected_segment_count > 0U &&
            editor.design.maximum_y == original_max_y + commit_dy &&
            editor.design.minimum_x >= original_min_x,
            "committed drag shifts selected crosses and keeps selection active"
        )) {
        goto cleanup;
    }

    /* Undo must restore exact original bounds; Redo must restore shifted bounds. */
    if (!assert_condition(
            history_undo(&editor.history, &editor.design) &&
            editor.design.minimum_x == original_min_x &&
            editor.design.maximum_x == original_max_x &&
            editor.design.minimum_y == original_min_y &&
            editor.design.maximum_y == original_max_y,
            "Undo after selection drag restores exact original coordinates"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            history_redo(&editor.history, &editor.design) &&
            editor.design.maximum_y == original_max_y + commit_dy,
            "Redo restores exact dragged coordinates"
        )) {
        goto cleanup;
    }

    printf("[PASS] Selection drag (grid snap, free shift, axis lock, pixel-exact overlay, Undo/Redo)\n");
    passed = true;

cleanup:
    free(updated_mask);
    free_stitch_design(&shifted);
    free_pixel_canvas(&reference_canvas);
    free_pixel_canvas(&canvas);
    free_editor_state(&editor);
    return passed;
}

static bool verify_scaled_chain_stitch_safety(const StitchDesign *design, bool allow_lock_ends) {
    constexpr int64_t MIN_SAFE_SQ = (int64_t)MIN_SAFE_STITCH_UNITS * (int64_t)MIN_SAFE_STITCH_UNITS;
    constexpr int64_t MAX_SAFE_SQ = (int64_t)MAX_SAFE_STITCH_UNITS * (int64_t)MAX_SAFE_STITCH_UNITS;

    for (size_t chain_index = 0U; chain_index < design->chain_count; chain_index += 1U) {
        const StitchChain chain = design->chains[chain_index];
        if (chain.point_count < 2U) {
            return false;
        }
        const StitchPoint *pts = &design->points[chain.point_offset];
        size_t body_start = 0U;
        size_t body_end = chain.point_count - 1U;
        if (allow_lock_ends && chain.start_was_cut && chain.point_count >= 5U) {
            body_start = 3U;
        }
        if (allow_lock_ends && chain.end_was_cut && body_end >= body_start + 4U) {
            body_end -= 3U;
        }

        for (size_t idx = 0U; idx + 1U < chain.point_count; idx += 1U) {
            const int64_t delta_x = (int64_t)pts[idx + 1U].position_x - (int64_t)pts[idx].position_x;
            const int64_t delta_y = (int64_t)pts[idx + 1U].position_y - (int64_t)pts[idx].position_y;
            const int64_t dist_sq = delta_x * delta_x + delta_y * delta_y;
            int64_t abs_x = delta_x;
            if (abs_x < 0LL) {
                abs_x = -abs_x;
            }
            int64_t abs_y = delta_y;
            if (abs_y < 0LL) {
                abs_y = -abs_y;
            }
            if (abs_x > (int64_t)MAX_SAFE_STITCH_UNITS ||
                abs_y > (int64_t)MAX_SAFE_STITCH_UNITS ||
                dist_sq > MAX_SAFE_SQ) {
                return false;
            }
            if (idx >= body_start && idx < body_end && dist_sq < MIN_SAFE_SQ) {
                return false;
            }
        }
    }
    return true;
}

static bool test_safe_scaling_and_fit_to_hoop(void) {
    bool passed = false;
    const char *scaled_jef_path = "/tmp/embroidery_studio_test_scaled_fit.jef";
    const char *scaled_pes_path = "/tmp/embroidery_studio_test_scaled_fit.pes";
    StitchDesign big_cross = {};
    StitchDesign fitted_cross = {};
    StitchDesign reloaded_jef = {};
    StitchDesign reloaded_pes = {};
    StitchDesign tricky = {};
    StitchDesign shrunk = {};
    StitchDesign enlarged = {};
    EditorState modal_state = {};
    init_default_editor_state(&modal_state);

    /* 1. Build oversized 120x80 cross-stitch design (216.0 x 144.0 mm, pitch 1.8 mm) exceeding 140x140 hoop. */
    StripPattern pattern = {};
    pattern.width = 12;
    pattern.height = 8;
    pattern.repeat_x = 10;
    pattern.repeat_y = 10;
    pattern.pitch_units = 18;
    pattern.passes = 2;
    pattern.cells[0 * STRIP_MAX_GRID_DIM + 0] = 10U;
    pattern.cells[0 * STRIP_MAX_GRID_DIM + 1] = 10U;
    pattern.cells[1 * STRIP_MAX_GRID_DIM + 0] = 10U;
    pattern.cells[1 * STRIP_MAX_GRID_DIM + 1] = 10U;
    pattern.cells[6 * STRIP_MAX_GRID_DIM + 10] = 12U;
    pattern.cells[6 * STRIP_MAX_GRID_DIM + 11] = 12U;
    pattern.cells[7 * STRIP_MAX_GRID_DIM + 10] = 12U;
    pattern.cells[7 * STRIP_MAX_GRID_DIM + 11] = 12U;
    if (!assert_condition(build_strip_design(&pattern, &big_cross), "build 216x144mm cross-stitch design")) {
        goto cleanup;
    }
    const CrossGridInfo big_grid = detect_cross_stitch_grid(&big_cross);
    int32_t over_x = 0;
    int32_t over_y = 0;
    if (!assert_condition(
            big_grid.detected_from_design &&
            big_grid.cross_pitch_units == 18 &&
            design_exceeds_hoop(&big_cross, HOOP_PRESET_140X140, false) &&
            compute_hoop_overflow_units(&big_cross, HOOP_PRESET_140X140, false, &over_x, &over_y) &&
            over_x > 0 && over_y > 0,
            "oversized 216x144mm design triggers hoop overflow alert for 140x140mm hoop"
        )) {
        goto cleanup;
    }

    /* Fit to 140x140 mm hoop with 5.0 mm margin per side (inner safe box: 130x130 mm = +/-650 units). */
    ScaleDesignReport fit_report = {};
    if (!assert_condition(
            fit_design_to_hoop(&big_cross, big_grid, 1400, 1400, HOOP_SAFE_MARGIN_UNITS, &fitted_cross, &fit_report),
            "fit_design_to_hoop succeeds on oversized cross-stitch design"
        )) {
        goto cleanup;
    }
    const int32_t half_inner = (1400 - HOOP_SAFE_MARGIN_UNITS * 2) / 2;
    const CrossGridInfo fitted_grid = detect_cross_stitch_grid(&fitted_cross);
    if (!assert_condition(
            !design_exceeds_hoop(&fitted_cross, HOOP_PRESET_140X140, false) &&
            fitted_cross.minimum_x >= -half_inner &&
            fitted_cross.maximum_x <= half_inner &&
            fitted_cross.minimum_y >= -half_inner &&
            fitted_cross.maximum_y <= half_inner,
            "fitted design stays strictly inside 140x140mm hoop with 5mm safe margin"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            fit_report.cross_grid_quantized &&
            fit_report.target_cross_pitch_units == 10 &&
            fitted_grid.detected_from_design &&
            fitted_grid.cross_pitch_units == 10 &&
            fit_report.preserved_lock_ends >= 2U,
            "Fit to Hoop quantizes cross pitch cleanly to 1.0mm and preserves chain lock stitches"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            verify_scaled_chain_stitch_safety(&fitted_cross, true),
            "fitted cross-stitch design has zero interior micro-stitches and zero stitches > 12mm"
        )) {
        goto cleanup;
    }

    /* Verify every cross diagonal in fitted_cross is exact square (zero diagonal skew). */
    size_t verified_square_diagonals = 0U;
    for (size_t chain_index = 0U; chain_index < fitted_cross.chain_count; chain_index += 1U) {
        const StitchChain chain = fitted_cross.chains[chain_index];
        const StitchPoint *pts = &fitted_cross.points[chain.point_offset];
        for (size_t idx = 0U; idx + 1U < chain.point_count; idx += 1U) {
            int32_t abs_x = pts[idx + 1U].position_x - pts[idx].position_x;
            if (abs_x < 0) {
                abs_x = -abs_x;
            }
            int32_t abs_y = pts[idx + 1U].position_y - pts[idx].position_y;
            if (abs_y < 0) {
                abs_y = -abs_y;
            }
            if (abs_x >= 8 && abs_y >= 8) {
                if (!assert_condition(
                        abs_x == 10 && abs_y == 10,
                        "every scaled cross diagonal remains exact 10x10 square without skew"
                    )) {
                    goto cleanup;
                }
                verified_square_diagonals += 1U;
            } else if (abs_x >= 8 || abs_y >= 8) {
                if (!assert_condition(
                        (abs_x == 10 && abs_y == 0) || (abs_x == 0 && abs_y == 10),
                        "every scaled cross edge connector stays exact 10-unit grid side"
                    )) {
                    goto cleanup;
                }
            }
        }
    }
    if (!assert_condition(verified_square_diagonals >= 100U, "verified all fitted cross diagonals")) {
        goto cleanup;
    }

    /* Verify fitted design exports cleanly to BOTH .jef and .pes and reloads inside hoop. */
    if (!assert_condition(
            write_jef_file(&fitted_cross, scaled_jef_path) &&
            load_embroidery_file(scaled_jef_path, &reloaded_jef) &&
            !design_exceeds_hoop(&reloaded_jef, HOOP_PRESET_140X140, false) &&
            compute_design_stats(&reloaded_jef).color_count == 2U,
            "scaled design exports to valid .jef inside 140x140mm hoop"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            write_pes_file(&fitted_cross, scaled_pes_path) &&
            load_embroidery_file(scaled_pes_path, &reloaded_pes) &&
            !design_exceeds_hoop(&reloaded_pes, HOOP_PRESET_140X140, false) &&
            compute_design_stats(&reloaded_pes).color_count == 2U,
            "scaled design exports to valid .pes inside 140x140mm hoop"
        )) {
        goto cleanup;
    }

    /* 2. Micro-stitch filtering + lock preservation (downscale) + >12mm long-stitch subdivision (upscale). */
    size_t blk = 0U;
    if (!design_append_block(&tricky, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const StitchPoint body_points[7] = {
        {0, 0},
        {40, 0},
        {44, 1},   /* becomes 2.0mm / 0.2mm jitter when scaled 50% -> must filter */
        {46, 0},   /* micro-stitch -> must filter */
        {140, 0},  /* 9.4mm segment -> becomes 14.1mm when scaled 150% -> must subdivide */
        {240, 0},  /* 10.0mm segment -> becomes 15.0mm when scaled 150% -> must subdivide */
        {240, 60}
    };
    if (!assert_condition(
            append_locked_subchain(&tricky, body_points, 0U, 7U, blk, true, true),
            "build locked chain with micro-stitches and long segments"
        )) {
        goto cleanup;
    }
    recompute_design_bounds(&tricky);
    const CrossGridInfo non_cross_grid = detect_cross_stitch_grid(&tricky);

    ScaleDesignReport shrink_report = {};
    if (!assert_condition(
            scale_stitch_design(&tricky, non_cross_grid, 0.50, false, false, &shrunk, &shrink_report) &&
            shrink_report.filtered_micro_stitches >= 2U &&
            shrink_report.preserved_lock_ends == 2U &&
            shrunk.chain_count == 1U &&
            shrunk.chains[0].start_was_cut &&
            shrunk.chains[0].end_was_cut &&
            verify_scaled_chain_stitch_safety(&shrunk, true),
            "downscale filters interior micro-stitches (<0.5mm) while preserving crisp 0.4mm start/end locks"
        )) {
        goto cleanup;
    }

    ScaleDesignReport grow_report = {};
    if (!assert_condition(
            scale_stitch_design(&tricky, non_cross_grid, 1.50, false, false, &enlarged, &grow_report) &&
            grow_report.subdivided_long_stitches >= 2U &&
            grow_report.preserved_lock_ends == 2U &&
            verify_scaled_chain_stitch_safety(&enlarged, true),
            "upscale subdivides stitches > 12.0mm into safe steps and preserves start/end locks"
        )) {
        goto cleanup;
    }

    /* 3. Verify Scale modal proportional Width/Height sync and layout bounds at all resolutions. */
    if (!clone_stitch_design(&big_cross, &modal_state.design)) {
        goto cleanup;
    }
    modal_state.grid = big_grid;
    modal_state.hoop_preset_index = HOOP_PRESET_140X140;
    scale_modal_open_for_design(&modal_state);
    scale_modal_set_width_mm(&modal_state, 108.0);
    if (!assert_condition(
            fabs(modal_state.scale_modal_percent - 50.0) < 0.5,
            "Scale modal width-mm input updates percentage proportionally"
        )) {
        goto cleanup;
    }
    scale_modal_set_height_mm(&modal_state, 108.0);
    if (!assert_condition(
            fabs(modal_state.scale_modal_percent - 75.0) < 0.5,
            "Scale modal height-mm input updates percentage proportionally"
        )) {
        goto cleanup;
    }

    const int32_t modal_widths[3] = {1920, 1280, 960};
    const int32_t modal_heights[3] = {1080, 720, 1080};
    for (size_t idx = 0U; idx < 3U; idx += 1U) {
        const ScaleModalLayout sm_layout =
            compute_scale_modal_layout(&modal_state, modal_widths[idx], modal_heights[idx]);
        const UiRect modal_box = {
            sm_layout.modal_left,
            sm_layout.modal_top,
            sm_layout.modal_width,
            sm_layout.modal_height
        };
        if (!assert_condition(
                sm_layout.button_count == 25U &&
                verify_button_group_bounds_and_disjoint(
                    &modal_state.ui_font,
                    sm_layout.buttons,
                    sm_layout.button_count,
                    modal_box,
                    "scale_modal"
                ),
                "Scale modal buttons fit with zero overlap and zero label overflow"
            )) {
            goto cleanup;
        }
    }

    printf("[PASS] Safe scaling & Fit to Hoop (140x140mm margin, square crosses, micro/long checks, JEF+PES export)\n");
    passed = true;

cleanup:
    free_editor_state(&modal_state);
    free_stitch_design(&enlarged);
    free_stitch_design(&shrunk);
    free_stitch_design(&tricky);
    free_stitch_design(&reloaded_pes);
    free_stitch_design(&reloaded_jef);
    free_stitch_design(&fitted_cross);
    free_stitch_design(&big_cross);
    (void)remove(scaled_jef_path);
    (void)remove(scaled_pes_path);
    return passed;
}

static bool count_jef_interior_jumps(const uint8_t *raw_jef, size_t size, size_t *interior_jumps_out) {
    if (raw_jef == nullptr || size < JEF_HEADER_SIZE) {
        return false;
    }
    const uint32_t stitch_offset = read_uint32_little_endian(raw_jef, 0U);
    if ((size_t)stitch_offset >= size) {
        return false;
    }

    size_t interior_jumps = 0U;
    bool seen_real_stitch = false;
    size_t pos = (size_t)stitch_offset;
    while (pos + 1U < size) {
        const uint8_t first = raw_jef[pos];
        const uint8_t second = raw_jef[pos + 1U];
        pos += 2U;
        if (first == 0x80U) {
            if (second == 0x10U) {
                break;
            }
            if (second == 0x01U) {
                continue;
            }
            if (second == 0x02U || second == 0x04U) {
                if (pos + 1U >= size) {
                    return false;
                }
                pos += 2U;
                if (seen_real_stitch) {
                    interior_jumps += 1U;
                }
                continue;
            }
            continue;
        }
        if (first != 0x00U || second != 0x00U) {
            seen_real_stitch = true;
        }
    }
    *interior_jumps_out = interior_jumps;
    return true;
}

static bool count_pec_trims(const uint8_t *raw_pes, size_t size, size_t *trim_count_out) {
    if (raw_pes == nullptr || size < 16U || memcmp(raw_pes, "#PES0001", 8U) != 0) {
        return false;
    }
    const uint32_t pec_offset = read_uint32_little_endian(raw_pes, 8U);
    if ((size_t)pec_offset + PEC_HEADER_SIZE >= size) {
        return false;
    }

    size_t trim_count = 0U;
    size_t pos = (size_t)pec_offset + PEC_HEADER_SIZE;
    while (pos < size) {
        const uint8_t byte0 = raw_pes[pos];
        if (byte0 == 0xFFU) {
            break;
        }
        if (byte0 == 0xFEU && pos + 2U < size && raw_pes[pos + 1U] == 0xB0U) {
            pos += 3U;
            continue;
        }
        const bool x_long = (byte0 & 0x80U) != 0U;
        if (x_long) {
            if ((byte0 & 0xE0U) == 0xA0U) {
                trim_count += 1U;
            }
            if (pos + 1U >= size) {
                return false;
            }
            pos += 2U;
        } else {
            pos += 1U;
        }
        if (pos >= size) {
            return false;
        }
        const uint8_t y_byte = raw_pes[pos];
        if ((y_byte & 0x80U) != 0U) {
            if (pos + 1U >= size) {
                return false;
            }
            pos += 2U;
        } else {
            pos += 1U;
        }
    }
    *trim_count_out = trim_count;
    return true;
}

static bool test_draw_x_profile_pick_and_continuous_chaining(void) {
    bool passed = false;
    const char *jef_path = "/tmp/embroidery_test_draw_x_cont.jef";
    const char *pes_path = "/tmp/embroidery_test_draw_x_cont.pes";
    StitchDesign jitter_design = {};
    StitchDesign layered_design = {};
    StitchDesign center_design = {};
    StitchDesign half_diag_design = {};
    StitchDesign pick_design = {};
    StitchDesign drawn = {};
    StitchDesign bridge_design = {};
    StitchDesign reloaded_jef = {};
    StitchDesign reloaded_pes = {};
    DesignSpatialIndex spatial = {};
    ScratchArena scratch = {};
    uint8_t *raw_jef = nullptr;
    size_t raw_jef_size = 0U;
    uint8_t *raw_pes = nullptr;
    size_t raw_pes_size = 0U;

    spatial_index_init(&spatial);
    scratch_arena_init(&scratch);

    /* 1. Auto-detect 4x Top:/ Edge with +/-1 unit (+/-0.1 mm) coordinate jitter. */
    size_t blk = 0U;
    if (!design_append_block(&jitter_design, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const CrossGridInfo jitter_profile = {
        .cross_pitch_units = 20,
        .grid_origin_x = 7,
        .grid_origin_y = 5,
        .cross_passes = 4,
        .top_diagonal = CROSS_TOP_SLASH,
        .cross_style = CROSS_STYLE_EDGE
    };
    for (int32_t col = 0; col < 5; col += 1) {
        if (!draw_single_cross_into_design(&jitter_design, jitter_profile, col, 0, blk)) {
            goto cleanup;
        }
    }
    /* Inject +/-1 unit jitter on alternating vertices to emulate real machine digitized files. */
    for (size_t point_idx = 4U; point_idx + 4U < jitter_design.point_count; point_idx += 2U) {
        if ((point_idx % 4U) == 0U) {
            jitter_design.points[point_idx].position_x += 1;
        } else {
            jitter_design.points[point_idx].position_y -= 1;
        }
    }
    recompute_design_bounds(&jitter_design);
    const CrossGridInfo detected_jitter = detect_cross_stitch_grid(&jitter_design);
    if (!assert_condition(
            detected_jitter.detected_from_design &&
            detected_jitter.cross_pitch_units == 20 &&
            detected_jitter.cross_passes == 4 &&
            detected_jitter.top_diagonal == CROSS_TOP_SLASH &&
            detected_jitter.cross_style == CROSS_STYLE_EDGE,
            "auto-detect recovers 4x, Top:/, and Edge style despite +/-0.1mm coordinate jitter"
        )) {
        goto cleanup;
    }

    /* 2. Auto-detect 8x Top:\ Layered (thick vyshyvanka bowtie crosses). */
    if (!design_append_block(&layered_design, janome_palette[12], 12U, true, &blk)) {
        goto cleanup;
    }
    const CrossGridInfo layered_profile = {
        .cross_pitch_units = 16,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 8,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_LAYERED
    };
    for (int32_t col = 0; col < 4; col += 1) {
        if (!draw_single_cross_into_design(&layered_design, layered_profile, col, 0, blk)) {
            goto cleanup;
        }
    }
    const CrossGridInfo detected_layered = detect_cross_stitch_grid(&layered_design);
    if (!assert_condition(
            detected_layered.detected_from_design &&
            detected_layered.cross_pitch_units == 16 &&
            detected_layered.cross_passes == 8 &&
            detected_layered.top_diagonal == CROSS_TOP_BACKSLASH &&
            detected_layered.cross_style == CROSS_STYLE_LAYERED,
            "auto-detect recovers 8x passes, Top:\\, and Layered style"
        )) {
        goto cleanup;
    }

    /* 3. Auto-detect 3x Top:/ Center style. */
    if (!design_append_block(&center_design, janome_palette[6], 6U, true, &blk)) {
        goto cleanup;
    }
    const CrossGridInfo center_profile = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 3,
        .top_diagonal = CROSS_TOP_SLASH,
        .cross_style = CROSS_STYLE_CENTER
    };
    for (int32_t col = 0; col < 4; col += 1) {
        if (!draw_single_cross_into_design(&center_design, center_profile, col, 0, blk)) {
            goto cleanup;
        }
    }
    const CrossGridInfo detected_center = detect_cross_stitch_grid(&center_design);
    if (!assert_condition(
            detected_center.detected_from_design &&
            detected_center.cross_pitch_units == 18 &&
            detected_center.cross_passes == 3 &&
            detected_center.top_diagonal == CROSS_TOP_SLASH &&
            detected_center.cross_style == CROSS_STYLE_CENTER,
            "auto-detect recovers 3x passes, Top:/, and Center style"
        )) {
        goto cleanup;
    }

    /* 4. Auto-detect paired half-diagonals (split through center on every leg, 2x Top:\). */
    if (!design_append_block(&half_diag_design, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const size_t hd_offset = half_diag_design.point_count;
    for (int32_t col = 0; col < 4; col += 1) {
        const int32_t x0 = col * 22;
        const int32_t x1 = x0 + 22;
        const int32_t cx = x0 + 11;
        const int32_t y0 = 0;
        const int32_t y1 = 22;
        const int32_t cy = 11;
        if (!design_append_point(&half_diag_design, x0, y1) ||
            !design_append_point(&half_diag_design, cx, cy) ||
            !design_append_point(&half_diag_design, x1, y0) ||
            !design_append_point(&half_diag_design, cx, cy) ||
            !design_append_point(&half_diag_design, x0, y1) ||
            !design_append_point(&half_diag_design, x1, y1) ||
            !design_append_point(&half_diag_design, cx, cy) ||
            !design_append_point(&half_diag_design, x0, y0) ||
            !design_append_point(&half_diag_design, cx, cy) ||
            !design_append_point(&half_diag_design, x1, y1)) {
            goto cleanup;
        }
    }
    if (!design_append_chain(&half_diag_design, hd_offset, half_diag_design.point_count - hd_offset, blk, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&half_diag_design);
    const CrossGridInfo detected_hd = detect_cross_stitch_grid(&half_diag_design);
    if (!assert_condition(
            detected_hd.detected_from_design &&
            detected_hd.cross_pitch_units == 22 &&
            detected_hd.cross_passes == 2 &&
            detected_hd.top_diagonal == CROSS_TOP_BACKSLASH,
            "auto-detect recovers pitch, passes, and top diagonal on paired half-diagonal crosses"
        )) {
        goto cleanup;
    }

    /* 5. Pick tool copies complete cross profile (color + pitch + origin + passes + top + style). */
    size_t red_block = 0U;
    size_t blue_block = 0U;
    if (!design_append_block(&pick_design, janome_palette[10], 10U, true, &red_block) ||
        !design_append_block(&pick_design, janome_palette[12], 12U, true, &blue_block)) {
        goto cleanup;
    }
    const CrossGridInfo red_profile = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 4,
        .top_diagonal = CROSS_TOP_SLASH,
        .cross_style = CROSS_STYLE_CENTER
    };
    const CrossGridInfo blue_profile = {
        .cross_pitch_units = 24,
        .grid_origin_x = 4,
        .grid_origin_y = 6,
        .cross_passes = 6,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_LAYERED
    };
    for (int32_t col = 0; col < 3; col += 1) {
        if (!draw_single_cross_into_design(&pick_design, red_profile, col, 0, red_block) ||
            !draw_single_cross_into_design(&pick_design, blue_profile, 10 + col, 5, blue_block)) {
            goto cleanup;
        }
    }
    if (!spatial_index_build(&spatial, &pick_design, 18, &scratch)) {
        goto cleanup;
    }

    CrossGridInfo picked = {};
    size_t picked_block = SIZE_MAX;
    bool matched_cross = false;
    if (!assert_condition(
            detect_cross_profile_at_point(&pick_design, &spatial, 27, 9, red_profile, &picked, &picked_block, &matched_cross) &&
            matched_cross &&
            picked_block == red_block &&
            picked.cross_pitch_units == 18 &&
            picked.cross_passes == 4 &&
            picked.top_diagonal == CROSS_TOP_SLASH &&
            picked.cross_style == CROSS_STYLE_CENTER,
            "Pick copies red cross profile (1.8mm 4x Top:/ Center)"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            detect_cross_profile_at_point(&pick_design, &spatial, 4 + 11 * 24 + 12, 6 + 5 * 24 + 12, red_profile, &picked, &picked_block, &matched_cross) &&
            matched_cross &&
            picked_block == blue_block &&
            picked.cross_pitch_units == 24 &&
            picked.grid_origin_x == 4 &&
            picked.grid_origin_y == 6 &&
            picked.cross_passes == 6 &&
            picked.top_diagonal == CROSS_TOP_BACKSLASH &&
            picked.cross_style == CROSS_STYLE_LAYERED,
            "Pick copies blue cross profile (2.4mm origin=(4,6) 6x Top:\\ Layered)"
        )) {
        goto cleanup;
    }

    /* 6. Continuous Draw X routing: stroke + turn + diagonal + duplicate guard + prepend + T-splice. */
    if (!design_append_block(&drawn, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const CrossGridInfo draw_profile = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 4,
        .top_diagonal = CROSS_TOP_SLASH,
        .cross_style = CROSS_STYLE_EDGE
    };
    static const int32_t stroke_cols[8] = {0, 1, 2, 3, 4, 4, 3, 2};
    static const int32_t stroke_rows[8] = {0, 0, 0, 0, 0, 1, 2, 2};
    for (size_t step = 0U; step < 8U; step += 1U) {
        if (!assert_condition(
                draw_single_cross_into_design(&drawn, draw_profile, stroke_cols[step], stroke_rows[step], blk),
                "draw consecutive adjacent cross into continuous chain"
            )) {
            goto cleanup;
        }
    }
    const DesignStats stroke_stats = compute_design_stats(&drawn);
    if (!assert_condition(
            drawn.chain_count == 1U &&
            stroke_stats.jump_count == 0U &&
            stroke_stats.lock_count == 2U &&
            verify_scaled_chain_stitch_safety(&drawn, true),
            "8 adjacent crosses (row, turn, diagonal, reverse) form 1 chain with 0 jumps, 2 locks, 0 micro-stitches"
        )) {
        goto cleanup;
    }

    /* Duplicate cell guard must reject stacking onto an already-filled cell. */
    const size_t points_before_dup = drawn.point_count;
    if (!assert_condition(
            !draw_single_cross_into_design(&drawn, draw_profile, 2, 0, blk) &&
            drawn.point_count == points_before_dup &&
            drawn.chain_count == 1U,
            "duplicate cross in occupied same-color cell is skipped"
        )) {
        goto cleanup;
    }

    /* Head prepend (-1, 0) and T-junction middle splice (2, 1) must both keep chain_count == 1. */
    if (!assert_condition(
            draw_single_cross_into_design(&drawn, draw_profile, -1, 0, blk) &&
            drawn.chain_count == 1U &&
            compute_design_stats(&drawn).lock_count == 2U &&
            verify_scaled_chain_stitch_safety(&drawn, true),
            "head prepend keeps single continuous chain with 2 outer locks and zero micro-stitches"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            draw_single_cross_into_design(&drawn, draw_profile, 2, 1, blk) &&
            drawn.chain_count == 1U &&
            compute_design_stats(&drawn).lock_count == 2U &&
            verify_scaled_chain_stitch_safety(&drawn, true),
            "T-junction middle splice keeps single continuous chain with 2 outer locks and zero micro-stitches"
        )) {
        goto cleanup;
    }

    /* Gap bridging: (0,0) and (2,0) start as 2 chains; clicking (1,0) merges them into 1 chain. */
    if (!design_append_block(&bridge_design, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    if (!assert_condition(
            draw_single_cross_into_design(&bridge_design, draw_profile, 0, 0, blk) &&
            draw_single_cross_into_design(&bridge_design, draw_profile, 2, 0, blk) &&
            bridge_design.chain_count == 2U &&
            compute_design_stats(&bridge_design).lock_count == 4U,
            "two separated crosses create 2 locked chains"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            draw_single_cross_into_design(&bridge_design, draw_profile, 1, 0, blk) &&
            bridge_design.chain_count == 1U &&
            compute_design_stats(&bridge_design).jump_count == 0U &&
            compute_design_stats(&bridge_design).lock_count == 2U &&
            verify_scaled_chain_stitch_safety(&bridge_design, true),
            "drawing middle cross bridges two chains into 1 continuous chain with 2 locks and 0 jumps"
        )) {
        goto cleanup;
    }

    /* 7. Export continuous drawn group to .jef and .pes: verify zero interior jumps/trims + profile round-trip. */
    if (!assert_condition(
            write_jef_file(&drawn, jef_path) &&
            read_binary_file(jef_path, &raw_jef, &raw_jef_size) &&
            write_pes_file(&drawn, pes_path) &&
            read_binary_file(pes_path, &raw_pes, &raw_pes_size),
            "export continuous Draw X group to both .jef and .pes"
        )) {
        goto cleanup;
    }
    size_t jef_interior_jumps = 999U;
    size_t pes_trims = 999U;
    if (!assert_condition(
            count_jef_interior_jumps(raw_jef, raw_jef_size, &jef_interior_jumps) &&
            jef_interior_jumps == 0U,
            "exported .jef has ZERO interior jump commands between adjacent drawn crosses"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            count_pec_trims(raw_pes, raw_pes_size, &pes_trims) &&
            pes_trims == 0U,
            "exported .pes has ZERO PEC trim commands between adjacent drawn crosses"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            load_embroidery_file(jef_path, &reloaded_jef) &&
            reloaded_jef.chain_count == 1U &&
            compute_design_stats(&reloaded_jef).jump_count == 0U,
            "reloaded .jef preserves single continuous chain with zero jumps"
        )) {
        goto cleanup;
    }
    const CrossGridInfo jef_grid = detect_cross_stitch_grid(&reloaded_jef);
    if (!assert_condition(
            jef_grid.detected_from_design &&
            jef_grid.cross_pitch_units == 18 &&
            jef_grid.cross_passes == 4 &&
            jef_grid.top_diagonal == CROSS_TOP_SLASH &&
            jef_grid.cross_style == CROSS_STYLE_EDGE,
            "reloaded .jef preserves exact 4x Top:/ Edge cross profile"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            load_embroidery_file(pes_path, &reloaded_pes) &&
            reloaded_pes.chain_count == 1U &&
            compute_design_stats(&reloaded_pes).jump_count == 0U,
            "reloaded .pes preserves single continuous chain with zero jumps"
        )) {
        goto cleanup;
    }
    const CrossGridInfo pes_grid = detect_cross_stitch_grid(&reloaded_pes);
    if (!assert_condition(
            pes_grid.detected_from_design &&
            pes_grid.cross_pitch_units == 18 &&
            pes_grid.cross_passes == 4 &&
            pes_grid.top_diagonal == CROSS_TOP_SLASH &&
            pes_grid.cross_style == CROSS_STYLE_EDGE,
            "reloaded .pes preserves exact 4x Top:/ Edge cross profile"
        )) {
        goto cleanup;
    }

    printf("[PASS] Draw X auto-profile (jitter/8x/styles), Pick profile copy, continuous chaining, and trim-free JEF/PES export\n");
    passed = true;

cleanup:
    free(raw_pes);
    free(raw_jef);
    scratch_arena_free(&scratch);
    spatial_index_free(&spatial);
    free_stitch_design(&reloaded_pes);
    free_stitch_design(&reloaded_jef);
    free_stitch_design(&bridge_design);
    free_stitch_design(&drawn);
    free_stitch_design(&pick_design);
    free_stitch_design(&half_diag_design);
    free_stitch_design(&center_design);
    free_stitch_design(&layered_design);
    free_stitch_design(&jitter_design);
    (void)remove(jef_path);
    (void)remove(pes_path);
    return passed;
}

/* Verify Danish routing invariants on a single-chain pure cross design (1xN, Mx1, or NxM). */
static bool verify_danish_chain_geometry(
    const StitchDesign *design,
    CrossGridInfo profile,
    size_t expected_cells,
    bool expect_horizontal_edges_only,
    bool expect_vertical_edges_only,
    bool check_all_bottom_before_top_global,
    size_t *diagonal_count_out,
    size_t *orthogonal_edge_count_out
) {
    if (design == nullptr || design->chain_count != 1U) {
        return false;
    }
    if (!verify_scaled_chain_stitch_safety(design, true)) {
        return false;
    }

    const StitchChain chain = design->chains[0];
    if (chain.point_count < 8U || !chain.start_was_cut || !chain.end_was_cut) {
        return false;
    }
    const StitchPoint *pts = &design->points[chain.point_offset];
    const size_t body_start = 3U;
    const size_t body_end = chain.point_count - 3U;
    const int32_t pitch = profile.cross_pitch_units;
    uint8_t top_slope = 2U;
    uint8_t bottom_slope = 1U;
    if (profile.top_diagonal == CROSS_TOP_SLASH) {
        top_slope = 1U;
        bottom_slope = 2U;
    }

    size_t diagonal_count = 0U;
    size_t edge_count = 0U;
    size_t bottom_diagonals = 0U;
    size_t top_diagonals = 0U;
    bool seen_top_global = false;

    for (size_t idx = body_start; idx + 1U < body_end; idx += 1U) {
        const int32_t dx = pts[idx + 1U].position_x - pts[idx].position_x;
        const int32_t dy = pts[idx + 1U].position_y - pts[idx].position_y;
        int32_t abs_x = dx;
        if (abs_x < 0) {
            abs_x = -abs_x;
        }
        int32_t abs_y = dy;
        if (abs_y < 0) {
            abs_y = -abs_y;
        }

        if (abs_x == pitch && abs_y == pitch) {
            diagonal_count += 1U;
            uint8_t slope = 1U;
            if ((dx > 0 && dy > 0) || (dx < 0 && dy < 0)) {
                slope = 2U;
            }
            if (slope == bottom_slope) {
                bottom_diagonals += 1U;
                if (check_all_bottom_before_top_global && seen_top_global) {
                    return false;
                }
            } else if (slope == top_slope) {
                top_diagonals += 1U;
                seen_top_global = true;
            }
        } else if ((abs_x == 0 && abs_y == pitch) || (abs_y == 0 && abs_x == pitch)) {
            edge_count += 1U;
            if (expect_vertical_edges_only && abs_x != 0) {
                return false;
            }
            if (expect_horizontal_edges_only && abs_y != 0) {
                return false;
            }
        } else {
            /* Disallow any diagonal travel, center penetration, or non-grid step. */
            return false;
        }
    }

    const size_t expected_per_leg = expected_cells * (size_t)profile.cross_passes;
    if (bottom_diagonals != expected_per_leg ||
        top_diagonals != expected_per_leg ||
        diagonal_count != expected_per_leg * 2U) {
        return false;
    }

    if (diagonal_count_out != nullptr) {
        *diagonal_count_out = diagonal_count;
    }
    if (orthogonal_edge_count_out != nullptr) {
        *orthogonal_edge_count_out = edge_count;
    }
    return true;
}

/* Verify every row in an NxM rectangle finishes all bottom diagonals before all top diagonals. */
static bool verify_danish_rectangle_row_order(
    const StitchDesign *design,
    CrossGridInfo profile,
    int32_t row_count
) {
    if (design == nullptr || design->chain_count != 1U || row_count <= 0 || row_count > 32) {
        return false;
    }
    const StitchChain chain = design->chains[0];
    const StitchPoint *pts = &design->points[chain.point_offset];
    const size_t body_start = 3U;
    const size_t body_end = chain.point_count - 3U;
    const int32_t pitch = profile.cross_pitch_units;
    uint8_t top_slope = 2U;
    uint8_t bottom_slope = 1U;
    if (profile.top_diagonal == CROSS_TOP_SLASH) {
        top_slope = 1U;
        bottom_slope = 2U;
    }

    bool row_seen_top[32] = {};
    size_t row_bottom_count[32] = {};
    size_t row_top_count[32] = {};

    for (size_t idx = body_start; idx + 1U < body_end; idx += 1U) {
        const int32_t dx = pts[idx + 1U].position_x - pts[idx].position_x;
        const int32_t dy = pts[idx + 1U].position_y - pts[idx].position_y;
        int32_t abs_x = dx;
        if (abs_x < 0) {
            abs_x = -abs_x;
        }
        int32_t abs_y = dy;
        if (abs_y < 0) {
            abs_y = -abs_y;
        }
        if (abs_x != pitch || abs_y != pitch) {
            continue;
        }
        const int32_t mid_x = (pts[idx].position_x + pts[idx + 1U].position_x) / 2;
        const int32_t mid_y = (pts[idx].position_y + pts[idx + 1U].position_y) / 2;
        int32_t col = 0;
        int32_t row = 0;
        world_to_grid_cell(mid_x, mid_y, profile, &col, &row);
        if (row < 0 || row >= row_count) {
            return false;
        }
        uint8_t slope = 1U;
        if ((dx > 0 && dy > 0) || (dx < 0 && dy < 0)) {
            slope = 2U;
        }
        if (slope == bottom_slope) {
            if (row_seen_top[row]) {
                return false;
            }
            row_bottom_count[row] += 1U;
        } else if (slope == top_slope) {
            row_seen_top[row] = true;
            row_top_count[row] += 1U;
        }
    }

    for (int32_t row = 0; row < row_count; row += 1) {
        if (row_bottom_count[row] == 0U || row_bottom_count[row] != row_top_count[row]) {
            return false;
        }
    }
    return true;
}

static bool test_danish_cross_routing_and_optimize_action(void) {
    bool passed = false;
    const char *danish_jef_path = "/tmp/embroidery_test_danish_route.jef";
    const char *danish_pes_path = "/tmp/embroidery_test_danish_route.pes";
    StitchDesign horiz_design = {};
    StitchDesign vert_design = {};
    StitchDesign rect_design = {};
    StitchDesign strip_rect = {};
    StitchDesign plus_design = {};
    StitchDesign messy_design = {};
    StitchDesign optimized = {};
    StitchDesign reloaded_jef = {};
    StitchDesign reloaded_pes = {};
    EditHistory history = {};
    uint8_t *selection_mask = nullptr;
    uint8_t *raw_jef = nullptr;
    size_t raw_jef_size = 0U;
    uint8_t *raw_pes = nullptr;
    size_t raw_pes_size = 0U;

    history_init(&history);

    /* 1. Horizontal 1x8 and vertical 8x1 Danish runs across 1x, 2x, 3x, 4x, 6x and both Top:\ & Top:/. */
    static const int32_t test_passes[5] = {1, 2, 3, 4, 6};
    static const CrossTopDiagonal test_tops[2] = {CROSS_TOP_BACKSLASH, CROSS_TOP_SLASH};

    for (size_t top_idx = 0U; top_idx < 2U; top_idx += 1U) {
        for (size_t pass_idx = 0U; pass_idx < 5U; pass_idx += 1U) {
            free_stitch_design(&horiz_design);
            free_stitch_design(&vert_design);
            size_t blk = 0U;
            if (!design_append_block(&horiz_design, janome_palette[10], 10U, true, &blk) ||
                !design_append_block(&vert_design, janome_palette[12], 12U, true, &blk)) {
                goto cleanup;
            }
            const CrossGridInfo profile = {
                .cross_pitch_units = 18,
                .grid_origin_x = 0,
                .grid_origin_y = 0,
                .cross_passes = test_passes[pass_idx],
                .top_diagonal = test_tops[top_idx],
                .cross_style = CROSS_STYLE_EDGE
            };

            for (int32_t col = 0; col < 8; col += 1) {
                if (!draw_single_cross_into_design(&horiz_design, profile, col, 0, blk)) {
                    goto cleanup;
                }
            }
            for (int32_t row = 0; row < 8; row += 1) {
                if (!draw_single_cross_into_design(&vert_design, profile, 0, row, blk)) {
                    goto cleanup;
                }
            }

            size_t h_diags = 0U;
            size_t h_edges = 0U;
            size_t v_diags = 0U;
            size_t v_edges = 0U;
            if (!assert_condition(
                    verify_danish_chain_geometry(&horiz_design, profile, 8U, false, true, true, &h_diags, &h_edges) &&
                    compute_design_stats(&horiz_design).jump_count == 0U &&
                    compute_design_stats(&horiz_design).lock_count == 2U,
                    "1x8 horizontal Draw X uses pure Danish sweeps (all bottom before top, vertical grid edges only)"
                )) {
                goto cleanup;
            }
            if (!assert_condition(
                    verify_danish_chain_geometry(&vert_design, profile, 8U, true, false, true, &v_diags, &v_edges) &&
                    compute_design_stats(&vert_design).jump_count == 0U &&
                    compute_design_stats(&vert_design).lock_count == 2U,
                    "8x1 vertical Draw X uses pure Danish sweeps (all bottom before top, horizontal grid edges only)"
                )) {
                goto cleanup;
            }
            const CrossGridInfo det_h = detect_cross_stitch_grid(&horiz_design);
            const CrossGridInfo det_v = detect_cross_stitch_grid(&vert_design);
            if (!assert_condition(
                    det_h.detected_from_design &&
                    det_h.cross_passes == test_passes[pass_idx] &&
                    det_h.top_diagonal == test_tops[top_idx] &&
                    det_v.detected_from_design &&
                    det_v.cross_passes == test_passes[pass_idx] &&
                    det_v.top_diagonal == test_tops[top_idx],
                    "auto-detect preserves exact passes and top diagonal on Danish 1x8 and 8x1 runs"
                )) {
                goto cleanup;
            }
        }
    }

    /* 2. Rectangle 5x4 via Draw X and Strip: every row bottom-before-top + ZERO inter-row travel edges. */
    size_t rect_blk = 0U;
    if (!design_append_block(&rect_design, janome_palette[10], 10U, true, &rect_blk)) {
        goto cleanup;
    }
    const CrossGridInfo rect_profile = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 3,
        .top_diagonal = CROSS_TOP_SLASH,
        .cross_style = CROSS_STYLE_EDGE
    };
    for (int32_t row = 0; row < 4; row += 1) {
        for (int32_t col = 0; col < 5; col += 1) {
            if (!draw_single_cross_into_design(&rect_design, rect_profile, col, row, rect_blk)) {
                goto cleanup;
            }
        }
    }
    size_t rect_diags = 0U;
    size_t rect_edges = 0U;
    /* 4 rows x (6 sweeps x 4 intra-row edges + 1 turnaround edge) = 4 x 25 = 100 vertical edges, ZERO horizontal edges! */
    if (!assert_condition(
            verify_danish_chain_geometry(&rect_design, rect_profile, 20U, false, true, false, &rect_diags, &rect_edges) &&
            verify_danish_rectangle_row_order(&rect_design, rect_profile, 4) &&
            rect_edges == 100U &&
            compute_design_stats(&rect_design).jump_count == 0U &&
            compute_design_stats(&rect_design).lock_count == 2U,
            "5x4 rectangle Draw X routes row-by-row Danish with 0 inter-row travel stitches"
        )) {
        goto cleanup;
    }

    /* Same 5x4 rectangle via Strip builder must also produce 1 pure Danish chain with 0 jumps/trims. */
    StripPattern strip_pat = {};
    strip_pat.width = 5;
    strip_pat.height = 4;
    strip_pat.repeat_x = 1;
    strip_pat.repeat_y = 1;
    strip_pat.pitch_units = 18;
    strip_pat.passes = 3;
    strip_pat.top_diagonal = CROSS_TOP_SLASH;
    strip_pat.cross_style = CROSS_STYLE_EDGE;
    for (int32_t row = 0; row < 4; row += 1) {
        for (int32_t col = 0; col < 5; col += 1) {
            strip_pat.cells[row * STRIP_MAX_GRID_DIM + col] = 10U;
        }
    }
    size_t strip_diags = 0U;
    size_t strip_edges = 0U;
    if (!assert_condition(
            build_strip_design(&strip_pat, &strip_rect) &&
            verify_danish_chain_geometry(&strip_rect, rect_profile, 20U, false, true, false, &strip_diags, &strip_edges) &&
            strip_edges == 100U,
            "Strip generator produces optimal 5x4 Danish chain with zero inter-row travel"
        )) {
        goto cleanup;
    }

    /* 3. 4-way '+' merge in Draw X: 4 disconnected arms merge into 1 continuous Danish chain when center is clicked. */
    size_t plus_blk = 0U;
    if (!design_append_block(&plus_design, janome_palette[10], 10U, true, &plus_blk)) {
        goto cleanup;
    }
    const CrossGridInfo plus_profile = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 2,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE
    };
    if (!assert_condition(
            draw_single_cross_into_design(&plus_design, plus_profile, 1, 0, plus_blk) &&
            draw_single_cross_into_design(&plus_design, plus_profile, 0, 1, plus_blk) &&
            draw_single_cross_into_design(&plus_design, plus_profile, 2, 1, plus_blk) &&
            draw_single_cross_into_design(&plus_design, plus_profile, 1, 2, plus_blk),
            "draw 4 arms of plus sign"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            draw_single_cross_into_design(&plus_design, plus_profile, 1, 1, plus_blk) &&
            plus_design.chain_count == 1U &&
            compute_design_stats(&plus_design).jump_count == 0U &&
            compute_design_stats(&plus_design).lock_count == 2U &&
            verify_danish_chain_geometry(&plus_design, plus_profile, 5U, false, false, false, nullptr, nullptr),
            "center cross merges 4 arms into 1 orthogonal-edge Danish chain with 0 jumps and 2 locks"
        )) {
        goto cleanup;
    }

    /* 4. Optimize Route action on selected messy 4x3 cross cluster + backstitch + unselected cluster + Undo/Redo. */
    size_t red_blk = 0U;
    size_t black_blk = 0U;
    if (!design_append_block(&messy_design, janome_palette[10], 10U, true, &red_blk) ||
        !design_append_block(&messy_design, janome_palette[1], 1U, true, &black_blk)) {
        goto cleanup;
    }
    /* Create 12 fragmented single-cross chains (old knotted per-cross style, 11 jumps, 24 locks) in [0..72, 0..54]. */
    for (int32_t row = 0; row < 3; row += 1) {
        for (int32_t col = 0; col < 4; col += 1) {
            const int32_t x0 = col * 18;
            const int32_t y0 = row * 18;
            const int32_t x1 = x0 + 18;
            const int32_t y1 = y0 + 18;
            const int32_t cx = x0 + 9;
            const int32_t cy = y0 + 9;
            const StitchPoint old_cross[9] = {
                {x0, y1}, {x1, y0}, {x0, y1}, {x1, y0},
                {cx, cy},
                {x1, y1}, {x0, y0}, {x1, y1}, {x0, y0}
            };
            if (!append_locked_subchain(&messy_design, old_cross, 0U, 9U, red_blk, true, true)) {
                goto cleanup;
            }
        }
    }
    /* Add an unselected red cross far away (200, 0) + a black backstitch outline right around the 4x3 box. */
    const StitchPoint far_cross[5] = {
        {200, 18}, {218, 0}, {218, 18}, {200, 0}, {218, 18}
    };
    const StitchPoint backstitch[5] = {
        {0, 0}, {72, 0}, {72, 54}, {0, 54}, {0, 0}
    };
    if (!append_locked_subchain(&messy_design, far_cross, 0U, 5U, red_blk, true, true) ||
        !append_locked_subchain(&messy_design, backstitch, 0U, 5U, black_blk, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&messy_design);
    if (!assert_condition(history_push(&history, &messy_design), "push pre-optimize design to history")) {
        goto cleanup;
    }

    const size_t messy_chains_before = messy_design.chain_count;
    const DesignStats messy_stats_before = compute_design_stats(&messy_design);
    const size_t total_segs = count_design_segments(&messy_design);
    selection_mask = (uint8_t *)calloc(total_segs, sizeof(uint8_t));
    if (!assert_condition(selection_mask != nullptr, "alloc optimize selection mask")) {
        goto cleanup;
    }
    const CutRectangle opt_box = {-2, -2, 74, 56};
    const size_t selected_segs =
        select_segments_in_rectangle_mask(&messy_design, rect_profile, opt_box, selection_mask, total_segs);
    if (!assert_condition(selected_segs > 0U, "select 4x3 fragmented cross cluster")) {
        goto cleanup;
    }

    const CrossGridInfo opt_grid = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 3,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE
    };
    RouteOptimizeReport opt_report = {};
    if (!assert_condition(
            optimize_masked_cross_routing(&messy_design, opt_grid, selection_mask, total_segs, &optimized, &opt_report) &&
            opt_report.optimized_cross_count == 12U &&
            opt_report.chains_before == 14U &&
            opt_report.chains_after == 3U &&
            opt_report.jumps_before > opt_report.jumps_after &&
            opt_report.preserved_non_cross_chains == 2U,
            "Optimize Route collapses 12 fragmented chains into 1 Danish chain while preserving backstitch & unselected cross"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            verify_scaled_chain_stitch_safety(&optimized, true) &&
            history_push(&history, &optimized),
            "optimized design passes stitch safety and pushes cleanly to Undo/Redo history"
        )) {
        goto cleanup;
    }

    /* Verify Undo restores exact 14 chains & stitches; Redo restores exact 3 optimized chains. */
    if (!assert_condition(
            history_undo(&history, &optimized) &&
            optimized.chain_count == messy_chains_before &&
            compute_design_stats(&optimized).stitch_count == messy_stats_before.stitch_count &&
            history_redo(&history, &optimized) &&
            optimized.chain_count == 3U,
            "Undo/Redo round-trips Optimize Route cleanly"
        )) {
        goto cleanup;
    }

    /* 5. Raw .jef and .pes binary export of Danish 5x4 rectangle: 0 interior jumps, 0 PEC trims, exact round-trip. */
    if (!assert_condition(
            write_jef_file(&rect_design, danish_jef_path) &&
            read_binary_file(danish_jef_path, &raw_jef, &raw_jef_size) &&
            write_pes_file(&rect_design, danish_pes_path) &&
            read_binary_file(danish_pes_path, &raw_pes, &raw_pes_size),
            "export Danish 5x4 rectangle to .jef and .pes"
        )) {
        goto cleanup;
    }
    size_t jef_jumps = 999U;
    size_t pes_trims = 999U;
    if (!assert_condition(
            count_jef_interior_jumps(raw_jef, raw_jef_size, &jef_jumps) &&
            jef_jumps == 0U &&
            count_pec_trims(raw_pes, raw_pes_size, &pes_trims) &&
            pes_trims == 0U,
            "Danish .jef and .pes exports contain ZERO interior jumps and ZERO PEC trims"
        )) {
        goto cleanup;
    }
    if (!assert_condition(
            load_embroidery_file(danish_jef_path, &reloaded_jef) &&
            reloaded_jef.chain_count == 1U &&
            compute_design_stats(&reloaded_jef).jump_count == 0U &&
            load_embroidery_file(danish_pes_path, &reloaded_pes) &&
            reloaded_pes.chain_count == 1U &&
            compute_design_stats(&reloaded_pes).jump_count == 0U,
            "reloaded Danish .jef and .pes preserve 1 continuous chain with 0 jumps"
        )) {
        goto cleanup;
    }
    const CrossGridInfo jef_det = detect_cross_stitch_grid(&reloaded_jef);
    const CrossGridInfo pes_det = detect_cross_stitch_grid(&reloaded_pes);
    if (!assert_condition(
            jef_det.cross_pitch_units == 18 &&
            jef_det.cross_passes == 3 &&
            jef_det.top_diagonal == CROSS_TOP_SLASH &&
            pes_det.cross_pitch_units == 18 &&
            pes_det.cross_passes == 3 &&
            pes_det.top_diagonal == CROSS_TOP_SLASH,
            "reloaded Danish .jef and .pes preserve exact 1.8mm 3x Top:/ profile"
        )) {
        goto cleanup;
    }

    printf(
        "[PASS] Danish routing (1x8, 8x1, 5x4, 1x..6x, +merge, OptRoute %zu->%zu chains / %zu->%zu jumps, Undo/Redo, JEF/PES)\n",
        opt_report.chains_before,
        opt_report.chains_after,
        opt_report.jumps_before,
        opt_report.jumps_after
    );
    passed = true;

cleanup:
    free(raw_pes);
    free(raw_jef);
    free(selection_mask);
    history_clear(&history);
    free_stitch_design(&reloaded_pes);
    free_stitch_design(&reloaded_jef);
    free_stitch_design(&optimized);
    free_stitch_design(&messy_design);
    free_stitch_design(&plus_design);
    free_stitch_design(&strip_rect);
    free_stitch_design(&rect_design);
    free_stitch_design(&vert_design);
    free_stitch_design(&horiz_design);
    (void)remove(danish_jef_path);
    (void)remove(danish_pes_path);
    return passed;
}

static bool verify_zigzag_chain_geometry(
    const StitchDesign *design,
    CrossGridInfo profile,
    size_t expected_cells,
    bool expect_horizontal_edges_only,
    bool expect_vertical_edges_only,
    size_t *diagonal_count_out,
    size_t *edge_count_out
) {
    if (design == nullptr || design->chain_count != 1U) {
        return false;
    }
    if (!verify_scaled_chain_stitch_safety(design, true)) {
        return false;
    }

    const StitchChain chain = design->chains[0];
    if (chain.point_count < 8U || !chain.start_was_cut || !chain.end_was_cut) {
        return false;
    }
    const StitchPoint *pts = &design->points[chain.point_offset];
    const size_t body_start = 3U;
    const size_t body_end = chain.point_count - 3U;
    const int32_t pitch = profile.cross_pitch_units;

    size_t slash_count = 0U;
    size_t backslash_count = 0U;
    size_t edge_count = 0U;

    for (size_t idx = body_start; idx + 1U < body_end; idx += 1U) {
        const int32_t dx = pts[idx + 1U].position_x - pts[idx].position_x;
        const int32_t dy = pts[idx + 1U].position_y - pts[idx].position_y;
        int32_t abs_x = dx;
        if (abs_x < 0) {
            abs_x = -abs_x;
        }
        int32_t abs_y = dy;
        if (abs_y < 0) {
            abs_y = -abs_y;
        }

        if (abs_x == pitch && abs_y == pitch) {
            if ((dx > 0 && dy > 0) || (dx < 0 && dy < 0)) {
                backslash_count += 1U;
            } else {
                slash_count += 1U;
            }
        } else if ((abs_x == 0 && abs_y == pitch) || (abs_y == 0 && abs_x == pitch)) {
            edge_count += 1U;
            if (expect_vertical_edges_only && abs_x != 0) {
                return false;
            }
            if (expect_horizontal_edges_only && abs_y != 0) {
                return false;
            }
        } else {
            return false;
        }
    }

    const size_t expected_per_slope = expected_cells * (size_t)profile.cross_passes;
    if (slash_count != expected_per_slope || backslash_count != expected_per_slope) {
        return false;
    }

    if (diagonal_count_out != nullptr) {
        *diagonal_count_out = slash_count + backslash_count;
    }
    if (edge_count_out != nullptr) {
        *edge_count_out = edge_count;
    }
    return true;
}

static bool test_zigzag_routing_and_sampled_pick(void) {
    bool passed = false;
    const char *zig_jef_path = "/tmp/embroidery_test_zigzag.jef";
    const char *zig_pes_path = "/tmp/embroidery_test_zigzag.pes";
    const char *samp2_jef_path = "/tmp/embroidery_test_sampled_2visit.jef";
    const char *samp2_pes_path = "/tmp/embroidery_test_sampled_2visit.pes";

    StitchDesign danish_1x10 = {};
    StitchDesign zigzag_1x10 = {};
    StitchDesign zig_h8 = {};
    StitchDesign zig_v8 = {};
    StitchDesign zig_lay = {};
    StitchDesign zig_rect = {};
    StitchDesign zig_strip = {};
    StitchDesign english_row = {};
    StitchDesign opt_source = {};
    StitchDesign opt_danish = {};
    StitchDesign opt_zigzag = {};
    StitchDesign reloaded_jef = {};
    StitchDesign reloaded_pes = {};
    StitchDesign motif_src = {};
    StitchDesign motif_drawn = {};
    StitchDesign mini_src = {};
    StitchDesign mini_drawn = {};
    StitchDesign visit2_src = {};
    StitchDesign visit2_drawn = {};
    StitchDesign visit2_reloaded_jef = {};
    StitchDesign visit2_reloaded_pes = {};
    StitchDesign satin_wide = {};
    StitchDesign satin_narrow = {};
    StitchDesign stray_stitch = {};
    EditorState ui_state = {};
    PixelCanvas ui_canvas = {};
    UiFont fallback_font = {};
    DesignSpatialIndex spatial = {};
    ScratchArena scratch = {};
    uint8_t *raw_jef = nullptr;
    size_t raw_jef_size = 0U;
    uint8_t *raw_pes = nullptr;
    size_t raw_pes_size = 0U;
    uint8_t *raw_s2_jef = nullptr;
    size_t raw_s2_jef_size = 0U;
    uint8_t *raw_s2_pes = nullptr;
    size_t raw_s2_pes_size = 0U;

    spatial_index_init(&spatial);
    scratch_arena_init(&scratch);
    init_default_editor_state(&ui_state);

    /* 1. Exact 1x10 (3x) stitch-count comparison: Danish Row (121) vs Zigzag (67). */
    size_t blk = 0U;
    if (!design_append_block(&danish_1x10, janome_palette[10], 10U, true, &blk) ||
        !design_append_block(&zigzag_1x10, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const CrossGridInfo row_1x10_prof = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 3,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE,
        .route_mode = CROSS_ROUTE_DANISH
    };
    const CrossGridInfo zig_1x10_prof = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 3,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE,
        .route_mode = CROSS_ROUTE_ZIGZAG
    };
    for (int32_t col = 0; col < 10; col += 1) {
        if (!draw_single_cross_into_design(&danish_1x10, row_1x10_prof, col, 0, blk) ||
            !draw_single_cross_into_design(&zigzag_1x10, zig_1x10_prof, col, 0, blk)) {
            goto cleanup;
        }
    }
    const DesignStats danish_1x10_stats = compute_design_stats(&danish_1x10);
    const DesignStats zigzag_1x10_stats = compute_design_stats(&zigzag_1x10);
    size_t zig_1x10_diags = 0U;
    size_t zig_1x10_edges = 0U;
    if (!assert_condition(
            danish_1x10_stats.stitch_count == 121U &&
            zigzag_1x10_stats.stitch_count == 67U &&
            zigzag_1x10_stats.jump_count == 0U &&
            zigzag_1x10_stats.lock_count == 2U &&
            verify_zigzag_chain_geometry(&zigzag_1x10, zig_1x10_prof, 10U, false, true, &zig_1x10_diags, &zig_1x10_edges) &&
            zig_1x10_diags == 60U &&
            zig_1x10_edges == 1U,
            "1x10 (3x): Row Danish=121 stitches vs Zigzag=67 stitches (0 intra-row edges, 1 turnaround, 0 jumps)"
        )) {
        goto cleanup;
    }

    /* 2. Zigzag 1x8 horizontal and 8x1 vertical across 1x, 2x, 4x, 6x + Layered mode. */
    static const int32_t pass_cases[4] = {1, 2, 4, 6};
    for (size_t pass_idx = 0U; pass_idx < 4U; pass_idx += 1U) {
        free_stitch_design(&zig_h8);
        free_stitch_design(&zig_v8);
        if (!design_append_block(&zig_h8, janome_palette[10], 10U, true, &blk) ||
            !design_append_block(&zig_v8, janome_palette[12], 12U, true, &blk)) {
            goto cleanup;
        }
        const CrossGridInfo prof = {
            .cross_pitch_units = 18,
            .grid_origin_x = 0,
            .grid_origin_y = 0,
            .cross_passes = pass_cases[pass_idx],
            .top_diagonal = CROSS_TOP_BACKSLASH,
            .cross_style = CROSS_STYLE_EDGE,
            .route_mode = CROSS_ROUTE_ZIGZAG
        };
        for (int32_t i = 0; i < 8; i += 1) {
            if (!draw_single_cross_into_design(&zig_h8, prof, i, 0, blk) ||
                !draw_single_cross_into_design(&zig_v8, prof, 0, i, blk)) {
                goto cleanup;
            }
        }
        size_t h_diags = 0U;
        size_t h_edges = 0U;
        size_t v_diags = 0U;
        size_t v_edges = 0U;
        if (!assert_condition(
                verify_zigzag_chain_geometry(&zig_h8, prof, 8U, false, true, &h_diags, &h_edges) &&
                h_edges == 1U &&
                verify_zigzag_chain_geometry(&zig_v8, prof, 8U, true, false, &v_diags, &v_edges) &&
                v_edges == 1U,
                "Zigzag 1x8 and 8x1 across 1x/2x/4x/6x produce 0 intra-run edges and 1 turnaround edge"
            )) {
            goto cleanup;
        }
    }

    if (!design_append_block(&zig_lay, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const CrossGridInfo zig_lay_prof = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 3,
        .top_diagonal = CROSS_TOP_SLASH,
        .cross_style = CROSS_STYLE_LAYERED,
        .route_mode = CROSS_ROUTE_ZIGZAG
    };
    for (int32_t col = 0; col < 6; col += 1) {
        if (!draw_single_cross_into_design(&zig_lay, zig_lay_prof, col, 0, blk)) {
            goto cleanup;
        }
    }
    size_t lay_diags = 0U;
    size_t lay_edges = 0U;
    if (!assert_condition(
            verify_zigzag_chain_geometry(&zig_lay, zig_lay_prof, 6U, false, true, &lay_diags, &lay_edges) &&
            lay_edges == 5U &&
            lay_diags == 36U,
            "Zigzag Layered 3x emits 3 full interleaved wave pairs (5 vertical turnarounds, 0 intra-row edges)"
        )) {
        goto cleanup;
    }

    /* 3. Zigzag 5x4 rectangle via Draw X and Strip: 0 intra-row edges and 0 inter-row travel edges. */
    if (!design_append_block(&zig_rect, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const CrossGridInfo zig_rect_prof = {
        .cross_pitch_units = 18,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 3,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE,
        .route_mode = CROSS_ROUTE_ZIGZAG
    };
    for (int32_t row = 0; row < 4; row += 1) {
        for (int32_t col = 0; col < 5; col += 1) {
            if (!draw_single_cross_into_design(&zig_rect, zig_rect_prof, col, row, blk)) {
                goto cleanup;
            }
        }
    }
    size_t rect_diags = 0U;
    size_t rect_edges = 0U;
    if (!assert_condition(
            verify_zigzag_chain_geometry(&zig_rect, zig_rect_prof, 20U, false, true, &rect_diags, &rect_edges) &&
            rect_edges == 4U &&
            compute_design_stats(&zig_rect).jump_count == 0U &&
            compute_design_stats(&zig_rect).lock_count == 2U,
            "5x4 Zigzag Draw X emits 4 vertical turnarounds and 0 horizontal/inter-row travel edges"
        )) {
        goto cleanup;
    }

    StripPattern zig_pat = {};
    zig_pat.width = 5;
    zig_pat.height = 4;
    zig_pat.repeat_x = 1;
    zig_pat.repeat_y = 1;
    zig_pat.pitch_units = 18;
    zig_pat.passes = 3;
    zig_pat.top_diagonal = CROSS_TOP_BACKSLASH;
    zig_pat.cross_style = CROSS_STYLE_EDGE;
    zig_pat.route_mode = CROSS_ROUTE_ZIGZAG;
    for (int32_t row = 0; row < 4; row += 1) {
        for (int32_t col = 0; col < 5; col += 1) {
            zig_pat.cells[row * STRIP_MAX_GRID_DIM + col] = 10U;
        }
    }
    size_t strip_diags = 0U;
    size_t strip_edges = 0U;
    if (!assert_condition(
            build_strip_design(&zig_pat, &zig_strip) &&
            verify_zigzag_chain_geometry(&zig_strip, zig_rect_prof, 20U, false, true, &strip_diags, &strip_edges) &&
            strip_edges == 4U &&
            compute_design_stats(&zig_strip).jump_count == 0U,
            "Strip builder with CROSS_ROUTE_ZIGZAG produces identical zero-edge 5x4 Zigzag routing"
        )) {
        goto cleanup;
    }

    /* 4. Zigzag Optimize Route collapses fragmented crosses cleanly and uses fewer stitches than Row Danish. */
    size_t opt_cross_blk = 0U;
    size_t opt_outline_blk = 0U;
    if (!design_append_block(&opt_source, janome_palette[10], 10U, true, &opt_cross_blk) ||
        !design_append_block(&opt_source, janome_palette[1], 1U, true, &opt_outline_blk)) {
        goto cleanup;
    }
    for (int32_t row = 0; row < 3; row += 1) {
        for (int32_t col = 0; col < 4; col += 1) {
            const int32_t x0 = col * 18;
            const int32_t y0 = row * 18;
            const StitchPoint old_cross[7] = {
                {x0, y0 + 18}, {x0 + 18, y0}, {x0, y0 + 18}, {x0 + 18, y0},
                {x0, y0}, {x0 + 18, y0 + 18}, {x0, y0}
            };
            if (!append_locked_subchain(&opt_source, old_cross, 0U, 7U, opt_cross_blk, true, true)) {
                goto cleanup;
            }
        }
    }
    const StitchPoint backstitch_box[5] = {{0, 0}, {72, 0}, {72, 54}, {0, 54}, {0, 0}};
    if (!append_locked_subchain(&opt_source, backstitch_box, 0U, 5U, opt_outline_blk, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&opt_source);

    RouteOptimizeReport opt_row_rep = {};
    RouteOptimizeReport opt_zig_rep = {};
    if (!assert_condition(
            optimize_masked_cross_routing(&opt_source, row_1x10_prof, nullptr, 0U, &opt_danish, &opt_row_rep) &&
            optimize_masked_cross_routing(&opt_source, zig_1x10_prof, nullptr, 0U, &opt_zigzag, &opt_zig_rep) &&
            opt_zig_rep.chains_after == 2U &&
            opt_zig_rep.jumps_after == 0U &&
            opt_zig_rep.preserved_non_cross_chains == 1U &&
            opt_zig_rep.stitches_after < opt_row_rep.stitches_after &&
            verify_scaled_chain_stitch_safety(&opt_zigzag, true),
            "Optimize Route in Zigzag mode collapses crosses into 1 Zigzag chain with fewer stitches than Row"
        )) {
        goto cleanup;
    }

    /* 5. Zigzag JEF/PES export (0 jumps/trims) and auto-detection vs Danish Row & per-cell English Edge. */
    if (!assert_condition(
            write_jef_file(&zig_rect, zig_jef_path) &&
            read_binary_file(zig_jef_path, &raw_jef, &raw_jef_size) &&
            write_pes_file(&zig_rect, zig_pes_path) &&
            read_binary_file(zig_pes_path, &raw_pes, &raw_pes_size),
            "export 5x4 Zigzag to .jef and .pes"
        )) {
        goto cleanup;
    }
    size_t zig_jef_jumps = 999U;
    size_t zig_pes_trims = 999U;
    if (!assert_condition(
            count_jef_interior_jumps(raw_jef, raw_jef_size, &zig_jef_jumps) &&
            zig_jef_jumps == 0U &&
            count_pec_trims(raw_pes, raw_pes_size, &zig_pes_trims) &&
            zig_pes_trims == 0U &&
            load_embroidery_file(zig_jef_path, &reloaded_jef) &&
            load_embroidery_file(zig_pes_path, &reloaded_pes) &&
            reloaded_jef.chain_count == 1U &&
            reloaded_pes.chain_count == 1U,
            "Zigzag .jef/.pes exports have 0 interior jumps/trims and reload cleanly"
        )) {
        goto cleanup;
    }

    if (!design_append_block(&english_row, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const size_t eng_off = english_row.point_count;
    for (int32_t col = 0; col < 5; col += 1) {
        const int32_t x0 = col * 18;
        if (!design_append_point(&english_row, x0, 18) ||
            !design_append_point(&english_row, x0 + 18, 0) ||
            !design_append_point(&english_row, x0, 0) ||
            !design_append_point(&english_row, x0 + 18, 18)) {
            goto cleanup;
        }
    }
    if (!design_append_chain(&english_row, eng_off, english_row.point_count - eng_off, blk, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&english_row);

    const CrossGridInfo det_zig_jef = detect_cross_stitch_grid(&reloaded_jef);
    const CrossGridInfo det_zig_pes = detect_cross_stitch_grid(&reloaded_pes);
    const CrossGridInfo det_danish = detect_cross_stitch_grid(&danish_1x10);
    const CrossGridInfo det_english = detect_cross_stitch_grid(&english_row);
    if (!assert_condition(
            det_zig_jef.route_mode == CROSS_ROUTE_ZIGZAG &&
            det_zig_pes.route_mode == CROSS_ROUTE_ZIGZAG &&
            det_danish.route_mode == CROSS_ROUTE_DANISH &&
            det_english.route_mode == CROSS_ROUTE_DANISH,
            "auto-detect identifies Zigzag vs Row Danish (no false positive on English Edge rows)"
        )) {
        goto cleanup;
    }

    /* 6. Pick + Draw X Sampled non-standard single-visit motif (cross + extra vertical center stitch). */
    if (!design_append_block(&motif_src, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const StitchPoint motif_pts[6] = {
        {0, 24}, {24, 0}, {0, 0}, {24, 24}, {12, 24}, {12, 0}
    };
    if (!append_locked_subchain(&motif_src, motif_pts, 0U, 6U, blk, true, true)) {
        goto cleanup;
    }
    recompute_design_bounds(&motif_src);
    CrossGridInfo motif_grid = detect_cross_stitch_grid(&motif_src);
    motif_grid.cross_pitch_units = 24;
    if (!spatial_index_build(&spatial, &motif_src, 24, &scratch)) {
        goto cleanup;
    }

    CrossGridInfo picked_motif = {};
    size_t picked_motif_blk = SIZE_MAX;
    bool matched_motif = false;
    if (!assert_condition(
            detect_cross_profile_at_point(&motif_src, &spatial, 12, 12, motif_grid, &picked_motif, &picked_motif_blk, &matched_motif) &&
            matched_motif &&
            picked_motif.use_sampled_template &&
            picked_motif.sampled.valid &&
            picked_motif.sampled.visit_count == 1U &&
            picked_motif.sampled.total_point_count == 6U,
            "Pick extracts exact 1-visit Sampled template (6 pts) for cross + extra center bar"
        )) {
        goto cleanup;
    }

    if (!design_append_block(&motif_drawn, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    for (int32_t col = 3; col <= 5; col += 1) {
        if (!draw_single_cross_into_design(&motif_drawn, picked_motif, col, 0, blk)) {
            goto cleanup;
        }
    }
    size_t center_bar_matches = 0U;
    if (motif_drawn.chain_count == 1U) {
        const StitchChain mchain = motif_drawn.chains[0];
        const StitchPoint *mpts = &motif_drawn.points[mchain.point_offset];
        for (int32_t col = 3; col <= 5; col += 1) {
            const int32_t cx = col * 24 + 12;
            for (size_t i = 0U; i + 1U < mchain.point_count; i += 1U) {
                if (mpts[i].position_x == cx && mpts[i].position_y == 24 &&
                    mpts[i + 1U].position_x == cx && mpts[i + 1U].position_y == 0) {
                    center_bar_matches += 1U;
                    break;
                }
            }
        }
    }
    if (!assert_condition(
            motif_drawn.chain_count == 1U &&
            center_bar_matches == 3U &&
            compute_design_stats(&motif_drawn).jump_count == 0U &&
            compute_design_stats(&motif_drawn).lock_count == 2U &&
            verify_scaled_chain_stitch_safety(&motif_drawn, true),
            "Sampled Draw X replays exact cross + extra center bar across 3 cells without synthetic overwrite"
        )) {
        goto cleanup;
    }

    /* 4 mini-crosses in one 2.4mm macro-cell: Pick captures macro-cell template and replays 16 mini-legs across 2 cells. */
    if (!design_append_block(&mini_src, janome_palette[12], 12U, true, &blk)) {
        goto cleanup;
    }
    const StitchPoint mini_cell_pts[13] = {
        {0, 12}, {12, 0}, {0, 0}, {12, 12},
        {24, 0}, {12, 0}, {24, 12},
        {12, 24}, {24, 24}, {12, 12},
        {0, 24}, {0, 12}, {12, 24}
    };
    if (!append_locked_subchain(&mini_src, mini_cell_pts, 0U, 13U, blk, true, true)) {
        goto cleanup;
    }
    recompute_design_bounds(&mini_src);
    if (!spatial_index_build(&spatial, &mini_src, 24, &scratch)) {
        goto cleanup;
    }
    const CrossGridInfo macro_fallback = {
        .cross_pitch_units = 24,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 1
    };
    CrossGridInfo picked_mini = {};
    size_t picked_mini_blk = SIZE_MAX;
    bool matched_mini = false;
    if (!assert_condition(
            detect_cross_profile_at_point(&mini_src, &spatial, 6, 6, macro_fallback, &picked_mini, &picked_mini_blk, &matched_mini) &&
            matched_mini &&
            picked_mini.use_sampled_template &&
            picked_mini.sampled.valid &&
            picked_mini.sampled.cell_pitch_units == 24 &&
            picked_mini.sampled.total_point_count >= 12U,
            "Pick extracts 4-mini-cross macro-cell Sampled template at 2.4mm scale"
        )) {
        goto cleanup;
    }
    if (!design_append_block(&mini_drawn, janome_palette[12], 12U, true, &blk) ||
        !draw_single_cross_into_design(&mini_drawn, picked_mini, 2, 0, blk) ||
        !draw_single_cross_into_design(&mini_drawn, picked_mini, 3, 0, blk)) {
        goto cleanup;
    }
    size_t mini_diag_count = 0U;
    if (mini_drawn.chain_count == 1U) {
        const StitchChain mc = mini_drawn.chains[0];
        const StitchPoint *mp = &mini_drawn.points[mc.point_offset];
        for (size_t i = 0U; i + 1U < mc.point_count; i += 1U) {
            int32_t dx = mp[i + 1U].position_x - mp[i].position_x;
            int32_t dy = mp[i + 1U].position_y - mp[i].position_y;
            if (dx < 0) {
                dx = -dx;
            }
            if (dy < 0) {
                dy = -dy;
            }
            if (dx == 12 && dy == 12) {
                mini_diag_count += 1U;
            }
        }
    }
    if (!assert_condition(
            mini_drawn.chain_count == 1U &&
            mini_diag_count == 16U &&
            compute_design_stats(&mini_drawn).jump_count == 0U &&
            verify_scaled_chain_stitch_safety(&mini_drawn, true),
            "Sampled Draw X replays all 16 mini-cross legs across 2 adjacent macro-cells in 1 clean chain"
        )) {
        goto cleanup;
    }

    /* 7. Pick + Draw X 2-visit forward+return template (1x) and 4-visit (2x): all Visit 0/bottom forward then return, 0 JEF jumps / PEC trims. */
    if (!design_append_block(&visit2_src, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    const CrossGridInfo visit2_prof = {
        .cross_pitch_units = 20,
        .grid_origin_x = 0,
        .grid_origin_y = 0,
        .cross_passes = 1,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE,
        .route_mode = CROSS_ROUTE_DANISH
    };
    for (int32_t col = 0; col < 4; col += 1) {
        if (!draw_single_cross_into_design(&visit2_src, visit2_prof, col, 0, blk)) {
            goto cleanup;
        }
    }
    const CrossGridInfo visit2_base = detect_cross_stitch_grid(&visit2_src);
    if (!spatial_index_build(&spatial, &visit2_src, 20, &scratch)) {
        goto cleanup;
    }
    CrossGridInfo picked_v2_interior = {};
    CrossGridInfo picked_v2_end = {};
    size_t v2_blk = SIZE_MAX;
    bool v2_matched = false;
    if (!assert_condition(
            detect_cross_profile_at_point(&visit2_src, &spatial, 30, 10, visit2_base, &picked_v2_interior, &v2_blk, &v2_matched) &&
            picked_v2_interior.use_sampled_template &&
            picked_v2_interior.sampled.visit_count == 2U &&
            detect_cross_profile_at_point(&visit2_src, &spatial, 70, 10, visit2_base, &picked_v2_end, &v2_blk, &v2_matched) &&
            picked_v2_end.use_sampled_template &&
            picked_v2_end.sampled.visit_count == 2U,
            "Pick captures 2-visit forward+return Sampled template from both interior and turnaround end cells"
        )) {
        goto cleanup;
    }

    if (!design_append_block(&visit2_drawn, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    for (int32_t col = 0; col < 4; col += 1) {
        if (!draw_single_cross_into_design(&visit2_drawn, picked_v2_interior, col, 3, blk)) {
            goto cleanup;
        }
    }
    bool all_slash_before_backslash = false;
    size_t v2_slash_count = 0U;
    size_t v2_backslash_count = 0U;
    if (visit2_drawn.chain_count == 1U) {
        all_slash_before_backslash = true;
        bool seen_backslash = false;
        const StitchChain v2c = visit2_drawn.chains[0];
        const StitchPoint *v2p = &visit2_drawn.points[v2c.point_offset];
        for (size_t i = 3U; i + 4U < v2c.point_count; i += 1U) {
            const int32_t dx = v2p[i + 1U].position_x - v2p[i].position_x;
            const int32_t dy = v2p[i + 1U].position_y - v2p[i].position_y;
            if ((dx == 20 && dy == -20) || (dx == -20 && dy == 20)) {
                v2_slash_count += 1U;
                if (seen_backslash) {
                    all_slash_before_backslash = false;
                }
            } else if ((dx == 20 && dy == 20) || (dx == -20 && dy == -20)) {
                seen_backslash = true;
                v2_backslash_count += 1U;
            }
        }
    }
    if (!assert_condition(
            visit2_drawn.chain_count == 1U &&
            all_slash_before_backslash &&
            v2_slash_count == 4U &&
            v2_backslash_count == 4U &&
            compute_design_stats(&visit2_drawn).jump_count == 0U &&
            compute_design_stats(&visit2_drawn).lock_count == 2U &&
            verify_scaled_chain_stitch_safety(&visit2_drawn, true),
            "2-visit Sampled Draw X emits all 4 Visit 0 passes forward then all 4 Visit 1 passes back in 1 chain"
        )) {
        goto cleanup;
    }

    size_t s2_jef_jumps = 999U;
    size_t s2_pes_trims = 999U;
    if (!assert_condition(
            write_jef_file(&visit2_drawn, samp2_jef_path) &&
            read_binary_file(samp2_jef_path, &raw_s2_jef, &raw_s2_jef_size) &&
            count_jef_interior_jumps(raw_s2_jef, raw_s2_jef_size, &s2_jef_jumps) &&
            s2_jef_jumps == 0U &&
            write_pes_file(&visit2_drawn, samp2_pes_path) &&
            read_binary_file(samp2_pes_path, &raw_s2_pes, &raw_s2_pes_size) &&
            count_pec_trims(raw_s2_pes, raw_s2_pes_size, &s2_pes_trims) &&
            s2_pes_trims == 0U &&
            load_embroidery_file(samp2_jef_path, &visit2_reloaded_jef) &&
            visit2_reloaded_jef.chain_count == 1U &&
            load_embroidery_file(samp2_pes_path, &visit2_reloaded_pes) &&
            visit2_reloaded_pes.chain_count == 1U,
            "2-visit Sampled .jef/.pes exports have 0 interior jumps, 0 PEC trims, and reload cleanly"
        )) {
        goto cleanup;
    }

    /* 8. Exit Sampled restores synthetic generator, and Pick on satin/stray stitches safely falls back. */
    CrossGridInfo exited_grid = picked_motif;
    exited_grid.use_sampled_template = false;
    exited_grid.cross_passes = 2;
    exited_grid.top_diagonal = CROSS_TOP_BACKSLASH;
    exited_grid.cross_style = CROSS_STYLE_EDGE;
    exited_grid.route_mode = CROSS_ROUTE_ZIGZAG;
    if (!draw_single_cross_into_design(&motif_drawn, exited_grid, 0, 3, blk) ||
        !draw_single_cross_into_design(&motif_drawn, exited_grid, 1, 3, blk)) {
        goto cleanup;
    }
    if (!assert_condition(
            motif_drawn.chain_count == 2U,
            "clearing use_sampled_template cleanly switches Draw X back to synthetic Zigzag generator"
        )) {
        goto cleanup;
    }

    if (!design_append_block(&satin_wide, janome_palette[1], 1U, true, &blk) ||
        !design_append_block(&satin_narrow, janome_palette[2], 2U, true, &blk) ||
        !design_append_block(&stray_stitch, janome_palette[3], 3U, true, &blk)) {
        goto cleanup;
    }
    const StitchPoint wide_satin_pts[8] = {
        {0, 0}, {60, 4}, {0, 8}, {60, 12}, {0, 16}, {60, 20}, {0, 24}, {60, 28}
    };
    const StitchPoint narrow_satin_pts[8] = {
        {2, 2}, {22, 2}, {2, 6}, {22, 6}, {2, 10}, {22, 10}, {2, 14}, {22, 14}
    };
    const StitchPoint stray_pts[2] = {{0, 0}, {24, 0}};
    if (!append_locked_subchain(&satin_wide, wide_satin_pts, 0U, 8U, blk, true, true) ||
        !append_locked_subchain(&satin_narrow, narrow_satin_pts, 0U, 8U, blk, true, true) ||
        !append_locked_subchain(&stray_stitch, stray_pts, 0U, 2U, blk, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&satin_wide);
    recompute_design_bounds(&satin_narrow);
    recompute_design_bounds(&stray_stitch);

    CrossGridInfo probe_prof = {};
    size_t probe_blk = SIZE_MAX;
    bool probe_matched = false;
    const CrossGridInfo default_fallback = {
        .cross_pitch_units = 24,
        .cross_passes = 3,
        .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE,
        .route_mode = CROSS_ROUTE_DANISH
    };

    if (!spatial_index_build(&spatial, &satin_wide, 24, &scratch)) {
        goto cleanup;
    }
    if (!assert_condition(
            detect_cross_profile_at_point(&satin_wide, &spatial, 30, 12, default_fallback, &probe_prof, &probe_blk, &probe_matched) &&
            !probe_prof.use_sampled_template,
            "Pick on wide satin column safely declines Sampled and stays in synthetic fallback"
        )) {
        goto cleanup;
    }
    if (!spatial_index_build(&spatial, &satin_narrow, 24, &scratch)) {
        goto cleanup;
    }
    if (!assert_condition(
            detect_cross_profile_at_point(&satin_narrow, &spatial, 12, 8, default_fallback, &probe_prof, &probe_blk, &probe_matched) &&
            !probe_prof.use_sampled_template,
            "Pick on narrow parallel satin column without crossing legs safely declines Sampled"
        )) {
        goto cleanup;
    }
    if (!spatial_index_build(&spatial, &stray_stitch, 24, &scratch)) {
        goto cleanup;
    }
    if (!assert_condition(
            detect_cross_profile_at_point(&stray_stitch, &spatial, 12, 0, default_fallback, &probe_prof, &probe_blk, &probe_matched) &&
            !probe_prof.use_sampled_template,
            "Pick on single stray stitch safely declines Sampled"
        )) {
        goto cleanup;
    }

    /* 9. UI layouts across 1920x1080, 1280x720, 960x1080, and HiDPI 2x (FreeType & 8x8 fallback) + Sampled preview render. */
    if (!clone_stitch_design(&zig_rect, &ui_state.design)) {
        goto cleanup;
    }
    ui_state.grid = picked_motif;
    ui_state.grid.route_mode = CROSS_ROUTE_ZIGZAG;
    ui_state.active_tool = TOOL_DRAW_CROSS;
    ui_state.view_mode = VIEW_MODE_THREAD;
    editor_mark_design_changed(&ui_state, false);

    static const int32_t ui_widths[3] = {1920, 1280, 960};
    static const int32_t ui_heights[3] = {1080, 720, 1080};
    for (size_t mode_step = 0U; mode_step < 2U; mode_step += 1U) {
        ui_state.grid.use_sampled_template = (mode_step == 0U);
        for (size_t r = 0U; r < 3U; r += 1U) {
            const EditorLayout lay = compute_editor_layout(&ui_state, ui_widths[r], ui_heights[r]);
            if (!assert_condition(
                    verify_button_group_bounds_and_disjoint(&ui_state.ui_font, lay.prop_buttons, lay.prop_button_count, lay.right_panel, "zigzag_sampled_right_panel"),
                    "Right panel Row/Zig + Sampled/Edge controls fit with zero overflow across 1920x1080, 1280x720, 960x1080"
                )) {
                goto cleanup;
            }
        }
        editor_set_ui_scale(&ui_state, 2.0);
        const EditorLayout lay_2x = compute_editor_layout(&ui_state, 3840, 2160);
        if (!assert_condition(
                verify_button_group_bounds_and_disjoint(&ui_state.ui_font, lay_2x.prop_buttons, lay_2x.prop_button_count, lay_2x.right_panel, "zigzag_sampled_hidpi_2x"),
                "Right panel Row/Zig + Sampled controls fit cleanly at HiDPI 2x"
            )) {
            goto cleanup;
        }
        editor_set_ui_scale(&ui_state, 1.0);
    }

    (void)init_ui_font_with_path(&fallback_font, "/nonexistent/embroidery_missing_font.ttf", UI_FONT_BASE_PIXEL_SIZE);
    ui_state.grid.use_sampled_template = true;
    const EditorLayout fallback_lay = compute_editor_layout(&ui_state, 1280, 720);
    if (!assert_condition(
            verify_button_group_bounds_and_disjoint(&fallback_font, fallback_lay.prop_buttons, fallback_lay.prop_button_count, fallback_lay.right_panel, "zigzag_sampled_8x8_fallback"),
            "Right panel Sampled + Zig controls fit cleanly even in 8x8 fallback bitmap font"
        )) {
        goto cleanup;
    }

    if (!assert_condition(init_pixel_canvas(&ui_canvas, 1280, 720), "init Sampled preview render canvas")) {
        goto cleanup;
    }
    fit_camera_to_design(&ui_state, ui_canvas.width, ui_canvas.height);
    ui_state.mouse_screen_x = fallback_lay.viewport.x + fallback_lay.viewport.width / 2;
    ui_state.mouse_screen_y = fallback_lay.viewport.y + fallback_lay.viewport.height / 2;
    render_editor_frame(&ui_canvas, &ui_state);

    printf(
        "[PASS] Zigzag routing (1x10: Row %zu vs Zig %zu stitches) + Sampled Pick/Draw X (motif + 4-mini + 2-visit) + UI\n",
        danish_1x10_stats.stitch_count,
        zigzag_1x10_stats.stitch_count
    );
    passed = true;

cleanup:
    free(raw_s2_pes);
    free(raw_s2_jef);
    free(raw_pes);
    free(raw_jef);
    scratch_arena_free(&scratch);
    spatial_index_free(&spatial);
    free_ui_font(&fallback_font);
    free_pixel_canvas(&ui_canvas);
    free_editor_state(&ui_state);
    free_stitch_design(&stray_stitch);
    free_stitch_design(&satin_narrow);
    free_stitch_design(&satin_wide);
    free_stitch_design(&visit2_reloaded_pes);
    free_stitch_design(&visit2_reloaded_jef);
    free_stitch_design(&visit2_drawn);
    free_stitch_design(&visit2_src);
    free_stitch_design(&mini_drawn);
    free_stitch_design(&mini_src);
    free_stitch_design(&motif_drawn);
    free_stitch_design(&motif_src);
    free_stitch_design(&reloaded_pes);
    free_stitch_design(&reloaded_jef);
    free_stitch_design(&opt_zigzag);
    free_stitch_design(&opt_danish);
    free_stitch_design(&opt_source);
    free_stitch_design(&english_row);
    free_stitch_design(&zig_strip);
    free_stitch_design(&zig_rect);
    free_stitch_design(&zig_lay);
    free_stitch_design(&zig_v8);
    free_stitch_design(&zig_h8);
    free_stitch_design(&zigzag_1x10);
    free_stitch_design(&danish_1x10);
    (void)remove(zig_jef_path);
    (void)remove(zig_pes_path);
    (void)remove(samp2_jef_path);
    (void)remove(samp2_pes_path);
    return passed;
}

typedef struct {
    int32_t column;
    int32_t row;
} TestGridCell;

typedef struct {
    size_t slash_count;
    size_t backslash_count;
    size_t edge_count;
    size_t half_diag_count;
    size_t interior_micro_count;
    size_t other_count;
    uint32_t max_hole_hits;
} SyntheticChainMetrics;

static bool measure_single_chain_metrics(
    const StitchDesign *design,
    size_t chain_index,
    int32_t pitch,
    SyntheticChainMetrics *out
) {
    if (design == nullptr || out == nullptr || chain_index >= design->chain_count) {
        return false;
    }
    *out = (SyntheticChainMetrics){};
    const StitchChain ch = design->chains[chain_index];
    if (ch.point_count < 8U || !ch.start_was_cut || !ch.end_was_cut) {
        return false;
    }
    const StitchPoint *pts = &design->points[ch.point_offset];
    const size_t body_start = 3U;
    const size_t body_end = ch.point_count - 3U;

    for (size_t i = body_start; i + 1U < body_end; i += 1U) {
        const int32_t dx = pts[i + 1U].position_x - pts[i].position_x;
        const int32_t dy = pts[i + 1U].position_y - pts[i].position_y;
        int32_t ax = dx;
        if (ax < 0) {
            ax = -ax;
        }
        int32_t ay = dy;
        if (ay < 0) {
            ay = -ay;
        }
        if ((int64_t)ax * (int64_t)ax + (int64_t)ay * (int64_t)ay < 25LL) {
            out->interior_micro_count += 1U;
        }
        if (ax == pitch && ay == pitch) {
            if ((dx > 0 && dy > 0) || (dx < 0 && dy < 0)) {
                out->backslash_count += 1U;
            } else {
                out->slash_count += 1U;
            }
        } else if ((ax == 0 && ay == pitch) || (ay == 0 && ax == pitch)) {
            out->edge_count += 1U;
        } else if (is_cross_center_connector(pts[i], pts[i + 1U], pitch)) {
            out->half_diag_count += 1U;
        } else {
            out->other_count += 1U;
        }
    }

    for (size_t i = body_start; i < body_end; i += 1U) {
        uint32_t hits = 0U;
        for (size_t j = body_start; j < body_end; j += 1U) {
            if (pts[i].position_x == pts[j].position_x &&
                pts[i].position_y == pts[j].position_y) {
                hits += 1U;
            }
        }
        if (hits > out->max_hole_hits) {
            out->max_hole_hits = hits;
        }
    }
    return true;
}

static bool append_synthetic_embird_center_cross(
    StitchDesign *design,
    int32_t x0,
    int32_t y0,
    int32_t pitch,
    int32_t passes
) {
    const int32_t cx = x0 + pitch / 2;
    const int32_t cy = y0 + pitch / 2;
    const int32_t x1 = x0 + pitch;
    const int32_t y1 = y0 + pitch;
    /* Real Embird Center-V: from (x0,y0) -> (cx,cy) -> (x0,y1) -> / passes -> (cx,cy) -> (x0,y0) -> \ passes -> (cx,cy) -> (x1,y0). */
    if (!design_append_point(design, cx, cy) ||
        !design_append_point(design, x0, y1)) {
        return false;
    }
    for (int32_t pass = 0; pass < passes; pass += 1) {
        if ((pass % 2) == 0) {
            if (!design_append_point(design, x1, y0)) {
                return false;
            }
        } else {
            if (!design_append_point(design, x0, y1)) {
                return false;
            }
        }
    }
    if (!design_append_point(design, cx, cy) ||
        !design_append_point(design, x0, y0)) {
        return false;
    }
    for (int32_t pass = 0; pass < passes; pass += 1) {
        if ((pass % 2) == 0) {
            if (!design_append_point(design, x1, y1)) {
                return false;
            }
        } else {
            if (!design_append_point(design, x0, y0)) {
                return false;
            }
        }
    }
    return design_append_point(design, cx, cy) &&
           design_append_point(design, x1, y0);
}

static bool test_real_pattern_zigzag_corners_and_detection(void) {
    bool passed = false;
    const char *frame_jef_path = "/tmp/embroidery_test_frame_zig.jef";
    const char *frame_pes_path = "/tmp/embroidery_test_frame_zig.pes";
    const char *center_jef_path = "/tmp/embroidery_test_center_zig.jef";
    const char *center_pes_path = "/tmp/embroidery_test_center_zig.pes";

    EditorState default_state = {};
    StitchDesign frame_row_3x = {};
    StitchDesign frame_zig_e2 = {};
    StitchDesign frame_zig_c2 = {};
    StitchDesign frame_zig_e3 = {};
    StitchDesign frame_zig_c3 = {};
    StitchDesign l_shape_e2 = {};
    StitchDesign u_shape_e2 = {};
    StitchDesign fine_2cell = {};
    StitchDesign fine_stair = {};
    StitchDesign embird_22_1x = {};
    StitchDesign embird_21_3x = {};
    StitchDesign center_draw = {};
    StitchDesign embird_opt_src = {};
    StitchDesign embird_opt_ze = {};
    StitchDesign embird_opt_zc = {};
    StitchDesign reloaded_jef = {};
    StitchDesign reloaded_pes = {};
    DesignSpatialIndex spatial = {};
    ScratchArena scratch = {};
    uint8_t *raw_jef = nullptr;
    size_t raw_jef_size = 0U;
    uint8_t *raw_pes = nullptr;
    size_t raw_pes_size = 0U;

    spatial_index_init(&spatial);
    scratch_arena_init(&scratch);
    init_default_editor_state(&default_state);

    /* 1. Empirical Janome/Brother default new-design profile: 1.8 mm, 3x, Edge, Zig. */
    if (!assert_condition(
            default_state.grid.cross_pitch_units == 18 &&
            default_state.grid.cross_passes == 3 &&
            default_state.grid.cross_style == CROSS_STYLE_EDGE &&
            default_state.grid.route_mode == CROSS_ROUTE_ZIGZAG &&
            default_state.strip_pattern.pitch_units == 18 &&
            default_state.strip_pattern.passes == 3 &&
            default_state.strip_pattern.cross_style == CROSS_STYLE_EDGE &&
            default_state.strip_pattern.route_mode == CROSS_ROUTE_ZIGZAG,
            "new blank designs default to 1.8 mm, 3x, Edge, Zig on grid and Strip"
        )) {
        goto cleanup;
    }

    /* 2. 1-cell-wide L-shape (11 cells, 1 corner), U-shape (15 cells, 2 corners), hollow 6x6 frame (20 cells, 4 corners). */
    static const TestGridCell l_cells[11] = {
        {0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0},
        {5, 1}, {5, 2}, {5, 3}, {5, 4}, {5, 5}
    };
    static const TestGridCell u_cells[15] = {
        {0, 0}, {0, 1}, {0, 2}, {0, 3}, {0, 4},
        {1, 4}, {2, 4}, {3, 4}, {4, 4}, {5, 4},
        {5, 3}, {5, 2}, {5, 1}, {5, 0}, {6, 0}
    };
    static const TestGridCell frame_cells[20] = {
        {0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0},
        {5, 1}, {5, 2}, {5, 3}, {5, 4}, {5, 5},
        {4, 5}, {3, 5}, {2, 5}, {1, 5}, {0, 5},
        {0, 4}, {0, 3}, {0, 2}, {0, 1}
    };

    const CrossGridInfo prof_row_3x = {
        .cross_pitch_units = 18, .cross_passes = 3, .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE, .route_mode = CROSS_ROUTE_DANISH
    };
    const CrossGridInfo prof_zig_e2 = {
        .cross_pitch_units = 18, .cross_passes = 2, .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE, .route_mode = CROSS_ROUTE_ZIGZAG
    };
    const CrossGridInfo prof_zig_c2 = {
        .cross_pitch_units = 18, .cross_passes = 2, .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_CENTER, .route_mode = CROSS_ROUTE_ZIGZAG
    };
    const CrossGridInfo prof_zig_e3 = {
        .cross_pitch_units = 18, .cross_passes = 3, .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE, .route_mode = CROSS_ROUTE_ZIGZAG
    };
    const CrossGridInfo prof_zig_c3 = {
        .cross_pitch_units = 18, .cross_passes = 3, .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_CENTER, .route_mode = CROSS_ROUTE_ZIGZAG
    };

    size_t blk = 0U;
    if (!design_append_block(&l_shape_e2, janome_palette[10], 10U, true, &blk) ||
        !design_append_block(&u_shape_e2, janome_palette[10], 10U, true, &blk) ||
        !design_append_block(&frame_row_3x, janome_palette[10], 10U, true, &blk) ||
        !design_append_block(&frame_zig_e2, janome_palette[10], 10U, true, &blk) ||
        !design_append_block(&frame_zig_c2, janome_palette[10], 10U, true, &blk) ||
        !design_append_block(&frame_zig_e3, janome_palette[10], 10U, true, &blk) ||
        !design_append_block(&frame_zig_c3, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    for (size_t i = 0U; i < 11U; i += 1U) {
        if (!draw_single_cross_into_design(&l_shape_e2, prof_zig_e2, l_cells[i].column, l_cells[i].row, blk)) {
            goto cleanup;
        }
    }
    for (size_t i = 0U; i < 15U; i += 1U) {
        if (!draw_single_cross_into_design(&u_shape_e2, prof_zig_e2, u_cells[i].column, u_cells[i].row, blk)) {
            goto cleanup;
        }
    }
    for (size_t i = 0U; i < 20U; i += 1U) {
        if (!draw_single_cross_into_design(&frame_row_3x, prof_row_3x, frame_cells[i].column, frame_cells[i].row, blk) ||
            !draw_single_cross_into_design(&frame_zig_e2, prof_zig_e2, frame_cells[i].column, frame_cells[i].row, blk) ||
            !draw_single_cross_into_design(&frame_zig_c2, prof_zig_c2, frame_cells[i].column, frame_cells[i].row, blk) ||
            !draw_single_cross_into_design(&frame_zig_e3, prof_zig_e3, frame_cells[i].column, frame_cells[i].row, blk) ||
            !draw_single_cross_into_design(&frame_zig_c3, prof_zig_c3, frame_cells[i].column, frame_cells[i].row, blk)) {
            goto cleanup;
        }
    }

    SyntheticChainMetrics l_m = {};
    SyntheticChainMetrics u_m = {};
    SyntheticChainMetrics fe2_m = {};
    SyntheticChainMetrics fc2_m = {};
    SyntheticChainMetrics fe3_m = {};
    SyntheticChainMetrics fc3_m = {};
    if (!assert_condition(
            l_shape_e2.chain_count == 1U &&
            u_shape_e2.chain_count == 1U &&
            frame_zig_e2.chain_count == 1U &&
            frame_zig_c2.chain_count == 1U &&
            frame_zig_e3.chain_count == 1U &&
            frame_zig_c3.chain_count == 1U &&
            measure_single_chain_metrics(&l_shape_e2, 0U, 18, &l_m) &&
            measure_single_chain_metrics(&u_shape_e2, 0U, 18, &u_m) &&
            measure_single_chain_metrics(&frame_zig_e2, 0U, 18, &fe2_m) &&
            measure_single_chain_metrics(&frame_zig_c2, 0U, 18, &fc2_m) &&
            measure_single_chain_metrics(&frame_zig_e3, 0U, 18, &fe3_m) &&
            measure_single_chain_metrics(&frame_zig_c3, 0U, 18, &fc3_m),
            "2D 90-degree L/U/Frame shapes merge into 1 continuous chain in both Edge and Center styles"
        )) {
        goto cleanup;
    }

    if (!assert_condition(
            l_m.slash_count == 22U && l_m.backslash_count == 22U && l_m.edge_count == 1U && l_m.other_count == 0U &&
            u_m.slash_count == 30U && u_m.backslash_count == 30U && u_m.edge_count == 1U && u_m.other_count == 0U &&
            fe2_m.slash_count == 40U && fe2_m.backslash_count == 40U && fe2_m.edge_count == 1U &&
            fe2_m.interior_micro_count == 0U && fe2_m.max_hole_hits <= 6U &&
            fc2_m.slash_count == 40U && fc2_m.backslash_count == 40U && fc2_m.edge_count == 0U &&
            fc2_m.half_diag_count == 2U && fc2_m.interior_micro_count == 0U && fc2_m.other_count == 0U,
            "2x even-pass Zigzag has ZERO edges at all 90-deg corners (1 edge in Edge, 0 visible edges in Center)"
        )) {
        goto cleanup;
    }

    const DesignStats frame_row_stats = compute_design_stats(&frame_row_3x);
    const DesignStats frame_ze3_stats = compute_design_stats(&frame_zig_e3);
    const DesignStats frame_zc3_stats = compute_design_stats(&frame_zig_c3);
    if (!assert_condition(
            fe3_m.slash_count == 60U && fe3_m.backslash_count == 60U &&
            fe3_m.interior_micro_count == 0U && fe3_m.other_count == 0U &&
            fe3_m.edge_count == 7U &&
            frame_ze3_stats.stitch_count * 10U < frame_row_stats.stitch_count * 7U &&
            fc3_m.slash_count == 60U && fc3_m.backslash_count == 60U &&
            fc3_m.edge_count == 0U && fc3_m.interior_micro_count == 0U && fc3_m.other_count == 0U &&
            frame_zc3_stats.stitch_count < frame_row_stats.stitch_count &&
            verify_scaled_chain_stitch_safety(&frame_zig_e3, true) &&
            verify_scaled_chain_stitch_safety(&frame_zig_c3, true),
            "3x odd-pass hollow 6x6 frame saves >30% stitches vs Row and emits 0 visible edges in Center style"
        )) {
        goto cleanup;
    }

    /* Export hollow frame Zig Edge & Zig Center to JEF/PES: 0 interior jumps, 0 PEC trims, clean reload. */
    size_t jef_jumps = 999U;
    size_t pes_trims = 999U;
    if (!assert_condition(
            write_jef_file(&frame_zig_e3, frame_jef_path) &&
            read_binary_file(frame_jef_path, &raw_jef, &raw_jef_size) &&
            count_jef_interior_jumps(raw_jef, raw_jef_size, &jef_jumps) &&
            jef_jumps == 0U &&
            write_pes_file(&frame_zig_c3, frame_pes_path) &&
            read_binary_file(frame_pes_path, &raw_pes, &raw_pes_size) &&
            count_pec_trims(raw_pes, raw_pes_size, &pes_trims) &&
            pes_trims == 0U &&
            load_embroidery_file(frame_jef_path, &reloaded_jef) &&
            load_embroidery_file(frame_pes_path, &reloaded_pes) &&
            reloaded_jef.chain_count == 1U &&
            reloaded_pes.chain_count == 1U,
            "2D corner-continuous Zigzag Edge/Center exports cleanly to .jef and .pes with 0 jumps/trims"
        )) {
        goto cleanup;
    }

    /* 3. Fine/small zigzag (1.2 mm 2-cell + 1.0 mm 2x staircase + 1.0 mm 3x L-strip with locks): Edge + Zig (no false Row/Center). */
    const CrossGridInfo fine_12_prof = {
        .cross_pitch_units = 12, .cross_passes = 2, .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE, .route_mode = CROSS_ROUTE_ZIGZAG
    };
    const CrossGridInfo fine_10_2x_prof = {
        .cross_pitch_units = 10, .cross_passes = 2, .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE, .route_mode = CROSS_ROUTE_ZIGZAG
    };
    const CrossGridInfo fine_10_3x_prof = {
        .cross_pitch_units = 10, .cross_passes = 3, .top_diagonal = CROSS_TOP_BACKSLASH,
        .cross_style = CROSS_STYLE_EDGE, .route_mode = CROSS_ROUTE_ZIGZAG
    };
    if (!design_append_block(&fine_2cell, janome_palette[12], 12U, true, &blk) ||
        !draw_single_cross_into_design(&fine_2cell, fine_12_prof, 0, 0, blk) ||
        !draw_single_cross_into_design(&fine_2cell, fine_12_prof, 1, 0, blk)) {
        goto cleanup;
    }
    if (!design_append_block(&fine_stair, janome_palette[14], 14U, true, &blk)) {
        goto cleanup;
    }
    static const TestGridCell stair_cells[5] = {{0, 0}, {1, 0}, {1, 1}, {2, 1}, {2, 2}};
    for (size_t i = 0U; i < 5U; i += 1U) {
        if (!draw_single_cross_into_design(&fine_stair, fine_10_2x_prof, stair_cells[i].column, stair_cells[i].row, blk)) {
            goto cleanup;
        }
    }
    StitchDesign fine_l3 = {};
    if (!design_append_block(&fine_l3, janome_palette[14], 14U, true, &blk)) {
        free_stitch_design(&fine_l3);
        goto cleanup;
    }
    static const TestGridCell fine_l_cells[5] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {3, 1}};
    for (size_t i = 0U; i < 5U; i += 1U) {
        if (!draw_single_cross_into_design(&fine_l3, fine_10_3x_prof, fine_l_cells[i].column, fine_l_cells[i].row, blk)) {
            free_stitch_design(&fine_l3);
            goto cleanup;
        }
    }

    const CrossGridInfo det_fine_2 = detect_cross_stitch_grid(&fine_2cell);
    const CrossGridInfo det_fine_stair = detect_cross_stitch_grid(&fine_stair);
    const CrossGridInfo det_fine_l3 = detect_cross_stitch_grid(&fine_l3);
    free_stitch_design(&fine_l3);
    CrossGridInfo picked_fine = {};
    size_t picked_blk = 99U;
    bool picked_ok = false;
    if (!spatial_index_build(&spatial, &fine_2cell, det_fine_2.cross_pitch_units, &scratch)) {
        goto cleanup;
    }
    if (!assert_condition(
            det_fine_2.cross_pitch_units == 12 &&
            det_fine_2.cross_style == CROSS_STYLE_EDGE &&
            det_fine_2.route_mode == CROSS_ROUTE_ZIGZAG &&
            det_fine_stair.cross_pitch_units == 10 &&
            det_fine_stair.cross_style == CROSS_STYLE_EDGE &&
            det_fine_stair.route_mode == CROSS_ROUTE_ZIGZAG &&
            det_fine_l3.cross_pitch_units == 10 &&
            det_fine_l3.cross_style == CROSS_STYLE_EDGE &&
            det_fine_l3.route_mode == CROSS_ROUTE_ZIGZAG &&
            detect_cross_profile_at_point(&fine_2cell, &spatial, 6, 6, det_fine_2, &picked_fine, &picked_blk, &picked_ok) &&
            picked_ok &&
            picked_fine.cross_pitch_units == 12 &&
            picked_fine.cross_style == CROSS_STYLE_EDGE &&
            picked_fine.route_mode == CROSS_ROUTE_ZIGZAG,
            "fine 1.0/1.2 mm short, staircase & L zigzags detect Edge + Zig without false Row or false Center from locks"
        )) {
        goto cleanup;
    }

    /* 4. Real-style Embird Center-V (2.2 mm 1x and 2.1 mm 3x): no pitch-halving, exact Center detection, exact Pick Sampled. */
    if (!design_append_block(&embird_22_1x, janome_palette[5], 5U, true, &blk) ||
        !design_append_block(&embird_21_3x, janome_palette[6], 6U, true, &blk)) {
        goto cleanup;
    }
    const size_t e22_off = embird_22_1x.point_count;
    if (!design_append_point(&embird_22_1x, 0, 0)) {
        goto cleanup;
    }
    for (int32_t col = 0; col < 6; col += 1) {
        if (!append_synthetic_embird_center_cross(&embird_22_1x, col * 22, 0, 22, 1)) {
            goto cleanup;
        }
    }
    if (!design_append_chain(&embird_22_1x, e22_off, embird_22_1x.point_count - e22_off, blk, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&embird_22_1x);

    const size_t e21_off = embird_21_3x.point_count;
    if (!design_append_point(&embird_21_3x, 0, 0)) {
        goto cleanup;
    }
    for (int32_t col = 0; col < 6; col += 1) {
        if (!append_synthetic_embird_center_cross(&embird_21_3x, col * 21, 0, 21, 3)) {
            goto cleanup;
        }
    }
    if (!design_append_chain(&embird_21_3x, e21_off, embird_21_3x.point_count - e21_off, blk, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&embird_21_3x);

    const CrossGridInfo det_e22 = detect_cross_stitch_grid(&embird_22_1x);
    const CrossGridInfo det_e21 = detect_cross_stitch_grid(&embird_21_3x);
    CrossGridInfo picked_e21 = {};
    if (!spatial_index_build(&spatial, &embird_21_3x, det_e21.cross_pitch_units, &scratch)) {
        goto cleanup;
    }
    if (!assert_condition(
            det_e22.cross_pitch_units == 22 &&
            det_e22.cross_passes == 1 &&
            det_e22.cross_style == CROSS_STYLE_CENTER &&
            det_e21.cross_pitch_units == 21 &&
            det_e21.cross_passes == 3 &&
            det_e21.cross_style == CROSS_STYLE_CENTER &&
            detect_cross_profile_at_point(&embird_21_3x, &spatial, 31, 10, det_e21, &picked_e21, &picked_blk, &picked_ok) &&
            picked_ok &&
            picked_e21.cross_pitch_units == 21 &&
            picked_e21.cross_passes == 3 &&
            picked_e21.cross_style == CROSS_STYLE_CENTER &&
            picked_e21.use_sampled_template,
            "Embird Center-V 2.2mm 1x and 2.1mm 3x avoid pitch-halving and Pick cleanly as 2.1mm 3x Center Sampled"
        )) {
        goto cleanup;
    }

    /* 5. Native Center-style Draw X live chaining across a 5-cell L-shape + JEF/PES round-trip. */
    if (!design_append_block(&center_draw, janome_palette[10], 10U, true, &blk)) {
        goto cleanup;
    }
    static const TestGridCell c_l_cells[5] = {{0, 0}, {1, 0}, {2, 0}, {2, 1}, {2, 2}};
    for (size_t i = 0U; i < 5U; i += 1U) {
        if (!draw_single_cross_into_design(&center_draw, prof_zig_c3, c_l_cells[i].column, c_l_cells[i].row, blk)) {
            goto cleanup;
        }
    }
    SyntheticChainMetrics cdraw_m = {};
    free(raw_jef);
    raw_jef = nullptr;
    free(raw_pes);
    raw_pes = nullptr;
    if (!assert_condition(
            center_draw.chain_count == 1U &&
            measure_single_chain_metrics(&center_draw, 0U, 18, &cdraw_m) &&
            cdraw_m.slash_count == 15U &&
            cdraw_m.backslash_count == 15U &&
            cdraw_m.edge_count == 0U &&
            cdraw_m.interior_micro_count == 0U &&
            write_jef_file(&center_draw, center_jef_path) &&
            read_binary_file(center_jef_path, &raw_jef, &raw_jef_size) &&
            count_jef_interior_jumps(raw_jef, raw_jef_size, &jef_jumps) &&
            jef_jumps == 0U &&
            write_pes_file(&center_draw, center_pes_path) &&
            read_binary_file(center_pes_path, &raw_pes, &raw_pes_size) &&
            count_pec_trims(raw_pes, raw_pes_size, &pes_trims) &&
            pes_trims == 0U,
            "Draw X in native Center+Zig mode merges 5-cell L-shape into 1 chain with 0 visible edges & 0 jumps/trims"
        )) {
        goto cleanup;
    }

    /* 6. Optimize Route on synthetic Embird Center-V with 3-seg locks, corner-crossing half-diags, pass jitter + backstitch. */
    size_t cross_blk = 0U;
    size_t back_blk = 0U;
    if (!design_append_block(&embird_opt_src, janome_palette[10], 10U, true, &cross_blk) ||
        !design_append_block(&embird_opt_src, janome_palette[1], 1U, true, &back_blk)) {
        goto cleanup;
    }
    const size_t opt1_off = embird_opt_src.point_count;
    /* Embird-style 3-seg (3,3) start lock + 4 cells at 3x (one cell jittered to 2x) + 3-seg end lock. */
    if (!design_append_point(&embird_opt_src, 0, 0) ||
        !design_append_point(&embird_opt_src, 3, 3) ||
        !design_append_point(&embird_opt_src, 0, 0) ||
        !design_append_point(&embird_opt_src, 3, 3) ||
        !design_append_point(&embird_opt_src, 0, 0) ||
        !append_synthetic_embird_center_cross(&embird_opt_src, 0, 0, 18, 3) ||
        !append_synthetic_embird_center_cross(&embird_opt_src, 18, 0, 18, 2) ||
        !append_synthetic_embird_center_cross(&embird_opt_src, 36, 0, 18, 3) ||
        !append_synthetic_embird_center_cross(&embird_opt_src, 54, 0, 18, 3) ||
        !design_append_point(&embird_opt_src, 69, 3) ||
        !design_append_point(&embird_opt_src, 72, 0) ||
        !design_append_point(&embird_opt_src, 69, 3)) {
        goto cleanup;
    }
    if (!design_append_chain(&embird_opt_src, opt1_off, embird_opt_src.point_count - opt1_off, cross_blk, false, false)) {
        goto cleanup;
    }
    /* Second Embird chain directly adjacent below (with corner-crossing half-diag transition). */
    const size_t opt2_off = embird_opt_src.point_count;
    if (!design_append_point(&embird_opt_src, 54, 18) ||
        !design_append_point(&embird_opt_src, 57, 21) ||
        !design_append_point(&embird_opt_src, 54, 18) ||
        !append_synthetic_embird_center_cross(&embird_opt_src, 54, 18, 18, 3) ||
        !design_append_point(&embird_opt_src, 54, 36) ||
        !append_synthetic_embird_center_cross(&embird_opt_src, 54, 36, 18, 3) ||
        !design_append_point(&embird_opt_src, 69, 39) ||
        !design_append_point(&embird_opt_src, 72, 36)) {
        goto cleanup;
    }
    if (!design_append_chain(&embird_opt_src, opt2_off, embird_opt_src.point_count - opt2_off, cross_blk, false, false)) {
        goto cleanup;
    }
    /* Untouched backstitch outline in color block 1. */
    const StitchPoint back_line[4] = {{0, 0}, {18, 0}, {36, 0}, {54, 0}};
    if (!append_locked_subchain(&embird_opt_src, back_line, 0U, 4U, back_blk, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&embird_opt_src);

    const DesignStats embird_before = compute_design_stats(&embird_opt_src);
    RouteOptimizeReport rep_ze = {};
    RouteOptimizeReport rep_zc = {};
    SyntheticChainMetrics opt_zc_m = {};
    if (!assert_condition(
            optimize_masked_cross_routing(&embird_opt_src, prof_zig_e3, nullptr, 0U, &embird_opt_ze, &rep_ze) &&
            optimize_masked_cross_routing(&embird_opt_src, prof_zig_c3, nullptr, 0U, &embird_opt_zc, &rep_zc) &&
            rep_ze.chains_after == 2U &&
            rep_ze.preserved_non_cross_chains == 1U &&
            rep_ze.jumps_after == 0U &&
            rep_ze.stitches_after < embird_before.stitch_count &&
            rep_zc.chains_after == 2U &&
            rep_zc.preserved_non_cross_chains == 1U &&
            rep_zc.jumps_after == 0U &&
            rep_zc.stitches_after < embird_before.stitch_count &&
            measure_single_chain_metrics(&embird_opt_zc, 0U, 18, &opt_zc_m) &&
            opt_zc_m.edge_count == 0U &&
            opt_zc_m.slash_count == 18U &&
            opt_zc_m.backslash_count == 18U &&
            opt_zc_m.interior_micro_count == 0U,
            "Optimize Route merges Embird Center-V chains without orphan lock stubs or pass-jitter fragmentation"
        )) {
        goto cleanup;
    }

    printf(
        "[PASS] Real-pattern regressions: 2D 90-deg corners (Row %zu vs ZigE %zu vs ZigC %zu), fine Zig, Embird Center-V\n",
        frame_row_stats.stitch_count,
        frame_ze3_stats.stitch_count,
        frame_zc3_stats.stitch_count
    );
    passed = true;

cleanup:
    free(raw_pes);
    free(raw_jef);
    scratch_arena_free(&scratch);
    spatial_index_free(&spatial);
    free_editor_state(&default_state);
    free_stitch_design(&reloaded_pes);
    free_stitch_design(&reloaded_jef);
    free_stitch_design(&embird_opt_zc);
    free_stitch_design(&embird_opt_ze);
    free_stitch_design(&embird_opt_src);
    free_stitch_design(&center_draw);
    free_stitch_design(&embird_21_3x);
    free_stitch_design(&embird_22_1x);
    free_stitch_design(&fine_stair);
    free_stitch_design(&fine_2cell);
    free_stitch_design(&u_shape_e2);
    free_stitch_design(&l_shape_e2);
    free_stitch_design(&frame_zig_c3);
    free_stitch_design(&frame_zig_e3);
    free_stitch_design(&frame_zig_c2);
    free_stitch_design(&frame_zig_e2);
    free_stitch_design(&frame_row_3x);
    (void)remove(frame_jef_path);
    (void)remove(frame_pes_path);
    (void)remove(center_jef_path);
    (void)remove(center_pes_path);
    return passed;
}

static bool verify_icon_draws_strictly_inside_box(
    PixelCanvas *canvas,
    const UiFont *font,
    UiIconKind icon,
    int32_t box_x,
    int32_t box_y,
    int32_t box_size
) {
    const uint32_t bg = pack_rgb_pixel(17U, 19U, 23U);
    const uint32_t fg = pack_rgb_pixel(240U, 244U, 248U);
    reset_canvas_clip(canvas);
    draw_filled_rectangle(canvas, 0, 0, canvas->width, canvas->height, bg);
    draw_ui_icon(canvas, font, icon, box_x, box_y, box_size, fg);

    size_t inside_lit = 0U;
    size_t outside_lit = 0U;
    for (int32_t py = 0; py < canvas->height; py += 1) {
        for (int32_t px = 0; px < canvas->width; px += 1) {
            const uint32_t pixel = canvas->pixels[(size_t)py * (size_t)canvas->width + (size_t)px];
            if (pixel == bg) {
                continue;
            }
            const bool inside =
                px >= box_x && px < box_x + box_size &&
                py >= box_y && py < box_y + box_size;
            if (inside) {
                inside_lit += 1U;
            } else {
                outside_lit += 1U;
            }
        }
    }
    return inside_lit > 0U && outside_lit == 0U;
}

static bool test_vector_icons_hybrid_layout_and_tooltips(void) {
    bool passed = false;
    PixelCanvas icon_canvas_1x = {};
    PixelCanvas icon_canvas_2x = {};
    PixelCanvas frame_canvas = {};
    EditorState state = {};

    init_default_editor_state(&state);
    if (!assert_condition(
            init_pixel_canvas(&icon_canvas_1x, 64, 64) &&
            init_pixel_canvas(&icon_canvas_2x, 128, 128) &&
            init_pixel_canvas(&frame_canvas, 1280, 720),
            "init headless canvases for vector icon and tooltip tests"
        )) {
        goto cleanup;
    }

    /* 1. Every embedded Lucide icon renders non-empty pixels strictly inside its box at 1x and HiDPI 2x. */
    UiFont hidpi_font = {};
    (void)init_ui_font(&hidpi_font, UI_FONT_BASE_PIXEL_SIZE * 2);
    size_t verified_icons = 0U;
    for (uint8_t icon_raw = (uint8_t)UI_ICON_SELECT_ELEMENT; icon_raw < (uint8_t)UI_ICON_COUNT; icon_raw += 1U) {
        const UiIconKind icon = (UiIconKind)icon_raw;
        if (!assert_condition(
                verify_icon_draws_strictly_inside_box(&icon_canvas_1x, &state.ui_font, icon, 22, 22, 22) &&
                verify_icon_draws_strictly_inside_box(&icon_canvas_2x, &hidpi_font, icon, 44, 44, 44),
                "embedded Lucide icon draws non-empty pixels strictly within bounds at 1x and HiDPI 2x"
            )) {
            free_ui_font(&hidpi_font);
            goto cleanup;
        }
        verified_icons += 1U;
    }
    free_ui_font(&hidpi_font);

    /* 2. Verify all button visual states (normal, hover, active, disabled, danger) render cleanly. */
    const UiButton state_samples[5] = {
        {.left_x = 12, .top_y = 12, .width = 34, .height = 34, .command_id = COMMAND_TOOL_DRAW_CROSS, .icon = UI_ICON_DRAW_CROSS, .icon_only = true},
        {.left_x = 12, .top_y = 12, .width = 34, .height = 34, .command_id = COMMAND_TOOL_DRAW_CROSS, .icon = UI_ICON_DRAW_CROSS, .icon_only = true},
        {.left_x = 12, .top_y = 12, .width = 34, .height = 34, .command_id = COMMAND_TOOL_DRAW_CROSS, .icon = UI_ICON_DRAW_CROSS, .icon_only = true, .is_active = true},
        {.left_x = 12, .top_y = 12, .width = 34, .height = 34, .command_id = COMMAND_DELETE_SELECTION, .icon = UI_ICON_DELETE, .icon_only = true, .is_disabled = true},
        {.left_x = 12, .top_y = 12, .width = 34, .height = 34, .command_id = COMMAND_DELETE_SELECTION, .icon = UI_ICON_DELETE, .icon_only = true, .is_danger = true}
    };
    const uint32_t bg_sentinel = pack_rgb_pixel(9U, 11U, 13U);
    for (size_t state_index = 0U; state_index < 5U; state_index += 1U) {
        reset_canvas_clip(&icon_canvas_1x);
        draw_filled_rectangle(&icon_canvas_1x, 0, 0, icon_canvas_1x.width, icon_canvas_1x.height, bg_sentinel);
        int32_t hover_x = 0;
        int32_t hover_y = 0;
        if (state_index == 1U) {
            hover_x = 24;
            hover_y = 24;
        }
        draw_ui_button(&icon_canvas_1x, &state.ui_font, &state_samples[state_index], hover_x, hover_y);
        const uint32_t outside_px = icon_canvas_1x.pixels[0];
        const uint32_t inside_px = icon_canvas_1x.pixels[14U * 64U + 14U];
        if (!assert_condition(
                outside_px == bg_sentinel && inside_px != bg_sentinel,
                "icon button visual state draws strictly inside button box"
            )) {
            goto cleanup;
        }
    }

    /* 3. Hybrid layout verification across 1920x1080, 1280x720, 960x1080, and HiDPI 2x (3840x2160). */
    size_t blk = 0U;
    if (!design_append_block(&state.design, janome_palette[10], 10U, true, &blk) ||
        !draw_single_cross_into_design(&state.design, state.grid, 0, 0, blk)) {
        goto cleanup;
    }

    static const int32_t test_widths[4] = {1920, 1280, 960, 3840};
    static const int32_t test_heights[4] = {1080, 720, 1080, 2160};
    static const double test_scales[4] = {1.0, 1.0, 1.0, 2.0};
    for (size_t case_index = 0U; case_index < 4U; case_index += 1U) {
        editor_set_ui_scale(&state, test_scales[case_index]);
        const EditorLayout lay = compute_editor_layout(&state, test_widths[case_index], test_heights[case_index]);
        if (!assert_condition(
                LEFT_RAIL_WIDTH == 40 &&
                lay.left_rail.width == (int32_t)(LEFT_RAIL_WIDTH * (int32_t)test_scales[case_index]) &&
                lay.rail_button_count == 15U &&
                verify_button_group_bounds_and_disjoint(&state.ui_font, lay.top_buttons, lay.top_button_count, lay.top_bar, "hybrid_top") &&
                verify_button_group_bounds_and_disjoint(&state.ui_font, lay.rail_buttons, lay.rail_button_count, lay.left_rail, "hybrid_rail") &&
                verify_button_group_bounds_and_disjoint(&state.ui_font, lay.prop_buttons, lay.prop_button_count, lay.right_panel, "hybrid_prop"),
                "hybrid icon+text layout fits without overlap or overflow across 1080p, 720p, 960p, and HiDPI 2x"
            )) {
            goto cleanup;
        }
        size_t top_icon_count = 0U;
        for (size_t btn_index = 0U; btn_index < lay.top_button_count; btn_index += 1U) {
            if (lay.top_buttons[btn_index].icon != UI_ICON_NONE) {
                top_icon_count += 1U;
            }
        }
        if (!assert_condition(top_icon_count == 12U, "top bar exposes all 12 icon action buttons")) {
            goto cleanup;
        }
        for (size_t btn_index = 0U; btn_index < lay.rail_button_count; btn_index += 1U) {
            const UiButton btn = lay.rail_buttons[btn_index];
            if (!assert_condition(
                    btn.icon != UI_ICON_NONE && btn.icon_only && btn.width == btn.height,
                    "left rail buttons are compact square icon-only buttons"
                )) {
                goto cleanup;
            }
        }
    }
    editor_set_ui_scale(&state, 1.0);

    /* 4. Disabled state for Undo/Redo/Del when unavailable and active danger state for Del when selected. */
    const EditorLayout lay_disabled = compute_editor_layout(&state, 1280, 720);
    const UiButton del_disabled = lay_disabled.rail_buttons[14];
    if (!assert_condition(
            del_disabled.command_id == COMMAND_DELETE_SELECTION &&
            del_disabled.is_disabled &&
            !del_disabled.is_danger &&
            hit_test_editor_buttons(&lay_disabled, del_disabled.left_x + 4, del_disabled.top_y + 4) == COMMAND_NONE,
            "disabled Delete button ignores clicks when nothing is selected"
        )) {
        goto cleanup;
    }
    state.selected_segment_count = 4U;
    const EditorLayout lay_enabled = compute_editor_layout(&state, 1280, 720);
    const UiButton del_enabled = lay_enabled.rail_buttons[14];
    if (!assert_condition(
            !del_enabled.is_disabled &&
            hit_test_editor_buttons(&lay_enabled, del_enabled.left_x + 4, del_enabled.top_y + 4) == COMMAND_DELETE_SELECTION,
            "Delete button becomes enabled and accepts clicks when selection is active"
        )) {
        goto cleanup;
    }

    /* 5. Tooltip resolution and clamping near all 4 window edges + headless frame transition. */
    char tip_title[96] = {};
    char tip_hint[192] = {};
    UiRect tip_anchor = {};
    const UiButton draw_btn = lay_enabled.rail_buttons[2];
    const UiButton open_btn = lay_enabled.top_buttons[0];
    if (!assert_condition(
            resolve_editor_tooltip(
                &state,
                &lay_enabled,
                draw_btn.left_x + draw_btn.width / 2,
                draw_btn.top_y + draw_btn.height / 2,
                tip_title,
                sizeof(tip_title),
                tip_hint,
                sizeof(tip_hint),
                &tip_anchor
            ) &&
            strstr(tip_title, "Draw Cross") != nullptr &&
            strstr(tip_hint, "Draw Cross") != nullptr &&
            resolve_editor_tooltip(
                &state,
                &lay_enabled,
                open_btn.left_x + open_btn.width / 2,
                open_btn.top_y + open_btn.height / 2,
                tip_title,
                sizeof(tip_title),
                tip_hint,
                sizeof(tip_hint),
                &tip_anchor
            ) &&
            strstr(tip_title, "Ctrl+O") != nullptr,
            "tooltips resolve full tool name, shortcut, and status hint for rail and top icon buttons"
        )) {
        goto cleanup;
    }

    static const UiRect corner_anchors[4] = {
        {0, 0, 28, 28},
        {1252, 0, 28, 28},
        {0, 692, 28, 28},
        {1252, 692, 28, 28}
    };
    for (size_t corner_index = 0U; corner_index < 4U; corner_index += 1U) {
        const UiRect clamped = compute_tooltip_rect(
            &state.ui_font,
            1.0,
            "Save As (Ctrl+Shift+S)",
            corner_anchors[corner_index],
            1280,
            720
        );
        if (!assert_condition(
                clamped.width > 0 &&
                clamped.height > 0 &&
                clamped.x >= 0 &&
                clamped.y >= 0 &&
                clamped.x + clamped.width <= 1280 &&
                clamped.y + clamped.height <= 720,
                "tooltip rectangle stays clamped within window bounds near all 4 corners"
            )) {
            goto cleanup;
        }
    }

    fit_camera_to_design(&state, frame_canvas.width, frame_canvas.height);
    state.mouse_screen_x = draw_btn.left_x + draw_btn.width / 2;
    state.mouse_screen_y = draw_btn.top_y + draw_btn.height / 2;
    render_editor_frame(&frame_canvas, &state);
    const bool had_tooltip_on_rail = state.stitch_cache.last_had_tooltip;
    state.mouse_screen_x = lay_enabled.viewport.x + lay_enabled.viewport.width / 2;
    state.mouse_screen_y = lay_enabled.viewport.y + lay_enabled.viewport.height / 2;
    render_editor_frame(&frame_canvas, &state);
    if (!assert_condition(
            had_tooltip_on_rail && !state.stitch_cache.last_had_tooltip,
            "headless frame activates tooltip on rail hover and clears it cleanly on viewport entry"
        )) {
        goto cleanup;
    }

    printf(
        "[PASS] Vector icons (%zu icons at 1x/2x), hybrid layout (left rail %dpx), and edge-clamped tooltips\n",
        verified_icons,
        (int)LEFT_RAIL_WIDTH
    );
    passed = true;

cleanup:
    free_editor_state(&state);
    free_pixel_canvas(&frame_canvas);
    free_pixel_canvas(&icon_canvas_2x);
    free_pixel_canvas(&icon_canvas_1x);
    return passed;
}

static bool test_brother_hoop_presets_and_pes_180x300_roundtrip(void) {
    bool passed = false;
    StitchDesign oversized = {};
    StitchDesign fitted = {};
    StitchDesign full_field = {};
    StitchDesign reloaded = {};
    uint8_t *raw_pes = nullptr;
    size_t raw_pes_size = 0U;
    const char *pes_path = "/tmp/embroidery_test_180x300.pes";

    int32_t hoop_width = 0;
    int32_t hoop_height = 0;
    if (!assert_condition(
            get_hoop_dimensions(HOOP_PRESET_100X100, false, &hoop_width, &hoop_height) &&
            hoop_width == 1000 && hoop_height == 1000 &&
            get_hoop_dimensions(HOOP_PRESET_130X180, false, &hoop_width, &hoop_height) &&
            hoop_width == 1300 && hoop_height == 1800 &&
            get_hoop_dimensions(HOOP_PRESET_180X300, false, &hoop_width, &hoop_height) &&
            hoop_width == 1800 && hoop_height == 3000 &&
            get_hoop_dimensions(HOOP_PRESET_180X300, true, &hoop_width, &hoop_height) &&
            hoop_width == 3000 && hoop_height == 1800 &&
            get_hoop_dimensions(HOOP_PRESET_200X280, false, &hoop_width, &hoop_height) &&
            hoop_width == 2000 && hoop_height == 2800,
            "Brother (100x100, 130x180, 180x300) and Janome hoop presets report exact dimensions and rotation"
        )) {
        goto cleanup;
    }

    /* 1. Verify FitHoop into Brother 180x300 with 5mm margin -> working area 170x290 mm. */
    init_stitch_design(&oversized);
    size_t oversized_block = 0U;
    if (!design_append_block(&oversized, janome_palette[10], 10U, true, &oversized_block)) {
        goto cleanup;
    }
    const size_t oversized_offset = oversized.point_count;
    if (!design_append_point(&oversized, -1100, -1700) ||
        !design_append_point(&oversized, 1100, -1700) ||
        !design_append_point(&oversized, 1100, 1700) ||
        !design_append_point(&oversized, -1100, 1700) ||
        !design_append_point(&oversized, -1100, -1700) ||
        !design_append_chain(&oversized, oversized_offset, 5U, oversized_block, false, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&oversized);

    const CrossGridInfo non_cross_grid = {.cross_pitch_units = 0};
    ScaleDesignReport fit_report = {};
    if (!assert_condition(
            design_exceeds_hoop(&oversized, HOOP_PRESET_180X300, false) &&
            fit_design_to_hoop(
                &oversized,
                non_cross_grid,
                1800,
                3000,
                HOOP_SAFE_MARGIN_UNITS,
                &fitted,
                &fit_report
            ) &&
            fitted.has_bounds &&
            fitted.minimum_x >= -850 && fitted.maximum_x <= 850 &&
            fitted.minimum_y >= -1450 && fitted.maximum_y <= 1450 &&
            !design_exceeds_hoop(&fitted, HOOP_PRESET_180X300, false),
            "FitHoop scales oversized design inside Brother 180x300 safe 170x290mm area"
        )) {
        goto cleanup;
    }

    /* 2. Verify PES v1 export and reload at exact 180x300 mm (1800x3000 units) field bounds. */
    init_stitch_design(&full_field);
    size_t red_block = 0U;
    size_t blue_block = 0U;
    if (!design_append_block(&full_field, janome_palette[10], 10U, true, &red_block) ||
        !design_append_block(&full_field, janome_palette[12], 12U, true, &blue_block)) {
        goto cleanup;
    }
    const size_t chain_top_offset = full_field.point_count;
    if (!design_append_point(&full_field, -900, -1500) ||
        !design_append_point(&full_field, -860, -1460) ||
        !design_append_point(&full_field, -820, -1500) ||
        !design_append_chain(&full_field, chain_top_offset, 3U, red_block, false, true)) {
        goto cleanup;
    }
    const size_t chain_mid_offset = full_field.point_count;
    if (!design_append_point(&full_field, 820, -1500) ||
        !design_append_point(&full_field, 900, -1420) ||
        !design_append_point(&full_field, 900, -1500) ||
        !design_append_chain(&full_field, chain_mid_offset, 3U, red_block, true, false)) {
        goto cleanup;
    }
    const size_t chain_bottom_offset = full_field.point_count;
    if (!design_append_point(&full_field, -900, 1460) ||
        !design_append_point(&full_field, -860, 1500) ||
        !design_append_point(&full_field, -820, 1460) ||
        !design_append_chain(&full_field, chain_bottom_offset, 3U, blue_block, false, true)) {
        goto cleanup;
    }
    const size_t chain_corner_offset = full_field.point_count;
    if (!design_append_point(&full_field, 860, 1460) ||
        !design_append_point(&full_field, 900, 1500) ||
        !design_append_chain(&full_field, chain_corner_offset, 2U, blue_block, true, false)) {
        goto cleanup;
    }
    recompute_design_bounds(&full_field);

    const DesignStats source_stats = compute_design_stats(&full_field);
    if (!assert_condition(
            !design_exceeds_hoop(&full_field, HOOP_PRESET_180X300, false) &&
            write_pes_file(&full_field, pes_path) &&
            read_binary_file(pes_path, &raw_pes, &raw_pes_size),
            "write_pes_file exports full 180x300 mm Brother design cleanly"
        )) {
        goto cleanup;
    }

    const uint32_t pec_offset = read_uint32_little_endian(raw_pes, 8U);
    const uint32_t pes_hoop_flag = (uint32_t)raw_pes[12] | ((uint32_t)raw_pes[13] << 8U);
    if (!assert_condition(
            raw_pes_size > 600U &&
            memcmp(raw_pes, "#PES0001", 8U) == 0 &&
            pes_hoop_flag == 1U &&
            (size_t)pec_offset + PEC_HEADER_SIZE < raw_pes_size,
            "PES v1 header sets large-hoop flag for 180x300 design"
        )) {
        goto cleanup;
    }

    const uint8_t *pec = raw_pes + pec_offset;
    const uint32_t pec_width = (uint32_t)pec[520] | ((uint32_t)pec[521] << 8U);
    const uint32_t pec_height = (uint32_t)pec[522] | ((uint32_t)pec[523] << 8U);
    const uint32_t origin_x_raw = (((uint32_t)(pec[528] & 0x0FU)) << 8U) | (uint32_t)pec[529];
    const uint32_t origin_y_raw = (((uint32_t)(pec[530] & 0x0FU)) << 8U) | (uint32_t)pec[531];
    const uint32_t graphics_offset =
        (uint32_t)pec[514] | ((uint32_t)pec[515] << 8U) | ((uint32_t)pec[516] << 16U);
    const size_t graphics_start = (size_t)pec_offset + 512U + (size_t)graphics_offset;
    const size_t expected_graphics_bytes = (1U + 2U) * PEC_GRAPHIC_BYTES;

    if (!assert_condition(
            pec_width == 1800U &&
            pec_height == 3000U &&
            (pec[528] & 0xF0U) == 0x90U &&
            (pec[530] & 0xF0U) == 0x90U &&
            origin_x_raw == 900U &&
            origin_y_raw == 1500U &&
            graphics_start > (size_t)pec_offset + PEC_HEADER_SIZE &&
            graphics_start < raw_pes_size &&
            raw_pes[graphics_start - 1U] == 0xFFU &&
            raw_pes_size - graphics_start == expected_graphics_bytes,
            "PEC header bounds (1800x3000), 12-bit origin offsets (900,1500), and 48x38 thumbnail layout are exact"
        )) {
        goto cleanup;
    }

    for (size_t thumb_index = 0U; thumb_index < 3U; thumb_index += 1U) {
        const size_t lit_bits = count_set_bits_in_bytes(
            raw_pes + graphics_start + thumb_index * PEC_GRAPHIC_BYTES,
            PEC_GRAPHIC_BYTES
        );
        if (!assert_condition(lit_bits > 0U, "180x300 PES 48x38 preview thumbnails contain rasterized stitches")) {
            goto cleanup;
        }
    }

    if (!assert_condition(load_embroidery_file(pes_path, &reloaded), "reload 180x300 PES design")) {
        goto cleanup;
    }
    const DesignStats reloaded_stats = compute_design_stats(&reloaded);
    const int32_t reloaded_width = reloaded.maximum_x - reloaded.minimum_x;
    const int32_t reloaded_height = reloaded.maximum_y - reloaded.minimum_y;
    if (!assert_condition(
            reloaded.has_bounds &&
            reloaded.block_count == 2U &&
            reloaded_stats.stitch_count == source_stats.stitch_count &&
            reloaded_width == 1800 &&
            reloaded_height == 3000 &&
            !design_exceeds_hoop(&reloaded, HOOP_PRESET_180X300, false),
            "180x300 PES round-trip preserves exact dimensions, stitches, and fits inside 180x300 hoop"
        )) {
        goto cleanup;
    }

    puts("[PASS] Brother hoop presets (100x100, 130x180, 180x300), FitHoop 170x290mm, and 180x300 PES v1 round-trip");
    passed = true;

cleanup:
    (void)remove(pes_path);
    free(raw_pes);
    free_stitch_design(&reloaded);
    free_stitch_design(&full_field);
    free_stitch_design(&fitted);
    free_stitch_design(&oversized);
    return passed;
}

int main(void) {
    if (!test_invalid_and_corrupt_inputs()) {
        return EXIT_FAILURE;
    }
    if (!test_synthetic_format_parsers()) {
        return EXIT_FAILURE;
    }
    if (!test_core_editing_workflows()) {
        return EXIT_FAILURE;
    }
    if (!test_draw_x_and_unique_paths()) {
        return EXIT_FAILURE;
    }
    if (!test_stage1_security_and_correctness_regressions()) {
        return EXIT_FAILURE;
    }
    if (!test_headless_render_modes()) {
        return EXIT_FAILURE;
    }
    if (!test_stage2_caches_and_cow_history()) {
        return EXIT_FAILURE;
    }
    if (!test_stage3_headless_layouts_and_cyrillic()) {
        return EXIT_FAILURE;
    }
    if (!test_sdl_dialog_file_filters()) {
        return EXIT_FAILURE;
    }
    if (!test_pes_export_and_save_helpers()) {
        return EXIT_FAILURE;
    }
    if (!test_brother_hoop_presets_and_pes_180x300_roundtrip()) {
        return EXIT_FAILURE;
    }
    if (!test_selection_drag_grid_snap_and_undo_redo()) {
        return EXIT_FAILURE;
    }
    if (!test_safe_scaling_and_fit_to_hoop()) {
        return EXIT_FAILURE;
    }
    if (!test_draw_x_profile_pick_and_continuous_chaining()) {
        return EXIT_FAILURE;
    }
    if (!test_danish_cross_routing_and_optimize_action()) {
        return EXIT_FAILURE;
    }
    if (!test_zigzag_routing_and_sampled_pick()) {
        return EXIT_FAILURE;
    }
    if (!test_real_pattern_zigzag_corners_and_detection()) {
        return EXIT_FAILURE;
    }
    if (!test_vector_icons_hybrid_layout_and_tooltips()) {
        return EXIT_FAILURE;
    }
    if (!test_optional_real_directory()) {
        return EXIT_FAILURE;
    }
    printf("ALL EMBROIDERY STUDIO C23 TESTS PASSED\n");
    return EXIT_SUCCESS;
}
