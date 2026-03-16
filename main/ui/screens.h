#ifndef EEZ_LVGL_UI_SCREENS_H
#define EEZ_LVGL_UI_SCREENS_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

// Screens

enum ScreensEnum {
    _SCREEN_ID_FIRST = 1,
    SCREEN_ID_DANDING = 1,
    SCREEN_ID_FONT = 2,
    SCREEN_ID_TEST = 3,
    SCREEN_ID_MAIN = 4,
    SCREEN_ID_BANNER = 5,
    SCREEN_ID_SCROLL = 6,
    _SCREEN_ID_LAST = 6
};

typedef struct _objects_t {
    lv_obj_t *danding;
    lv_obj_t *font;
    lv_obj_t *test;
    lv_obj_t *main;
    lv_obj_t *banner;
    lv_obj_t *scroll;
    lv_obj_t *obj0;
    lv_obj_t *obj1;
    lv_obj_t *obj2;
    lv_obj_t *obj3;
    lv_obj_t *obj4;
    lv_obj_t *obj5;
} objects_t;

extern objects_t objects;

void create_screen_danding();
void tick_screen_danding();

void create_screen_font();
void tick_screen_font();

void create_screen_test();
void tick_screen_test();

void create_screen_main();
void tick_screen_main();

void create_screen_banner();
void tick_screen_banner();

void create_screen_scroll();
void tick_screen_scroll();

void tick_screen_by_id(enum ScreensEnum screenId);
void tick_screen(int screen_index);

void create_screens();

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_SCREENS_H*/