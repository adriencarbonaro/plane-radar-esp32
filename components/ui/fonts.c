#include "ui_internal.h"

LV_FONT_DECLARE(noto_sans_bold_10)
LV_FONT_DECLARE(noto_sans_bold_11)
LV_FONT_DECLARE(noto_sans_bold_12)
LV_FONT_DECLARE(noto_sans_bold_13)
LV_FONT_DECLARE(noto_sans_bold_14)
LV_FONT_DECLARE(noto_sans_bold_15)
LV_FONT_DECLARE(noto_sans_bold_16)
LV_FONT_DECLARE(noto_sans_bold_17)
LV_FONT_DECLARE(noto_sans_bold_18)
LV_FONT_DECLARE(noto_sans_bold_20)
LV_FONT_DECLARE(noto_sans_bold_22)
LV_FONT_DECLARE(noto_sans_bold_24)

/** Noto Sans Bold, as the VLW font of the C++ version (scripts/build_fonts.py).
 *  Ascending sizes. */
static const struct
{
    int px;
    const lv_font_t* font;
} s_fonts[] = {
    {10, &noto_sans_bold_10},
    {11, &noto_sans_bold_11},
    {12, &noto_sans_bold_12},
    {13, &noto_sans_bold_13},
    {14, &noto_sans_bold_14},
    {15, &noto_sans_bold_15},
    {16, &noto_sans_bold_16},
    {17, &noto_sans_bold_17},
    {18, &noto_sans_bold_18},
    {20, &noto_sans_bold_20},
    {22, &noto_sans_bold_22},
    {24, &noto_sans_bold_24},
};
#define FONT_COUNT (sizeof(s_fonts) / sizeof(s_fonts[0]))

static size_t font_index(int px)
{
    size_t i = 0;
    while (i + 1 < FONT_COUNT && s_fonts[i + 1].px <= px)
    {
        ++i;
    }
    return i;
}

const lv_font_t* font_get(int px) { return s_fonts[font_index(px)].font; }

int font_size(int px) { return s_fonts[font_index(px)].px; }

int font_smaller(int px)
{
    const size_t i = font_index(px);
    return i > 0 && s_fonts[i].px <= px ? s_fonts[i - 1].px : 0;
}

int text_height(int px) { return (font_size(px) * 16 + 7) / 15; }

/** Baseline below the top of the line, as in the VLW font (12/15 em). */
static int text_baseline(int px) { return (font_size(px) * 12 + 7) / 15; }

int text_width(int px, const char* text)
{
    const lv_font_t* font = font_get(px);
    int w = 0;
    for (const char* p = text; *p != '\0'; ++p)
    {
        w += lv_font_get_glyph_width(font, (uint8_t)p[0], (uint8_t)p[1]);
    }
    return w;
}

void text_draw(lv_layer_t* layer,
               int px,
               const char* text,
               lv_color_t color,
               int x,
               int y,
               text_anchor_t anchor,
               const lv_color_t* bg)
{
    if (text == NULL || text[0] == '\0')
    {
        return;
    }
    const lv_font_t* font = font_get(px);
    const int w = text_width(px, text);
    const int h = text_height(px);
    const int col = anchor % 3;
    const int row = anchor / 3;
    const int left = col == 0 ? x : (col == 1 ? x - w / 2 : x - w);
    const int top = row == 0 ? y : (row == 1 ? y - h / 2 : y - h);
    if (bg != NULL)
    {
        draw_fill(layer, left, top, w, h, *bg);
    }

    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.text = text;
    dsc.text_local = 1;  // copied: `text` may live on the stack
    dsc.font = font;
    dsc.color = color;
    dsc.flag = LV_TEXT_FLAG_EXPAND;
    // LVGL puts the baseline (line_height - base_line) below the top.
    const int y1 =
        top + text_baseline(px) - (font->line_height - font->base_line);
    const lv_area_t coords = {
        .x1 = left,
        .y1 = y1,
        .x2 = left + w,
        .y2 = y1 + font->line_height - 1,
    };
    lv_draw_label(layer, &dsc, &coords);
}

void draw_fill(lv_layer_t* layer, int x, int y, int w, int h, lv_color_t color)
{
    lv_draw_fill_dsc_t dsc;
    lv_draw_fill_dsc_init(&dsc);
    dsc.color = color;
    dsc.opa = LV_OPA_COVER;
    const lv_area_t area = {.x1 = x, .y1 = y, .x2 = x + w - 1, .y2 = y + h - 1};
    lv_draw_fill(layer, &dsc, &area);
}

void draw_circle(lv_layer_t* layer, int cx, int cy, int r, lv_color_t color)
{
    lv_draw_fill_dsc_t dsc;
    lv_draw_fill_dsc_init(&dsc);
    dsc.color = color;
    dsc.opa = LV_OPA_COVER;
    dsc.radius = LV_RADIUS_CIRCLE;
    const lv_area_t area = {.x1 = cx - r,
                            .y1 = cy - r,
                            .x2 = cx + r,
                            .y2 = cy + r};
    lv_draw_fill(layer, &dsc, &area);
}

void draw_ring(lv_layer_t* layer,
               int cx,
               int cy,
               int r,
               int width,
               lv_color_t color)
{
    lv_draw_arc_dsc_t dsc;
    lv_draw_arc_dsc_init(&dsc);
    dsc.color = color;
    dsc.opa = LV_OPA_COVER;
    dsc.width = width;  // inward from the radius
    dsc.start_angle = 0;
    dsc.end_angle = 360;
    dsc.center.x = cx;
    dsc.center.y = cy;
    dsc.radius = (uint16_t)r;
    lv_draw_arc(layer, &dsc);
}

void draw_line(lv_layer_t* layer,
               int x0,
               int y0,
               int x1,
               int y1,
               int width,
               lv_color_t color)
{
    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.p1.x = x0;
    dsc.p1.y = y0;
    dsc.p2.x = x1;
    dsc.p2.y = y1;
    dsc.color = color;
    dsc.opa = LV_OPA_COVER;
    dsc.width = width;
    dsc.round_start = 1;
    dsc.round_end = 1;
    lv_draw_line(layer, &dsc);
}

void draw_triangle(lv_layer_t* layer, const lv_point_t p[3], lv_color_t color)
{
    lv_draw_triangle_dsc_t dsc;
    lv_draw_triangle_dsc_init(&dsc);
    for (int i = 0; i < 3; ++i)
    {
        dsc.p[i].x = p[i].x;
        dsc.p[i].y = p[i].y;
    }
    dsc.color = color;
    dsc.opa = LV_OPA_COVER;
    lv_draw_triangle(layer, &dsc);
}
