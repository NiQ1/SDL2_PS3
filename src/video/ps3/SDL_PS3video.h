/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2025 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "../../SDL_internal.h"

#ifndef SDL_PS3video_h_
#define SDL_PS3video_h_

#include "../SDL_sysvideo.h"
#include "SDL_scancode.h"

#include <cell/gcm.h>
#include <sysutil/sysutil_sysparam.h>

/* Debugging
 * 0: No debug messages
 * 1: Video debug messages
 * 2: More video debug messages
 */
#if defined(DEBUG) || defined(_DEBUG)
#define VIDEO_DEBUG_LEVEL 1
#else
#define VIDEO_DEBUG_LEVEL 0
#endif

#define deprintf(level, ...)                      \
    do {                                          \
        if ((unsigned)(level) <= VIDEO_DEBUG_LEVEL) { \
            SDL_Log(__VA_ARGS__);                 \
        }                                         \
    } while (0)

/* Number of RSX display buffers to flip between */
#define PS3_NUM_DISPLAY_BUFFERS 2

/* Private RSX data */
typedef struct SDL_DeviceData
{
    /* Context to keep track of the RSX command buffer */
    CellGcmContextData *gcm_context;

    SDL_bool io_module_loaded;

    SDL_bool keyboard_connected;
    Uint32 keyboard_mapping;
    Uint32 keyboard_mkey; /* modifier keys and LEDs of the last report */
    Uint32 keyboard_led;
    SDL_Scancode keyboard_repeat_key; /* held key to repeat, if any */
    Uint64 keyboard_repeat_time;      /* when to repeat it next */
    SDL_bool keyboard_intercepted;    /* a system dialog has the keyboard */

    SDL_bool mouse_connected;
    Uint8 mouse_buttons;
} SDL_DeviceData;

/* Records the display buffer flipped to, or -1 when it's freed */
extern void PS3_SetDisplayedBuffer(int id, Uint32 offset);
/* Whether the calling thread is the one that shows the game's frames, or
   nothing has been shown, so it should show frames while it waits for a
   system dialog */
extern SDL_bool PS3_IsDisplayThread(void);

/* System dialogs are drawn into the display buffers as they're flipped to,
   so a blocking dialog keeps flipping to copies of the game's frame, or to
   a black screen if there's none */
typedef struct PS3_DialogFrames
{
    SDL_bool shows_frame; /* otherwise it's black */
    int frame_id;         /* the game's frame */
    void *black;          /* a black frame, if there's none */
    Uint32 source_offset; /* the frame that's copied */
    void *buffers[2];
    Uint32 offsets[2];
    int current;
    Uint32 width, height, pitch;
} PS3_DialogFrames;

extern int PS3_BeginDialogFrames(PS3_DialogFrames *frames);
extern void PS3_PresentDialogFrame(PS3_DialogFrames *frames);
extern void PS3_EndDialogFrames(PS3_DialogFrames *frames);

typedef struct SDL_DisplayModeData
{
    CellVideoOutConfiguration vconfig;
} PS3_DisplayModeData;

typedef struct SDL_WindowData
{
    /* The window framebuffer lives in main memory mapped into the RSX IO space,
       so the RSX can DMA it into the display buffers. */
    void *fb_pixels;
    Uint32 fb_size;   /* size of the mapped area, a multiple of 1 MB */
    Uint32 fb_offset; /* RSX IO offset of fb_pixels */
    int fb_pitch;
    int fb_w;
    int fb_h;

    /* Display buffers in RSX local memory */
    void *display_buffers[PS3_NUM_DISPLAY_BUFFERS];
    Uint32 display_offsets[PS3_NUM_DISPLAY_BUFFERS];
    int display_pitch;
    int display_w;
    int display_h;
    int current_buffer;
    SDL_bool first_flip;
} SDL_WindowData;

/* Where the window's contents appear on the screen */
extern void PS3_GetWindowScreenRect(SDL_Window *window, SDL_Rect *rect);

#endif /* SDL_PS3video_h_ */

/* vi: set ts=4 sw=4 expandtab: */
