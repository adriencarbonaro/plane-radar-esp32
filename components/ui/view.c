#include "ui_internal.h"

typedef struct
{
    view_draw_fn draw;
    view_update_fn update;
    void* model;
    lv_timer_t* timer;
} view_t;

static void on_draw(lv_event_t* e)
{
    const view_t* v = lv_event_get_user_data(e);
    v->draw(lv_event_get_layer(e), v->model);
}

static void on_delete(lv_event_t* e)
{
    view_t* v = lv_event_get_user_data(e);
    if (v->timer != NULL)
    {
        lv_timer_delete(v->timer);
    }
    lv_free(v);
}

static void on_timer(lv_timer_t* timer)
{
    view_refresh(lv_timer_get_user_data(timer));
}

lv_obj_t* view_create(lv_color_t bg,
                      view_draw_fn draw,
                      view_update_fn update,
                      void* model,
                      uint32_t period_ms)
{
    view_t* v = lv_malloc(sizeof(view_t));
    LV_ASSERT_MALLOC(v);
    *v = (view_t){.draw = draw, .update = update, .model = model};

    lv_obj_t* screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(screen);  // no theme: plain opaque background
    lv_obj_set_scrollable(screen, false);
    lv_obj_set_style_bg_color(screen, bg, 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_user_data(screen, v);
    lv_obj_add_event_cb(screen, on_draw, LV_EVENT_DRAW_MAIN_END, v);
    lv_obj_add_event_cb(screen, on_delete, LV_EVENT_DELETE, v);
    if (update != NULL)
    {
        update(model);
        v->timer = lv_timer_create(on_timer, period_ms, screen);
    }
    return screen;
}

void view_refresh(lv_obj_t* screen)
{
    const view_t* v = lv_obj_get_user_data(screen);
    if (v != NULL && v->update != NULL)
    {
        v->update(v->model);
        lv_obj_invalidate(screen);
    }
}

static void draw_nothing(lv_layer_t* layer, void* model)
{
    (void)layer;
    (void)model;
}

lv_obj_t* blank_screen_create(void)
{
    return view_create(COLOR_BLACK, draw_nothing, NULL, NULL, 0);
}
