/*
    SDL - Simple DirectMedia Layer
    Copyright (C) 1997-2010 Sam Lantinga

    This library is free software; you can redistribute it and/or
    modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with this library; if not, write to the Free Software
    Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA

    Sam Lantinga
    slouken@libsdl.org
*/
#include "../../SDL_internal.h"

#include "SDL_PS3video.h"

extern void PS3_PumpKeyboard(_THIS);
extern void PS3_InitKeyboard(_THIS);
extern void PS3_QuitKeyboard(_THIS);

/* The on-screen keyboard, the system's dialog */
extern SDL_bool PS3_HasScreenKeyboardSupport(_THIS);
extern void PS3_ShowScreenKeyboard(_THIS, SDL_Window *window);
extern void PS3_HideScreenKeyboard(_THIS, SDL_Window *window);
extern SDL_bool PS3_IsScreenKeyboardShown(_THIS, SDL_Window *window);
/* Passes the dialog's system utility events on */
extern void PS3_ScreenKeyboardEvent(_THIS, Uint64 status);
extern void PS3_QuitScreenKeyboard(_THIS);

/* vi: set ts=4 sw=4 expandtab: */
