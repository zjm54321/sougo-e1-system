#ifndef SOGOU_BOOT_ANIM_H
#define SOGOU_BOOT_ANIM_H

#include <stdbool.h>

/* Play 50fps SBA1 zlib-compressed RGB565 boot animation directly to /dev/fb0.
 * Returns true if played successfully, false if file missing or fb unavailable. */
bool boot_anim_play_fb0(const char *sba_path);

#endif /* SOGOU_BOOT_ANIM_H */
