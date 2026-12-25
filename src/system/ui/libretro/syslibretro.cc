/*
 *	PearPC
 *	syslibretro.cc
 *
 *	libretro UI backend. Instead of owning a window and an event loop it
 *	exposes the emulated display as an XRGB8888 frame and takes keyboard and
 *	mouse input pushed by the libretro frontend (see src/libretro/libretro.cc).
 *
 *	This program is free software; you can redistribute it and/or modify
 *	it under the terms of the GNU General Public License version 2 as
 *	published by the Free Software Foundation.
 *
 *	This program is distributed in the hope that it will be useful,
 *	but WITHOUT ANY WARRANTY; without even the implied warranty of
 *	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *	GNU General Public License for more details.
 */

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <unistd.h>

#include "cpu/cpu.h"

#include "system/display.h"
#include "system/keyboard.h"
#include "system/mouse.h"
#include "system/systhread.h"
#include "system/sysvaccel.h"
#include "system/ui/gui.h"

#include "tools/snprintf.h"

#include "libretro/lr_bridge.h"

/* ------------------------------------------------------------------------ *
 *  Display
 * ------------------------------------------------------------------------ */

class LRSystemDisplay: public SystemDisplay {
protected:
	DisplayCharacteristics	mHostChar;	// always XRGB8888
	byte *			mHostFB;
	sys_mutex		mMutex;
public:
	bool			mGeometryChanged;
	bool			mReady;

	LRSystemDisplay(const DisplayCharacteristics &chr, int redraw_ms)
	: SystemDisplay(chr, redraw_ms)
	{
		mHostFB = NULL;
		mGeometryChanged = false;
		mReady = false;
		sys_create_mutex(&mMutex);

		gFrameBuffer = (byte *)calloc(1, mClientChar.width *
			mClientChar.height * mClientChar.bytesPerPixel);
		damageFrameBufferAll();
	}

	void lock()   { sys_lock_mutex(mMutex); }
	void unlock() { sys_unlock_mutex(mMutex); }

	void setupHostChar(const DisplayCharacteristics &client)
	{
		mHostChar = client;
		mHostChar.bytesPerPixel = 4;
		mHostChar.redSize = mHostChar.greenSize = mHostChar.blueSize = 8;
		mHostChar.redShift = 16;
		mHostChar.greenShift = 8;
		mHostChar.blueShift = 0;
		mHostChar.scanLineLength = client.width * 4;
	}

	// mutex must be held
	void allocBuffers()
	{
		gFrameBuffer = (byte *)realloc(gFrameBuffer,
			mClientChar.width * mClientChar.height * mClientChar.bytesPerPixel);
		free(mHostFB);
		mHostFB = (byte *)calloc(1, mClientChar.width * mClientChar.height * 4);
		damageFrameBufferAll();
	}

	// mutex must be held
	void convertDamaged()
	{
		if (!mHostFB) return;
		// Same (racy by design, see SDL backend) damage handling as the other UIs.
		if (gDamageAreaFirstAddr > gDamageAreaLastAddr + 3) return;

		int firstAddr = gDamageAreaFirstAddr;
		int lastAddr = gDamageAreaLastAddr;
		healFrameBuffer();
		lastAddr += 3;

		int lineBytes = mClientChar.width * mClientChar.bytesPerPixel;
		int first = firstAddr / lineBytes;
		int last = lastAddr / lineBytes;
		if (first < 0) first = 0;
		if (last >= mClientChar.height) last = mClientChar.height - 1;
		if (first > last) return;

		sys_convert_display(mClientChar, mHostChar, gFrameBuffer,
			mHostFB, first, last);
	}

	void present(retro_video_refresh_t video_cb)
	{
		lock();
		convertDamaged();
		if (mHostFB) {
			video_cb(mHostFB, mClientChar.width, mClientChar.height,
				mClientChar.width * 4);
		}
		unlock();
	}

	virtual void displayShow()
	{
		lock();
		convertDamaged();
		unlock();
	}

	virtual void convertCharacteristicsToHost(DisplayCharacteristics &aHostChar, const DisplayCharacteristics &aClientChar)
	{
		aHostChar = aClientChar;
	}

	virtual bool changeResolution(const DisplayCharacteristics &aCharacteristics)
	{
		if (aCharacteristics.width > LR_MAX_WIDTH ||
		    aCharacteristics.height > LR_MAX_HEIGHT) {
			lr_log(RETRO_LOG_ERROR, "[PearPC] mode %dx%d exceeds core limit %dx%d\n",
				aCharacteristics.width, aCharacteristics.height,
				LR_MAX_WIDTH, LR_MAX_HEIGHT);
			return false;
		}
		lock();
		mClientChar = aCharacteristics;
		setupHostChar(mClientChar);
		allocBuffers();
		mGeometryChanged = true;
		mReady = true;
		unlock();
		return true;
	}

	virtual void getHostCharacteristics(Container &modes)
	{
		// The host can show anything up to LR_MAX_*. Offer the usual modes.
		static const int sizes[][2] = {
			{640, 480}, {800, 600}, {1024, 768}, {1152, 864},
			{1280, 1024}, {1600, 1200}
		};
		for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
			DisplayCharacteristics *dc = new DisplayCharacteristics;
			dc->width = sizes[i][0];
			dc->height = sizes[i][1];
			dc->bytesPerPixel = 4;
			dc->scanLineLength = -1;
			dc->vsyncFrequency = 60;
			dc->redShift = dc->redSize = -1;
			dc->greenShift = dc->greenSize = -1;
			dc->blueShift = dc->blueSize = -1;
			modes.insert(dc);
		}
	}

	virtual void updateTitle() {}
	virtual void finishMenu() {}

	virtual int toString(char *buf, int buflen) const
	{
		return snprintf(buf, buflen, "libretro");
	}

	virtual void setMouseGrab(bool enable)
	{
		SystemDisplay::setMouseGrab(enable);
	}
};

static LRSystemDisplay *sLR = NULL;
static std::atomic<bool> sQuit(false);

/* ------------------------------------------------------------------------ *
 *  Keyboard / mouse
 * ------------------------------------------------------------------------ */

class LRSystemKeyboard: public SystemKeyboard {
public:
	virtual int  getKeybLEDs() { return 0; }
	virtual void setKeybLEDs(int) {}
};

class LRSystemMouse: public SystemMouse {
};

/*
 * USB HID usage -> ADB keycode. Copied from the SDL backend so that both
 * frontends behave identically (SDL scancodes are USB HID usages).
 */
static const uint8 hid_to_adb_key[256] = {
	0xff,0xff,0xff,0xff,0x00,0x0b,0x08,0x02,0x0e,0x03,0x05,0x04,0x22,0x26,0x28,0x25,
	0x2e,0x2d,0x1f,0x23,0x0c,0x0f,0x01,0x11,0x20,0x09,0x0d,0x07,0x10,0x06,0x12,0x13,
	0x14,0x15,0x17,0x16,0x1a,0x1c,0x19,0x1d,0x24,0x35,0x33,0x30,0x31,0x1b,0x18,0x21,
	0x1e,0x2a,0x2a,0x27,0x29,0x32,0x2b,0x2f,0x2c,0x39,0x7a,0x78,0x63,0x76,0x60,0x61,
	0x62,0x64,0x65,0x6d,0x67,0x6f,0xff,0xff,0xff,0x72,0x73,0x7b,0x75,0x77,0x74,0x3c,
	0x3b,0x3d,0x3e,0x47,0x4b,0x43,0x4e,0x45,0x52,0x53,0x54,0x55,0x56,0x57,0x58,0x59,
	0x5b,0x5c,0x41,0xff,0x0a,0xff,0xff,0x51,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0x36,0x38,0x3a,0x37,0x36,0x38,0x3a,0x37,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
	0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
};

/* libretro RETROK_* -> USB HID usage (0 = unmapped) */
static unsigned retrok_to_hid(unsigned k)
{
	if (k >= RETROK_a && k <= RETROK_z) return 4 + (k - RETROK_a);
	if (k >= RETROK_1 && k <= RETROK_9) return 30 + (k - RETROK_1);
	if (k == RETROK_0) return 39;
	if (k >= RETROK_F1 && k <= RETROK_F12) return 58 + (k - RETROK_F1);
	if (k >= RETROK_KP1 && k <= RETROK_KP9) return 89 + (k - RETROK_KP1);

	switch (k) {
	case RETROK_RETURN:       return 40;
	case RETROK_ESCAPE:       return 41;
	case RETROK_BACKSPACE:    return 42;
	case RETROK_TAB:          return 43;
	case RETROK_SPACE:        return 44;
	case RETROK_MINUS:        return 45;
	case RETROK_EQUALS:       return 46;
	case RETROK_LEFTBRACKET:  return 47;
	case RETROK_RIGHTBRACKET: return 48;
	case RETROK_BACKSLASH:    return 49;
	case RETROK_SEMICOLON:    return 51;
	case RETROK_QUOTE:        return 52;
	case RETROK_BACKQUOTE:    return 53;
	case RETROK_COMMA:        return 54;
	case RETROK_PERIOD:       return 55;
	case RETROK_SLASH:        return 56;
	case RETROK_CAPSLOCK:     return 57;
	case RETROK_INSERT:       return 73;
	case RETROK_HOME:         return 74;
	case RETROK_PAGEUP:       return 75;
	case RETROK_DELETE:       return 76;
	case RETROK_END:          return 77;
	case RETROK_PAGEDOWN:     return 78;
	case RETROK_RIGHT:        return 79;
	case RETROK_LEFT:         return 80;
	case RETROK_DOWN:         return 81;
	case RETROK_UP:           return 82;
	case RETROK_NUMLOCK:      return 83;
	case RETROK_KP_DIVIDE:    return 84;
	case RETROK_KP_MULTIPLY:  return 85;
	case RETROK_KP_MINUS:     return 86;
	case RETROK_KP_PLUS:      return 87;
	case RETROK_KP_ENTER:     return 88;
	case RETROK_KP0:          return 98;
	case RETROK_KP_PERIOD:    return 99;
	case RETROK_LCTRL:        return 224;
	case RETROK_LSHIFT:       return 225;
	case RETROK_LALT:         return 226;
	case RETROK_LSUPER:
	case RETROK_LMETA:        return 227;
	case RETROK_RCTRL:        return 228;
	case RETROK_RSHIFT:       return 229;
	case RETROK_RALT:         return 230;
	case RETROK_RSUPER:
	case RETROK_RMETA:        return 231;
	}
	return 0;
}

/* ------------------------------------------------------------------------ *
 *  Bridge functions (see lr_bridge.h)
 * ------------------------------------------------------------------------ */

bool lr_ui_ready()
{
	return sLR && sLR->mReady;
}

void lr_ui_get_size(unsigned *w, unsigned *h)
{
	if (!sLR) { *w = 800; *h = 600; return; }
	sLR->lock();
	*w = sLR->mClientChar.width;
	*h = sLR->mClientChar.height;
	sLR->unlock();
}

bool lr_ui_poll_geometry(unsigned *w, unsigned *h)
{
	if (!sLR) return false;
	bool changed;
	sLR->lock();
	changed = sLR->mGeometryChanged;
	sLR->mGeometryChanged = false;
	*w = sLR->mClientChar.width;
	*h = sLR->mClientChar.height;
	sLR->unlock();
	return changed;
}

void lr_ui_present(retro_video_refresh_t video_cb)
{
	if (!sLR || !sLR->mReady) {
		video_cb(NULL, 0, 0, 0);	// duplicate previous frame
		return;
	}
	sLR->present(video_cb);
}

void lr_ui_key(bool down, unsigned retrokey)
{
	if (!gKeyboard) return;
	unsigned hid = retrok_to_hid(retrokey);
	if (!hid) return;
	uint8 adb = hid_to_adb_key[hid];
	if (adb == 0xff) return;

	SystemEvent ev;
	memset(&ev, 0, sizeof ev);
	ev.type = sysevKey;
	ev.key.keycode = adb;
	ev.key.pressed = down;
	gKeyboard->handleEvent(ev);
}

void lr_ui_mouse(int dx, int dy, bool left, bool right, bool middle)
{
	static bool btn[3] = { false, false, false };	// left, middle, right (as SDL backend)
	if (!gMouse || !gDisplay) return;

	bool now[3] = { left, middle, right };

	for (int i = 0; i < 3; i++) {
		if (now[i] == btn[i]) continue;
		btn[i] = now[i];

		SystemEvent ev;
		memset(&ev, 0, sizeof ev);
		ev.type = sysevMouse;
		ev.mouse.type = now[i] ? sme_buttonPressed : sme_buttonReleased;
		ev.mouse.button1 = btn[0];
		ev.mouse.button2 = btn[1];
		ev.mouse.button3 = btn[2];
		ev.mouse.dbutton = i + 1;
		ev.mouse.x = gDisplay->mCurMouseX;
		ev.mouse.y = gDisplay->mCurMouseY;
		gMouse->handleEvent(ev);
	}

	if (dx || dy) {
		SystemEvent ev;
		memset(&ev, 0, sizeof ev);
		ev.type = sysevMouse;
		ev.mouse.type = sme_motionNotify;
		ev.mouse.button1 = btn[0];
		ev.mouse.button2 = btn[1];
		ev.mouse.button3 = btn[2];
		ev.mouse.dbutton = 0;
		ev.mouse.x = gDisplay->mCurMouseX;
		ev.mouse.y = gDisplay->mCurMouseY;
		ev.mouse.relx = dx;
		ev.mouse.rely = dy;
		gMouse->handleEvent(ev);
	}
}

void lr_ui_request_quit()
{
	sQuit = true;
}

/* ------------------------------------------------------------------------ *
 *  UI entry points used by main.cc
 * ------------------------------------------------------------------------ */

void initUI(const char *title, const DisplayCharacteristics &aCharacteristics, int redraw_ms, const KeyboardCharacteristics &keyConfig, bool fullscreen)
{
	(void)title;
	(void)fullscreen;	// meaningless inside a frontend

	sLR = new LRSystemDisplay(aCharacteristics, redraw_ms);
	gDisplay = sLR;
	gMouse = new LRSystemMouse();
	gKeyboard = new LRSystemKeyboard();
	if (!gKeyboard->setKeyConfig(keyConfig)) {
		ht_printf("no keyConfig, or is empty");
		exit(1);
	}

	sLR->mFullscreen = false;
	sLR->changeResolution(sLR->mClientChar);	// allocates buffers, marks ready

	// Mouse events are only forwarded to the guest while "grabbed". The
	// frontend delivers relative motion anyway, so start grabbed.
	sLR->setMouseGrab(true);
	sLR->setExposed(true);
}

void runUI()
{
	// PearPC's "main thread" parks here while the CPU thread runs. The
	// frontend thread drives video/input through the lr_ui_* functions.
	while (!sQuit) {
		usleep(10 * 1000);
	}
	gDisplay->setMouseGrab(false);
	ppc_cpu_stop();
}

void doneUI()
{
	// buffers are left to process teardown; the frontend may still hold a
	// pointer from the last present() until retro_unload_game() returns.
}

/* ------------------------------------------------------------------------ *
 *  gui.h stubs (no native dialogs inside a frontend)
 * ------------------------------------------------------------------------ */

void sys_gui_init()
{
}

bool sys_gui_open_file_dialog(String &ret, const String &title, const String &filespec, const String &filespecname, const String &home, bool existing)
{
	return false;
}

int sys_gui_messagebox(const String &title, const String &text, int buttons)
{
	return 0;
}
