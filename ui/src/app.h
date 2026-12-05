#ifndef APP_H
#define APP_H
#include "lvgl.h"
#include <stdbool.h>

void app_create(bool smoke, bool light, int page);
void app_select_page(int page);
void app_set_light(bool light);
void app_show_power_modal(bool visible);
void app_show_volume_overlay(int percent);
void app_key(unsigned code, int value);
void app_tick(void);
#endif
