#ifndef SOGOU_SHELL_INTERNAL_H
#define SOGOU_SHELL_INTERNAL_H
#include "sogou_app_sdk.h"

/* Optional visual builders provided by shell_screens.c. Main owns overlay
 * lifetime, lock state, service polling, and all callback dispatch. */
lv_obj_t *shell_build_pin_lock(lv_obj_t *parent, bool (*submit)(const char *pin));
lv_obj_t *shell_build_bt_passkey(lv_obj_t *parent, const hw_bt_pair_request_t *request,
                               void (*reply)(bool accept));
lv_obj_t *shell_build_shortcuts_tile(lv_obj_t *parent);
bool shell_pin_submit(const char *pin);
bool shell_pin_is_locked(void);
void shell_request_back(void);
/* Reparent a freshly built subpage into the base stack. Its preceding page
 * remains alive. on_pop restores the app's logical page/context, if needed. */
void shell_app_push_page(lv_obj_t *page, void (*on_pop)(void *), void *user);
unsigned shell_base_depth(void);
unsigned shell_overlay_depth(void);
#endif
