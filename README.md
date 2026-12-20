# embroidery-studio

Lightweight, native C23 + SDL3 cross-stitch embroidery editor for Linux.

![Embroidery Studio](assets/screenshot.png)

Runs natively on Wayland and X11 with HiDPI scaling, a fast cached software framebuffer (dirty-rect incremental updates), crisp FreeType2 antialiased typography (Latin + Ukrainian Cyrillic with automatic built-in 8×8 fallback), native system file dialogs, drag-and-drop support, and zero heavy GUI toolkit dependencies.

## Features

- **Multi-format import:** `.jef`, `.jef+`, `.pes`, `.pec`, `.dst` (`.jef+` is selectable via `All files` in the system dialog, drag-and-drop, or CLI)
- **Full Janome & Brother export (`.jef` and `.pes`):**
  - `.jef` (Janome): standard 79-color JEF thread palette, automatic jump routing, tie-off lock stitches on cut chain boundaries
  - `.pes` (Brother): `#PES0001` (`CEmbOne` + `CSewSeg`) with complete `PEC` stitch stream, jumps/trims, 64-color Brother thread palette mapping, and `48×38` 1-bit monochrome LCD preview thumbnails (composite + per-color)
  - Atomic file writes (`<target>.tmp.<pid>` + `fflush` + `fsync` + `rename` in the destination directory) for safe USB flash drive saving, plus a gentle status-bar note if a saved filename contains Cyrillic characters or spaces
- **Automatic cross-stitch profile & route detection:** on load, detects cell pitch (`1.0–5.0 mm`), grid origin phase, actual thread thickness (`1x–8x` passes, tolerant to coordinate jitter and split half-diagonals), top diagonal direction (`\` vs `/`), construction style (`Edge`, `Center`, `Layered`), and routing mode (`Row` Danish vs `Zig` zigzag `/\/\/\/`), with manual controls in the right panel and direct template cloning via `Pick` (`Sampled`); new blank designs default to `1.8 mm`, `3x`, `Edge`, `Zig` (empirical Janome/Brother corpus optimum)
- **Three visual stitch modes & four canvas backgrounds:**
  - `Thread` (default): zoom-scaled rounded thread capsules with 1px shading (`0.35`, `0.45`, `0.60 mm`) and automatic dark/light rim contrast
  - `Blocks`: real 2D `/`×`\` intersection-verified cross-stitch chart squares (jitter-tolerant for real `.jef`/`.pes` files) with ≥1 px cell gaps and contour overlay drawn only for true non-cross stitches
  - `Line`: fast 1px technical stitch-path preview
  - Canvas background presets (`B`): `White`, `Linen`, `Gray`, `Dark` with adaptive grid, hoop, and thread contrast
- **Compact split-layout monochrome interface with embedded Lucide icons:**
  - Pure neutral dark graphite palette (`R = G = B`) with light-gray active highlights and uniform `28×28 px` icon buttons (`1x` and HiDPI `2x`, 50 pre-baked glyphs from an embedded Lucide v1.84.0 subset via FreeType2)
  - Single-row `38 px` top bar with 12 square icon buttons (`Open`, `Merge`, `Save`, `SaveAs`, `Strip`, `Undo`, `Redo`, `View`, `Canvas Bg`, `Fit`, `Drop`, `Panel`) and `*` unsaved-changes indicator
  - Narrow `40 px` left tool rail with 15 square icon buttons and zero-alloc hover tooltips showing full names & shortcuts (mirrored in the status bar)
  - Collapsible `268 px` right panel (`Tab`) on an 8-column `28 px` grid with parameter controls, an 8-icon action/toggle row, and a scrollable color block list with `24×24 px` mini-icons (**Right-Click** on a color row toggles **Solo** visibility)
  - Live drag dimensions badge (in mm and crosses), bottom stitch simulator (`0–100%`), and unsaved-changes guard on `Open` / `Quit`
- **Native system file dialogs:** `Open`, `Merge`, and `Save As` use SDL3 native file dialogs (XDG Desktop Portal on Linux), plus drag-and-drop and CLI loading
- **Cross-stitch editing tools:**
  - `Sel Elem`: connected-component or marquee-area selection, live mouse drag (grid-snapped by default, `Alt`/`Ctrl` for free `0.1 mm` shift, `Shift` for axis lock), arrow-key precision nudge, recolor, and locked delete
  - `Sel X`: single-cross click or rectangle area selection, live mouse drag of selected crosses, arrow-key nudge, and locked deletion
  - `Draw X`: click-and-drag or click-by-click cross painting either from a `Sampled` cell stitch template cloned via `Pick` (replaying exact relative stitches and multi-visit forward/return sweeps) or synthetically (`1x–8x`, `Top:\`/`/`, `Edge`/`Center`/`Layered`) in either `Row` Danish (`/////` + `\\\\\`) or `Zig` zigzag (`/\/\/\/` + `\/\/\/\` with 90°-corner-continuous 2D paths, zero intra-row edges, and native zero-visible-edge `Center` routing)
  - `Strip`: built-in repeating border/strip pattern designer using the active `Row` or `Zig` cross router (`Insert` onto canvas or export directly to `.jef`/`.pes`)
  - `Optimize Route` (`O`): re-routes selected cross-stitch areas (or the entire design when nothing is selected) into clean `Row` Danish or `Zig` zigzag chains with zero inter-cross jumps/trims while preserving backstitch/non-cross elements and full Undo/Redo
  - `Crop` & `Cut`: exact midpoint + atomic cross-cluster cropping and cutout with live dimmed preview
  - `Split V` / `Split H`: split large designs vertically or horizontally for multi-hoop stitching
  - `Clone` & `Merge`: clone regions or drop/merge external `.jef`/`.pes`/`.pec`/`.dst` fragments snapped to grid (hold `Alt`/`Ctrl` for free placement)
- **Safe proportional scaling & `Fit to Hoop`:**
  - `Scale` dialog (`S`) scales proportionally by percentage (`%`) or target `Width` / `Height` in millimeters with live result & hoop-fit preview
  - One-click `FitHoop` (`Shift+F`) scales and centers the design inside the active hoop with a `5.0 mm` safety margin per side
  - Embroidery-safe geometry pipeline: quantizes cross-stitch pitch to exact integer grid steps so cross diagonals never skew, filters dangerous interior micro-stitches (`< 0.5 mm`), subdivides stitches exceeding `12.0 mm` (safe limit for Janome & Brother), and preserves crisp `0.4 mm` tie-in/tie-off lock stitches
- **Standard Brother & Janome hoop overlays & overflow alerts:** `100x100 mm`, `140x140 mm`, `130x180 mm`, `140x200 mm`, `200x200 mm`, `180x300 mm`, `200x280 mm`, `200x360 mm` with 90° rotation, bold red hoop corner brackets, danger-highlighted `Hoop`/`FitHoop` controls, and exact `+mm` out-of-hoop overflow badge

## Supported Formats

| Format | Ecosystem | Import | Export | Notes |
| --- | --- | :---: | :---: | --- |
| `.jef` | Janome | Yes | Yes | 79-color JEF palette, automatic jumps, cut-boundary lock stitches |
| `.pes` | Brother / Baby Lock | Yes | Yes | `#PES0001` + `PEC`, jumps/trims, 64-color Brother palette, `48×38` LCD previews |
| `.jef+` | Janome | Yes | — | Read-only import (`Save` opens `Save As` to export `.jef` or `.pes`) |
| `.pec` | Brother | Yes | — | Read-only import (`Save` opens `Save As` to export `.jef` or `.pes`) |
| `.dst` | Tajima (universal) | Yes | — | Read-only import (`Save` opens `Save As` to export `.jef` or `.pes`) |

## Requirements

- C23 compiler (`gcc >= 14` or `clang >= 19`)
- `sdl3` development package (`pkg-config --cflags --libs sdl3`)
- `freetype2` development package (`pkg-config --cflags --libs freetype2`)
- Standard C/POSIX library and `libm`
- Optional: set `EMBROIDERY_FONT=/path/to/font.ttf` to override the automatic system UI sans-serif font discovery (falls back automatically to the built-in 8×8 font if no system TTF is available)
- Optional development tools: `clang-tidy` (for `make lint`), `clang` with libFuzzer (for `make fuzz`)

## Build, Test, and Install

```bash
# Build optimized release binary
make

# Run C23 core, layout, dialog-filter, and regression tests under ASan + UBSan + LSan
make test

# Optional: also verify real embroidery files from a local directory
EMB_TEST_DIR=/path/to/designs make test

# Run clang-tidy static analysis across all C23 modules
make lint

# Run 200k+ stitch headless rendering and hover benchmark (with allocation tracking)
make bench

# Run libFuzzer harnesses on .jef, .pes, .pec, and .dst binary parsers
make fuzz

# Install binary to ~/.local/bin and .desktop entry to ~/.local/share/applications
make install
```

Custom installation prefix:

```bash
make install PREFIX=/usr/local
```

Launch from terminal or file manager:

```bash
embroidery-studio [design.jef]
```

## Tools & View Modes

| Mode / Tool | Description |
| --- | --- |
| `View:Thread` | Thick rounded thread capsules scaled by zoom (`0.35` / `0.45` / `0.60 mm`) |
| `View:Blocks` | Crisp embroidery chart squares (deduplicated passes + backstitch contours) |
| `View:Line` | Fast 1-pixel stitch line view |
| `Elem` (`Sel Elem`) | Select connected element or drag box, move via mouse drag / arrows, recolor, or delete |
| `SelX` (`Sel X`) | Select individual crosses or rectangular area, drag selected crosses, recolor, or delete |
| `Draw` (`Draw X`) | Paint crosses using `Sampled` cell stitch clone or active synthetic profile (`1x..8x`, `Top`, `Style`, `Row`/`Zig`) |
| `Strip` | Open repeating ornamental strip builder (`Insert`, `SaveAs`) |
| `Crop` / `Cut` | Keep only inside box (`Crop`) or cut out inside box (`Cut`) with live preview |
| `SplV` / `SplH` | Split design into two valid `.jef` or `.pes` files along vertical or horizontal line |
| `Clon` (`Clone`) | Copy boxed region into a movable grid-snapped fragment |
| `Pick` | Eyedropper to copy color block, synthetic profile, and exact real `Sampled` stitch template from clicked cell |

## Keyboard Shortcuts & Mouse Controls

| Input | Action |
| --- | --- |
| `Tab` | Collapse / expand right `Props + Colors` panel |
| `Right-Click` (color row) | Toggle **Solo** visibility for a color block (right-click again to restore all) |
| `T` | Cycle view mode (`Thread` → `Blocks` → `Line`) |
| `B` | Cycle canvas background (`White` → `Linen` → `Gray` → `Dark`) |
| `K` | Cycle thread thickness (`0.35` → `0.45` → `0.60 mm`) |
| `P` | Cycle cross pass count (`1x`..`8x`) |
| `X` / `D` / `Z` | Toggle top diagonal (`\` vs `/`) / cycle cross style (or exit `Sampled`) / toggle `Row` (Danish) vs `Zig` (zigzag `/\/\/\/`) |
| `O` | Optimize cross-stitch route into active `Row` or `Zig` mode (selected area or whole design) |
| `[` / `]` | Decrease / increase grid pitch (`0.1 mm`) |
| `1` / `2` / `3` | `Sel Elem` / `Sel X` / `Draw X` |
| `4` / `5` | `Crop` / `Cut` |
| `6` / `7` | `Split V` / `Split H` |
| `8` / `9` | `Clone` / `Pick` |
| `Enter` | Apply active `Crop` / `Cut` / `Split` or place floating fragment (`Shift+Enter` to keep stamping) |
| `Delete` / `Backspace` | Delete selected crosses / element |
| `Drag selected` (`Sel Elem` / `Sel X`) | Live zero-alloc move snapped to cross grid (`Alt`/`Ctrl` = free `0.1 mm` shift, `Shift` = lock X/Y axis, `Esc`/RMB = cancel) |
| `Arrow keys` | Nudge selection or floating fragment by 1 grid pitch (`Shift+Arrows` = 5 pitches, `Alt`/`Ctrl+Arrows` = free `0.1 mm` step; `Shift+Arrows` with no selection shifts design center) |
| `S` / `Shift+F` | Open proportional **Scale** modal (`%` / `mm`) / one-click **Fit to Hoop** (`5 mm` safe margin) |
| `R` / `H` / `V` / `C` | Rotate 90° / Flip X / Flip Y / Center design |
| `G` / `J` / `L` | Toggle Grid / Jumps / Locks |
| `F` | Fit design to viewport |
| `Space + Drag` / `Middle Drag` | Pan canvas (`Mouse Wheel` to zoom, or scroll color list over right panel) |
| `Ctrl+O` / `Ctrl+M` | Open / Merge embroidery file (native dialog) |
| `Ctrl+S` / `Ctrl+Shift+S` | Save (current `.jef`/`.pes`, or opens `Save As` for read-only/new) / `Save As` (`.jef` / `.pes`) |
| `Ctrl+Z` / `Ctrl+Shift+Z` (`Ctrl+Y`) | Undo / Redo |
| `Esc` | Cancel placement, close modal, or clear selection |
| `Ctrl+Q` | Quit (with unsaved-changes guard) |

## License

MIT — see [LICENSE](LICENSE).

UI icons are derived from [Lucide](https://lucide.dev) (ISC License).
