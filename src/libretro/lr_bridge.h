/*
 *	PearPC libretro port
 *	lr_bridge.h
 *
 *	Interface between libretro.cc (runs on the frontend thread) and the
 *	libretro UI backend in system/ui/libretro (runs inside PearPC's threads).
 *
 *	This program is free software; you can redistribute it and/or modify
 *	it under the terms of the GNU General Public License version 2 as
 *	published by the Free Software Foundation.
 */
#ifndef __LR_BRIDGE_H__
#define __LR_BRIDGE_H__

#include <stddef.h>
#include <stdint.h>

#include "libretro.h"

/* maximum framebuffer the core will ever report to the frontend */
#define LR_MAX_WIDTH	2560
#define LR_MAX_HEIGHT	1600

/* --- called from the PearPC side ------------------------------------- */

/* true once initUI() has run and the guest display size is known */
bool lr_ui_ready();

/* current guest display size */
void lr_ui_get_size(unsigned *w, unsigned *h);

/* returns true (once) if the size changed since the last call */
bool lr_ui_poll_geometry(unsigned *w, unsigned *h);

/*
 * Convert damaged guest framebuffer lines to XRGB8888 and hand the frame to
 * the frontend. The frame is valid only for the duration of the callback.
 */
void lr_ui_present(retro_video_refresh_t video_cb);

/* input, always called from the frontend thread */
void lr_ui_key(bool down, unsigned retrokey);
void lr_ui_mouse(int dx, int dy, bool left, bool right, bool middle);

/* ask runUI() to return, which makes PearPC shut down */
void lr_ui_request_quit();

/* --- implemented by libretro.cc --------------------------------------- */
void lr_log(enum retro_log_level level, const char *fmt, ...);

/* --- PearPC's entry point (main.cc renames main() when __LIBRETRO__) -- */
int pearpc_main(int argc, char *argv[]);

#endif
