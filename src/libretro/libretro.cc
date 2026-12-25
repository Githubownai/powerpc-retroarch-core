/*
 *	PearPC libretro port
 *	libretro.cc
 *
 *	Implements the libretro API on top of PearPC.
 *
 *	PearPC wants to own the process: main() boots the machine, starts the CPU
 *	on a thread and then blocks in runUI(). Here pearpc_main() (main() in
 *	main.cc) runs on its own worker thread, and the libretro UI backend
 *	(system/ui/libretro) converts the guest framebuffer on demand from
 *	retro_run(), which runs on the frontend's thread.
 *
 *	Content is a PearPC config file (.cfg). Relative paths inside it (disk
 *	images, video.x, ...) are resolved against the config file's directory.
 *
 *	This program is free software; you can redistribute it and/or modify
 *	it under the terms of the GNU General Public License version 2 as
 *	published by the Free Software Foundation.
 */

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <pthread.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include <unistd.h>

#include "libretro.h"
#include "lr_bridge.h"

#define AUDIO_RATE	44100
#define VIDEO_FPS	60.0

static retro_environment_t        env_cb;
static retro_video_refresh_t      video_cb;
static retro_audio_sample_t       audio_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t         input_poll_cb;
static retro_input_state_t        input_state_cb;
static retro_log_printf_t         log_printf_cb;

static pthread_t        sThread;
static bool             sThreadStarted = false;
static std::atomic<bool> sThreadDone(false);
static std::atomic<int>  sThreadRet(0);
static std::atomic<bool> sThreadFatal(false);	// lr_exit() was called
static bool              sEndNotified = false;

static std::string sConfigPath;

void lr_log(enum retro_log_level level, const char *fmt, ...)
{
	va_list ap;
	char buf[1024];
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (log_printf_cb)
		log_printf_cb(level, "%s", buf);
	else
		fputs(buf, stderr);
}

/* ---------------------------------------------------------------------- */

#ifdef _WIN32
// Keep the DLL mapped even if the frontend FreeLibrary()s it while a thread is
// still parked inside it. (Linux uses -Wl,-z,nodelete instead.)
static void pin_module()
{
	HMODULE m;
	GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
		GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)&pin_module, &m);
}
#else
static void pin_module() {}
#endif

/*
 * Replacement for exit()/_exit() inside PearPC (see lr_exit.h). It must not
 * return and must not take the frontend with it, so the calling thread is
 * parked for good (no stack unwinding through PearPC's catch(...) blocks) and
 * retro_run() is told that the emulation has stopped.
 */
extern "C" void lr_exit(int code)
{
	pin_module();
	if (!sThreadFatal.exchange(true)) {
		sThreadRet = code;
		lr_log(RETRO_LOG_ERROR, "[PearPC] emulation stopped (exit code %d)\n", code);
		sThreadDone = true;
		lr_ui_request_quit();
	}
	for (;;)
		usleep(1000 * 1000);
}

// Join the emulation thread if it ended normally, otherwise let it go.
static void reap_thread()
{
	if (!sThreadStarted)
		return;
	if (sThreadDone && !sThreadFatal) {
		pthread_join(sThread, NULL);
	} else {
		pin_module();
		pthread_detach(sThread);
	}
	sThreadStarted = false;
}

static void notify_end()
{
	char text[128];
	snprintf(text, sizeof text,
		"PearPC stopped (code %d). Close the content to exit.", (int)sThreadRet);

	struct retro_message_ext ext;
	memset(&ext, 0, sizeof ext);
	ext.msg      = text;
	ext.duration = 15000;
	ext.priority = 3;
	ext.level    = RETRO_LOG_ERROR;
	ext.target   = RETRO_MESSAGE_TARGET_ALL;
	ext.type     = RETRO_MESSAGE_TYPE_NOTIFICATION;
	ext.progress = -1;
	if (!env_cb(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &ext)) {
		struct retro_message msg = { text, 60 * 15 };
		env_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
	}
}

/* ---------------------------------------------------------------------- */

static void keyboard_event(bool down, unsigned keycode, uint32_t character, uint16_t key_modifiers)
{
	(void)character;
	(void)key_modifiers;
	lr_ui_key(down, keycode);
}

RETRO_API unsigned retro_api_version(void)
{
	return RETRO_API_VERSION;
}

RETRO_API void retro_set_environment(retro_environment_t cb)
{
	env_cb = cb;

	bool no_game = false;
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);

	struct retro_log_callback log;
	if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
		log_printf_cb = log.log;

	struct retro_keyboard_callback kb = { keyboard_event };
	cb(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, &kb);
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb)      { video_cb = cb; }
RETRO_API void retro_set_audio_sample(retro_audio_sample_t cb)        { audio_cb = cb; }
RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
RETRO_API void retro_set_input_poll(retro_input_poll_t cb)            { input_poll_cb = cb; }
RETRO_API void retro_set_input_state(retro_input_state_t cb)          { input_state_cb = cb; }

RETRO_API void retro_init(void)
{
}

RETRO_API void retro_deinit(void)
{
}

RETRO_API void retro_get_system_info(struct retro_system_info *info)
{
	memset(info, 0, sizeof *info);
	info->library_name     = "PearPC";
	info->library_version  = "0.6pre";
	info->valid_extensions = "cfg|ppc";
	info->need_fullpath    = true;
	info->block_extract    = true;
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info *info)
{
	unsigned w, h;
	lr_ui_get_size(&w, &h);

	memset(info, 0, sizeof *info);
	info->geometry.base_width   = w;
	info->geometry.base_height  = h;
	info->geometry.max_width    = LR_MAX_WIDTH;
	info->geometry.max_height   = LR_MAX_HEIGHT;
	info->geometry.aspect_ratio = (float)w / (float)h;
	info->timing.fps            = VIDEO_FPS;
	info->timing.sample_rate    = AUDIO_RATE;
}

RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device)
{
	(void)port;
	(void)device;
}

RETRO_API void retro_reset(void)
{
	// A hard reset of the PowerPC machine is not supported yet: PearPC has no
	// re-entrant init. Close and reopen the content instead.
	lr_log(RETRO_LOG_WARN, "[PearPC] reset is not supported; reload the content\n");
}

/* ---------------------------------------------------------------------- */

static void *emu_thread(void *)
{
	// Relative resources (video.x, disk images) live next to the .cfg
	std::string dir;
	size_t slash = sConfigPath.find_last_of("/\\");
	if (slash != std::string::npos) {
		dir = sConfigPath.substr(0, slash);
		if (chdir(dir.c_str()) != 0)
			lr_log(RETRO_LOG_WARN, "[PearPC] chdir(%s) failed\n", dir.c_str());
	}

	char arg0[] = "pearpc";
	std::string cfg = sConfigPath;
	char *argv[] = { arg0, (char *)cfg.c_str(), NULL };

	int ret = pearpc_main(2, argv);
	sThreadRet = ret;
	sThreadDone = true;
	return NULL;
}

RETRO_API bool retro_load_game(const struct retro_game_info *game)
{
	if (!game || !game->path) {
		lr_log(RETRO_LOG_ERROR, "[PearPC] needs a .cfg file as content\n");
		return false;
	}

	enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
	if (!env_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt)) {
		lr_log(RETRO_LOG_ERROR, "[PearPC] XRGB8888 not supported by frontend\n");
		return false;
	}

	sConfigPath = game->path;
	sThreadDone = false;

	if (pthread_create(&sThread, NULL, emu_thread, NULL) != 0) {
		lr_log(RETRO_LOG_ERROR, "[PearPC] cannot start emulation thread\n");
		return false;
	}
	sThreadStarted = true;

	// initUI() runs early during boot; we need the guest resolution before
	// retro_get_system_av_info(). Config errors normally make PearPC exit().
	for (int i = 0; i < 30 * 100; i++) {
		if (lr_ui_ready())
			return true;
		if (sThreadDone)
			break;
		usleep(10 * 1000);
	}

	lr_log(RETRO_LOG_ERROR, "[PearPC] machine did not come up (check the config and video.x)\n");
	lr_ui_request_quit();
	reap_thread();
	return false;
}

RETRO_API bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num)
{
	(void)type;
	(void)info;
	(void)num;
	return false;
}

RETRO_API void retro_unload_game(void)
{
	if (!sThreadStarted)
		return;
	lr_ui_request_quit();	// runUI() returns -> ppc_cpu_stop() -> main() unwinds

	// If the guest is still inside the Open Firmware boot menu (or any other
	// blocking prompt during boot) PearPC never reaches runUI(), so don't let
	// an unresponsive thread hang the frontend.
	for (int i = 0; i < 300 && !sThreadDone; i++)	// up to 3 s
		usleep(10 * 1000);
	if (!sThreadDone)
		lr_log(RETRO_LOG_WARN, "[PearPC] emulation thread did not stop; detaching it\n");
	reap_thread();
}

/* ---------------------------------------------------------------------- */

static void poll_input()
{
	input_poll_cb();	// keyboard events arrive via keyboard_event()

	int dx = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
	int dy = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
	bool l = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT);
	bool r = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT);
	bool m = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_MIDDLE);
	lr_ui_mouse(dx, dy, l, r, m);
}

RETRO_API void retro_run(void)
{
	static int16_t silence[(AUDIO_RATE / 60 + 1) * 2];

	if (sThreadDone) {
		// Emulation ended (guest power-off, boot aborted or fatal error). Never
		// touch the dead machine; keep the frontend alive and let the user
		// close the content. (RETRO_ENVIRONMENT_SHUTDOWN can quit RetroArch.)
		if (!sEndNotified) {
			sEndNotified = true;
			notify_end();
		}
		input_poll_cb();
		video_cb(NULL, 0, 0, 0);	// repeat the last frame
		audio_batch_cb(silence, AUDIO_RATE / 60);
		return;
	}

	poll_input();

	unsigned w, h;
	if (lr_ui_poll_geometry(&w, &h)) {
		struct retro_game_geometry geom;
		memset(&geom, 0, sizeof geom);
		geom.base_width   = w;
		geom.base_height  = h;
		geom.max_width    = LR_MAX_WIDTH;
		geom.max_height   = LR_MAX_HEIGHT;
		geom.aspect_ratio = (float)w / (float)h;
		env_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom);
	}

	lr_ui_present(video_cb);

	// PearPC has no sound hardware emulation; keep the audio clock fed.
	audio_batch_cb(silence, AUDIO_RATE / 60);
}

/* ---------------------------------------------------------------------- */
/*  Not supported                                                         */

RETRO_API size_t retro_serialize_size(void)                        { return 0; }
RETRO_API bool   retro_serialize(void *data, size_t size)          { (void)data; (void)size; return false; }
RETRO_API bool   retro_unserialize(const void *data, size_t size)  { (void)data; (void)size; return false; }
RETRO_API void   retro_cheat_reset(void)                           {}
RETRO_API void   retro_cheat_set(unsigned i, bool e, const char *c) { (void)i; (void)e; (void)c; }
RETRO_API unsigned retro_get_region(void)                          { return RETRO_REGION_NTSC; }
RETRO_API void  *retro_get_memory_data(unsigned id)                { (void)id; return NULL; }
RETRO_API size_t retro_get_memory_size(unsigned id)                { (void)id; return 0; }
