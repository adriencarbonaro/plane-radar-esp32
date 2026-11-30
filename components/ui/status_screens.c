#include <math.h>
#include <stdio.h>
#include <string.h>

#include "portal.h"
#include "ui_internal.h"

#define LINE_GAP 6

#define SPINNER_DOTS 10
#define SPINNER_RADIUS 113
#define SPINNER_DOT_RADIUS 2
#define SPINNER_STEP_DEG 6.0f
#define SPINNER_FRAME_MS 50
#define CONNECTING_TEXT_PX 14
#define CONNECTING_TEXT_MAX_W 220
#define DEG_TO_RAD 0.01745329252f

typedef struct
{
    const char* text;
    int px;
} text_line_t;

typedef struct
{
    lv_color_t fg;
    const text_line_t* lines;
    size_t count;
} text_block_t;

/** Lines centered on the screen, as one block. */
static void draw_text_block(lv_layer_t* layer, const text_block_t* block)
{
    int total_h = 0;
    for (size_t i = 0; i < block->count; ++i)
    {
        total_h += text_height(block->lines[i].px) + (i > 0 ? LINE_GAP : 0);
    }
    int y = (SCREEN_SIZE - total_h) / 2;
    for (size_t i = 0; i < block->count; ++i)
    {
        const int h = text_height(block->lines[i].px);
        text_draw(layer,
                  block->lines[i].px,
                  block->lines[i].text,
                  block->fg,
                  CENTER_X,
                  y + h / 2,
                  TEXT_MIDDLE_CENTER,
                  NULL);
        y += h + LINE_GAP;
    }
}

static void draw_block(lv_layer_t* layer, void* model)
{
    draw_text_block(layer, model);
}

static lv_obj_t* text_screen(text_block_t* block,
                             const text_line_t* lines,
                             size_t count)
{
    block->fg = COLOR_BLACK;
    block->lines = lines;
    block->count = count;
    return view_create(COLOR_STATUS_YELLOW, draw_block, NULL, block, 0);
}

lv_obj_t* status_portal_create(void)
{
    static const text_line_t lines[] = {
        {"Wi-Fi setup", 17},
        {"1. Join network:", 16},
        {CONFIG_PLANE_RADAR_AP_SSID, 17},
        {"2. Open in browser:", 16},
        {CONFIG_PLANE_RADAR_HOSTNAME ".local", 17},
        {"or " PORTAL_AP_IP, 15},
    };
    static text_block_t block;
    return text_screen(&block, lines, sizeof(lines) / sizeof(lines[0]));
}

lv_obj_t* status_failed_create(void)
{
    static const text_line_t lines[] = {
        {"Could not connect", 17},
        {"Check Wi-Fi password", 15},
        {"and signal strength.", 15},
        {"Hold BOOT 3 sec", 15},
        {"to reset Wi-Fi", 15},
    };
    static text_block_t block;
    return text_screen(&block, lines, sizeof(lines) / sizeof(lines[0]));
}

lv_obj_t* status_reset_create(void)
{
    static const text_line_t lines[] = {
        {"Wi-Fi reset", 17},
        {"Restarting...", 16},
    };
    static text_block_t block;
    return text_screen(&block, lines, sizeof(lines) / sizeof(lines[0]));
}

// --- Connecting -------------------------------------------------------------

typedef struct
{
    char ssid_line[40];
    float head_deg;  // angle of the brightest dot
    text_line_t lines[2];
    text_block_t block;
} connecting_model_t;

static connecting_model_t s_connecting;

static void dot_position(float head_deg, int i, int* x, int* y)
{
    const float a =
        head_deg * DEG_TO_RAD - (float)i * (6.283185307f / SPINNER_DOTS);
    *x = CENTER_X + (int)lroundf(cosf(a) * SPINNER_RADIUS);
    *y = CENTER_Y + (int)lroundf(sinf(a) * SPINNER_RADIUS);
}

static void draw_connecting(lv_layer_t* layer, void* model)
{
    const connecting_model_t* m = model;
    draw_text_block(layer, &m->block);
    for (int i = 0; i < SPINNER_DOTS; ++i)
    {
        int x = 0;
        int y = 0;
        dot_position(m->head_deg, i, &x, &y);
        draw_circle(layer,
                    x,
                    y,
                    SPINNER_DOT_RADIUS,
                    lv_color_make(0, 255 - i * 22, 0));
    }
}

static void invalidate_dots(lv_obj_t* screen, float head_deg)
{
    for (int i = 0; i < SPINNER_DOTS; ++i)
    {
        int x = 0;
        int y = 0;
        dot_position(head_deg, i, &x, &y);
        const lv_area_t area = {
            .x1 = x - SPINNER_DOT_RADIUS - 1,
            .y1 = y - SPINNER_DOT_RADIUS - 1,
            .x2 = x + SPINNER_DOT_RADIUS + 1,
            .y2 = y + SPINNER_DOT_RADIUS + 1,
        };
        lv_obj_invalidate_area(screen, &area);
    }
}

/** Only the dots are redrawn. */
static void on_spinner_frame(lv_timer_t* timer)
{
    lv_obj_t* screen = lv_timer_get_user_data(timer);
    invalidate_dots(screen, s_connecting.head_deg);
    s_connecting.head_deg += SPINNER_STEP_DEG;
    if (s_connecting.head_deg >= 270.0f)
    {
        s_connecting.head_deg -= 360.0f;
    }
    invalidate_dots(screen, s_connecting.head_deg);
}

static void on_connecting_delete(lv_event_t* e)
{
    lv_timer_delete(lv_event_get_user_data(e));
}

/** The SSID on one line: truncated with "..." if wider than the text area. */
static void fit_ssid(const char* ssid, char* out, size_t out_len)
{
    strlcpy(out, ssid, out_len);
    for (size_t n = strlen(ssid);
         n > 0 && text_width(CONNECTING_TEXT_PX, out) > CONNECTING_TEXT_MAX_W;
         --n)
    {
        snprintf(out, out_len, "%.*s...", (int)n - 1, ssid);
    }
}

lv_obj_t* status_connecting_create(const char* ssid)
{
    connecting_model_t* m = &s_connecting;
    fit_ssid(ssid != NULL && ssid[0] != '\0' ? ssid : "network",
             m->ssid_line,
             sizeof(m->ssid_line));
    m->head_deg = -90.0f;  // top
    m->lines[0] = (text_line_t){"Connecting to", CONNECTING_TEXT_PX};
    m->lines[1] = (text_line_t){m->ssid_line, CONNECTING_TEXT_PX};
    m->block = (text_block_t){.fg = COLOR_WHITE, .lines = m->lines, .count = 2};

    lv_obj_t* screen = view_create(COLOR_BLACK, draw_connecting, NULL, m, 0);
    lv_timer_t* timer =
        lv_timer_create(on_spinner_frame, SPINNER_FRAME_MS, screen);
    lv_obj_add_event_cb(screen, on_connecting_delete, LV_EVENT_DELETE, timer);
    return screen;
}
