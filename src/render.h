#ifndef EMBROIDERY_RENDER_H
#define EMBROIDERY_RENDER_H

#include "model.h"
#include "ops.h"

constexpr size_t HOOP_PRESET_COUNT = 9U;
constexpr size_t HOOP_PRESET_OFF = 0U;
constexpr size_t HOOP_PRESET_100X100 = 1U;
constexpr size_t HOOP_PRESET_140X140 = 2U;
constexpr size_t HOOP_PRESET_130X180 = 3U;
constexpr size_t HOOP_PRESET_140X200 = 4U;
constexpr size_t HOOP_PRESET_200X200 = 5U;
constexpr size_t HOOP_PRESET_180X300 = 6U;
constexpr size_t HOOP_PRESET_200X280 = 7U;
constexpr size_t HOOP_PRESET_200X360 = 8U;
constexpr size_t THREAD_THICKNESS_PRESET_COUNT = 3U;
constexpr size_t CANVAS_BG_PRESET_COUNT = 4U;
constexpr int32_t MAX_THREAD_STROKE_PX = 24;
constexpr size_t BLOCK_DEDUP_CAPACITY = 65536U;
constexpr size_t MAX_LIVE_DRAG_PREVIEW_SEGMENTS = 4096U;

static_assert(
    (BLOCK_DEDUP_CAPACITY & (BLOCK_DEDUP_CAPACITY - 1U)) == 0U,
    "Block dedup capacity must be a power of two"
);

typedef enum : uint8_t {
    VIEW_MODE_THREAD = 0U,
    VIEW_MODE_BLOCKS = 1U,
    VIEW_MODE_LINE = 2U
} StitchViewMode;

typedef enum : uint8_t {
    CANVAS_BG_WHITE = 0U,
    CANVAS_BG_LINEN = 1U,
    CANVAS_BG_GRAY = 2U,
    CANVAS_BG_DARK = 3U
} CanvasBgPreset;

typedef struct {
    const char *label;
    int32_t width_units;
    int32_t height_units;
} HoopPreset;

typedef struct {
    uint32_t *pixels;
    int32_t width;
    int32_t height;
    int32_t clip_min_x;
    int32_t clip_min_y;
    int32_t clip_max_x;
    int32_t clip_max_y;
} PixelCanvas;

typedef struct {
    int32_t left;
    int32_t top;
    int32_t width;
    int32_t height;
} RenderViewport;

typedef struct {
    double center_x;
    double center_y;
    double pixels_per_unit;
} CameraView;

typedef struct {
    size_t color_block_index;
    int32_t bucket_x;
    int32_t bucket_y;
    int32_t slash_x0;
    int32_t slash_y0;
    int32_t slash_x1;
    int32_t slash_y1;
    int32_t backslash_x0;
    int32_t backslash_y0;
    int32_t backslash_x1;
    int32_t backslash_y1;
    int32_t cross_x;
    int32_t cross_y;
    int32_t cross_span;
    uint8_t has_slash;
    uint8_t has_backslash;
    uint8_t is_verified_cross;
    uint8_t visual_flags;
    uint32_t generation;
} BlockDedupSlot;

typedef struct {
    BlockDedupSlot *slots;
    uint32_t generation;
} BlockDedupTable;

typedef struct {
    RenderViewport viewport;
    CameraView camera;
    CrossGridInfo grid;
    StitchViewMode view_mode;
    CanvasBgPreset canvas_bg;
    size_t thread_thickness_index;
    bool show_jumps;
    bool show_locks;
    bool draw_overlays;
    bool dim_selection;
    int32_t world_offset_x;
    int32_t world_offset_y;
    const uint8_t *keep_preview_mask;
    size_t keep_preview_mask_length;
    const uint8_t *selection_mask;
    size_t selection_mask_length;
    const uint8_t *hover_mask;
    size_t hover_mask_length;
    size_t maximum_stitches_to_draw;
    BlockDedupTable *block_dedup;
} DesignRenderParams;

typedef struct {
    PixelCanvas buffer;
    int32_t viewport_width;
    int32_t viewport_height;
    uint64_t design_revision;
    uint64_t view_revision;
    uint64_t mask_revision;
    bool valid;
    const uint32_t *last_target_pixels;
    int32_t last_target_width;
    int32_t last_target_height;
    int32_t last_viewport_left;
    int32_t last_viewport_top;
    uint64_t last_ui_signature;
    uint64_t last_overlay_signature;
    bool has_last_overlay_signature;
    bool last_modal_was_open;
    bool last_had_start_screen;
    bool last_had_tooltip;
    bool has_prev_overlay;
    int32_t prev_overlay_min_x;
    int32_t prev_overlay_min_y;
    int32_t prev_overlay_max_x;
    int32_t prev_overlay_max_y;
    bool has_dirty_rect;
    int32_t dirty_min_x;
    int32_t dirty_min_y;
    int32_t dirty_max_x;
    int32_t dirty_max_y;
} StitchLayerCache;

extern const HoopPreset standard_hoop_presets[HOOP_PRESET_COUNT];
extern const double thread_thickness_units[THREAD_THICKNESS_PRESET_COUNT];
extern const char *const thread_thickness_labels[THREAD_THICKNESS_PRESET_COUNT];
extern const RgbColor canvas_bg_preset_colors[CANVAS_BG_PRESET_COUNT];
extern const char *const canvas_bg_preset_labels[CANVAS_BG_PRESET_COUNT];

uint32_t get_canvas_bg_packed_color(CanvasBgPreset preset);

bool init_pixel_canvas(PixelCanvas *canvas, int32_t width, int32_t height);
void free_pixel_canvas(PixelCanvas *canvas);
bool init_block_dedup_table(BlockDedupTable *table);
void free_block_dedup_table(BlockDedupTable *table);
void init_stitch_layer_cache(StitchLayerCache *cache);
void free_stitch_layer_cache(StitchLayerCache *cache);
void invalidate_stitch_layer_cache(StitchLayerCache *cache);

uint32_t pack_rgb_pixel(uint8_t red, uint8_t green, uint8_t blue);
uint32_t compute_rgb_luminance(RgbColor color);
void compute_thread_colors(
    RgbColor base_rgb,
    bool dimmed,
    uint32_t *core_color_out,
    uint32_t *outline_color_out
);
int32_t compute_thread_stroke_px(size_t thread_thickness_index, double pixels_per_unit);

void reset_canvas_clip(PixelCanvas *canvas);
void put_pixel_clipped(
    PixelCanvas *canvas,
    int32_t pixel_x,
    int32_t pixel_y,
    uint32_t packed_color
);
void blend_pixel_clipped(
    PixelCanvas *canvas,
    int32_t pixel_x,
    int32_t pixel_y,
    uint8_t red,
    uint8_t green,
    uint8_t blue,
    uint8_t alpha
);
void draw_filled_rectangle(
    PixelCanvas *canvas,
    int32_t rectangle_x,
    int32_t rectangle_y,
    int32_t rectangle_width,
    int32_t rectangle_height,
    uint32_t packed_color
);
void draw_blended_rectangle(
    PixelCanvas *canvas,
    int32_t rectangle_x,
    int32_t rectangle_y,
    int32_t rectangle_width,
    int32_t rectangle_height,
    uint8_t red,
    uint8_t green,
    uint8_t blue,
    uint8_t alpha
);
void draw_line_clipped(
    PixelCanvas *canvas,
    int32_t start_x,
    int32_t start_y,
    int32_t end_x,
    int32_t end_y,
    uint32_t packed_color,
    int32_t dash_period
);
void draw_thick_line_clipped(
    PixelCanvas *canvas,
    int32_t start_x,
    int32_t start_y,
    int32_t end_x,
    int32_t end_y,
    uint32_t packed_color
);
void draw_rectangle_outline(
    PixelCanvas *canvas,
    int32_t rectangle_x,
    int32_t rectangle_y,
    int32_t rectangle_width,
    int32_t rectangle_height,
    uint32_t packed_color,
    int32_t dash_period
);
void draw_thread_capsule_clipped(
    PixelCanvas *canvas,
    int32_t start_x,
    int32_t start_y,
    int32_t end_x,
    int32_t end_y,
    int32_t stroke_px,
    uint32_t core_color,
    uint32_t outline_color
);

int32_t viewport_world_to_screen_x(RenderViewport viewport, CameraView camera, int32_t world_x);
int32_t viewport_world_to_screen_y(RenderViewport viewport, CameraView camera, int32_t world_y);
int32_t viewport_screen_to_world_x(RenderViewport viewport, CameraView camera, int32_t screen_x);
int32_t viewport_screen_to_world_y(RenderViewport viewport, CameraView camera, int32_t screen_y);

bool get_hoop_dimensions(
    size_t hoop_preset_index,
    bool hoop_rotated,
    int32_t *width_units_out,
    int32_t *height_units_out
);
bool design_exceeds_hoop(
    const StitchDesign *design,
    size_t hoop_preset_index,
    bool hoop_rotated
);
bool compute_hoop_overflow_units(
    const StitchDesign *design,
    size_t hoop_preset_index,
    bool hoop_rotated,
    int32_t *overflow_x_out,
    int32_t *overflow_y_out
);

void draw_cross_grid_background_for_bg(
    PixelCanvas *canvas,
    RenderViewport viewport,
    CameraView camera,
    CrossGridInfo grid,
    bool show_grid,
    CanvasBgPreset canvas_bg
);
void draw_cross_grid_background(
    PixelCanvas *canvas,
    RenderViewport viewport,
    CameraView camera,
    CrossGridInfo grid,
    bool show_grid
);
void draw_hoop_overlay_for_bg(
    PixelCanvas *canvas,
    RenderViewport viewport,
    CameraView camera,
    const StitchDesign *design,
    size_t hoop_preset_index,
    bool hoop_rotated,
    CanvasBgPreset canvas_bg
);
void draw_hoop_overlay(
    PixelCanvas *canvas,
    RenderViewport viewport,
    CameraView camera,
    const StitchDesign *design,
    size_t hoop_preset_index,
    bool hoop_rotated
);
void render_design_chains(
    PixelCanvas *canvas,
    const StitchDesign *design,
    const DesignRenderParams *params
);
bool ensure_stitch_layer_cache(
    StitchLayerCache *cache,
    const StitchDesign *design,
    const DesignRenderParams *params,
    uint64_t design_revision,
    uint64_t view_revision,
    uint64_t mask_revision,
    bool show_grid,
    size_t hoop_preset_index,
    bool hoop_rotated,
    bool *rebuilt_out
);
void blit_stitch_layer_cache(
    PixelCanvas *destination,
    const StitchLayerCache *cache,
    RenderViewport viewport
);
void blit_stitch_layer_cache_rect(
    PixelCanvas *destination,
    const StitchLayerCache *cache,
    RenderViewport viewport,
    int32_t screen_min_x,
    int32_t screen_min_y,
    int32_t screen_max_x,
    int32_t screen_max_y
);
void render_chain_subset_overlay(
    PixelCanvas *canvas,
    const StitchDesign *design,
    const DesignRenderParams *params,
    const size_t *chain_indices,
    size_t chain_count,
    uint8_t visual_flags,
    int32_t *bounds_min_x_out,
    int32_t *bounds_min_y_out,
    int32_t *bounds_max_x_out,
    int32_t *bounds_max_y_out
);
void render_segment_spans_overlay(
    PixelCanvas *canvas,
    const StitchDesign *design,
    const DesignRenderParams *params,
    const DragSegmentSpan *spans,
    size_t span_count,
    size_t total_selected_segments,
    uint8_t visual_flags,
    int32_t *bounds_min_x_out,
    int32_t *bounds_min_y_out,
    int32_t *bounds_max_x_out,
    int32_t *bounds_max_y_out
);

#endif
