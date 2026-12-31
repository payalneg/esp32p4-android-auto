#ifndef TEST_SHIM_LVGL_H
#define TEST_SHIM_LVGL_H

#include <stdbool.h>
#include <stdint.h>

typedef struct _lv_obj_t {
    int dummy;
} lv_obj_t;

typedef struct _lv_disp_t lv_disp_t;

typedef struct _lv_timer_t lv_timer_t;
typedef void (*lv_timer_cb_t)(lv_timer_t *);

struct _lv_timer_t {
    lv_timer_cb_t cb;
    uint32_t      period;
    void         *user_data;
    int32_t       repeat_count;
    bool          active;
};

lv_obj_t   *lv_scr_act(void);
lv_timer_t *lv_timer_create(lv_timer_cb_t cb, uint32_t period, void *user_data);
void        lv_timer_del(lv_timer_t *t);
void        lv_timer_set_repeat_count(lv_timer_t *t, int32_t repeat_count);
uint32_t    lv_tick_get(void);

/* Test helpers */
void        test_lv_reset(void);
void        test_lv_set_active_screen(lv_obj_t *scr);
void        test_lv_fire_all_timers(void);

#endif
