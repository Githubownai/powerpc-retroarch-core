/*
 * Force-included (-include) into every PearPC translation unit of the libretro
 * build. PearPC calls exit()/_exit() on fatal errors (bad config, missing disk
 * image, unimplemented instruction...). Inside a frontend that would take the
 * whole frontend down, so those calls are redirected to lr_exit(), which only
 * stops the emulation (see libretro.cc).
 */
#ifndef __LR_EXIT_H__
#define __LR_EXIT_H__

#include <stdlib.h>
#include <unistd.h>
#ifdef __cplusplus
#include <cstdlib>
extern "C" {
#endif

void lr_exit(int code) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

#undef exit
#undef _exit
#define exit(code)	lr_exit(code)
#define _exit(code)	lr_exit(code)

#endif
