#pragma once

/** Shared by the files of the ui component; not part of its API. */

#include <lvgl.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "flights.h"
#include "settings.h"

// --- Geometry (round 240x240 screen) ---------------------------------------

#define SCREEN_SIZE 240
#define CENTER_X (SCREEN_SIZE / 2)
#define CENTER_Y (SCREEN_SIZE / 2)

/** Outermost grid ring (inside the edge labels). */
#define GRID_OUTER_RADIUS 107
#define RING_COUNT 4
/** Ring 3 carries the range label: outer ring = ring 3 * 4/3. */
#define RING3_TO_OUTER (4.0f / 3.0f)
#define GRID_STROKE_WIDTH 2
#define CENTER_DOT_RADIUS 2

/** N: offset from the top edge (negative = up). S: from the bottom edge. */
#define CARDINAL_NORTH_OFFSET_Y (-1)
#define CARDINAL_SOUTH_OFFSET_Y 3
/** Gap between the range label and the outer ring, on the east spoke. */
#define SCALE_GAP_FROM_OUTER_RING 6

/** Aircraft symbol (heading triangle). */
#define AIRCRAFT_NOSE_LEN_PX 8
#define AIRCRAFT_TAIL_LEN_PX 3
#define AIRCRAFT_TAIL_HALF_PX 4
/** Speed vector: distance covered in this time at the ground speed, drawn at a
 *  fixed scale (not the range): reference outer radius, then shortened. */
#define AIRCRAFT_TRACK_HORIZON_S 60.0f
#define AIRCRAFT_TRACK_REF_OUTER_KM 13.3f
#define AIRCRAFT_TRACK_LENGTH_SCALE (1.5f / 5.0f)
#define AIRCRAFT_SPEED_LINE_MIN_PX 2
#define AIRCRAFT_TRACK_LINE_WIDTH 2
/** Gap between the symbol and its tag. */
#define AIRCRAFT_LABEL_GAP_PX 1
/** The symbol stays inside the outer ring by at least this. */
#define AIRCRAFT_INSIDE_RING_INSET_PX \
    (AIRCRAFT_NOSE_LEN_PX + AIRCRAFT_TAIL_HALF_PX + 1)
/** Aircraft beyond the outer ring: dot on the screen rim, in their direction.
 */
#define BEYOND_RING_DOT_RADIUS_PX 4
#define BEYOND_RING_SCREEN_MARGIN_PX 2

#define RUNWAY_LINE_WIDTH 2
#define RUNWAY_LABEL_GAP_PX 3
#define MAX_AIRPORT_LABELS 32

/** Font sizes (px) of the radar labels. */
#define FONT_CARDINAL 13
#define FONT_SCALE 10
#define FONT_TAG 12
#define FONT_RUNWAY 13

/** Redraw period of the radar and plane views: aircraft are dead-reckoned
 *  along their track between fetches, so they move smoothly. */
#define VIEW_REFRESH_MS 250

// --- Palette ----------------------------------------------------------------

#define COLOR_BACKGROUND lv_color_make(4, 10, 28)
#define COLOR_GRID lv_color_make(16, 100, 32)
#define COLOR_LABEL lv_color_make(255, 255, 255)
#define COLOR_CENTER lv_color_make(255, 255, 255)
#define COLOR_TRACK_VECTOR lv_color_make(255, 0, 255)
#define COLOR_TAG_TYPE lv_color_make(255, 200, 0)
#define COLOR_TAG_ALTITUDE lv_color_make(90, 200, 255)
#define COLOR_RUNWAY lv_color_make(56, 150, 170)
#define COLOR_RUNWAY_LABEL lv_color_make(110, 210, 230)
#define COLOR_STATUS_YELLOW lv_color_make(255, 255, 0)
#define COLOR_BLACK lv_color_make(0, 0, 0)
#define COLOR_WHITE lv_color_make(255, 255, 255)

/** Red aircraft and plane view arrow. With the panel in RGB order (see the
 *  display's BGR option), red and blue are swapped, as in the C++ version. */
#if CONFIG_PLANE_RADAR_DISPLAY_BGR
#define COLOR_AIRCRAFT lv_color_make(255, 0, 0)
#define COLOR_ARROW lv_color_make(255, 60, 60)
#else
#define COLOR_AIRCRAFT lv_color_make(0, 0, 255)
#define COLOR_ARROW lv_color_make(60, 60, 255)
#endif

// --- Text (fonts.c) ---------------------------------------------------------

/** Anchor of a text box, like LovyanGFX text datums. */
typedef enum
{
    TEXT_TOP_LEFT,
    TEXT_TOP_CENTER,
    TEXT_TOP_RIGHT,
    TEXT_MIDDLE_LEFT,
    TEXT_MIDDLE_CENTER,
    TEXT_MIDDLE_RIGHT,
    TEXT_BOTTOM_LEFT,
    TEXT_BOTTOM_CENTER,
    TEXT_BOTTOM_RIGHT,
} text_anchor_t;

/** Font of the nearest available size at or below `px`. */
const lv_font_t* font_get(int px);
/** Available size closest to `px` from below (the size font_get() uses). */
int font_size(int px);
/** Next smaller available size, 0 if none. */
int font_smaller(int px);

/**
 * Height of a text line: the layouts come from the C++ version, which used a
 * 15 px VLW font with 16 px lines and its baseline 12 px from the top.
 */
int text_height(int px);
int text_width(int px, const char* text);

/**
 * Draws `text` with its box anchored at (x, y). The box is filled with `bg`
 * first when it is not NULL.
 */
void text_draw(lv_layer_t* layer,
               int px,
               const char* text,
               lv_color_t color,
               int x,
               int y,
               text_anchor_t anchor,
               const lv_color_t* bg);

// --- Drawing primitives (fonts.c) -------------------------------------------

void draw_fill(lv_layer_t* layer, int x, int y, int w, int h, lv_color_t color);
void draw_circle(lv_layer_t* layer, int cx, int cy, int r, lv_color_t color);
void draw_ring(lv_layer_t* layer,
               int cx,
               int cy,
               int r,
               int width,
               lv_color_t color);
void draw_line(lv_layer_t* layer,
               int x0,
               int y0,
               int x1,
               int y1,
               int width,
               lv_color_t color);
void draw_triangle(lv_layer_t* layer, const lv_point_t p[3], lv_color_t color);

// --- Radar geometry (geo.c) -------------------------------------------------

/** Radius of the outer ring (km) for the current range. */
float geo_outer_km(const settings_t* s);
/** Aircraft are fetched up to the screen rim, for the rim dots. */
float geo_fetch_radius_km(const settings_t* s);
/** km east (dx) and north (dy) of the radar center; flat, 1 deg = 111 km. */
void geo_offset_km(const settings_t* s,
                   float lat,
                   float lon,
                   float* dx_km,
                   float* dy_km,
                   float* dist_km);
/** Position dead-reckoned along the track since the fix was measured. */
void geo_extrapolate(const aircraft_t* plane,
                     int64_t fetched_us,
                     int64_t now_us,
                     float* lat,
                     float* lon);
/** Offset from the center (km) to screen coordinates, north up. */
void geo_to_screen(float outer_km, float dx_km, float dy_km, int* x, int* y);
int geo_dist_sq_from_center(int x, int y);
/** Moves (x1, y1) back along the segment from (x0, y0) inside the outer ring.
 */
void geo_clip_to_outer_ring(int x0, int y0, int* x1, int* y1);

// --- Views ------------------------------------------------------------------

/** Each returns a new screen; its timers go away with it. */
lv_obj_t* status_portal_create(void);
lv_obj_t* status_failed_create(void);
lv_obj_t* status_reset_create(void);
lv_obj_t* status_connecting_create(const char* ssid);
lv_obj_t* radar_view_create(void);
lv_obj_t* plane_view_create(void);
lv_obj_t* blank_screen_create(void);

/** Recomputes the radar or plane view now (settings changed). */
void view_refresh(lv_obj_t* screen);

/** Draw callback and data of a view screen (view.c). */
typedef void (*view_draw_fn)(lv_layer_t* layer, void* model);
typedef void (*view_update_fn)(void* model);

/**
 * Screen filled with `bg`, then drawn by `draw` from `model`. With `update`,
 * the model is computed at once and every `period_ms`, and the screen redrawn
 * each time.
 */
lv_obj_t* view_create(lv_color_t bg,
                      view_draw_fn draw,
                      view_update_fn update,
                      void* model,
                      uint32_t period_ms);
