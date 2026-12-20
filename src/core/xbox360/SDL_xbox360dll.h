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

/* How SDL and its companion libraries export their functions when they're
   built as Xbox 360 DLLs (/p:SDLXbox360Library=Shared).

   The Xbox 360 compiler calls a DLL's functions through stubs (it ignores
   __declspec(dllimport)), which the system's loader rewrites to jump to the
   function. It gets that wrong for an address whose low 16 bits are 0 (the
   stub then just returns), and any function can land on one: a DLL's code
   starts on a 64 KB page, and others cross into new ones.

   So a DLL doesn't export its functions but a small stub for each, which
   jumps to the function, in a section of its own that holds nothing else:
   the section starts on a page but with 16 bytes of padding (its
   ".sdlexp$a" part, which the linker puts first), and is smaller than a
   page, so no stub is on a 64 KB boundary.

   Callers jump to an export with bctr or bctrl, so the stub finds itself in
   CTR, loads the function's address that follows its code, and jumps there
   (using r11, which calls are free to change). */

#ifndef SDL_xbox360dll_h_
#define SDL_xbox360dll_h_

#pragma section(".sdlexp$a", read, write, execute)
#pragma section(".sdlexp$b", read, write, execute)
#pragma comment(linker, "/SECTION:.sdlexp,ERW")

typedef struct SDL_X360ExportStub
{
    unsigned int code[4];
    void *function;
} SDL_X360ExportStub;

#define SDL_X360_EXPORT_STUB_CODE \
    { 0x7D6902A6,   /* mfctr r11 */ \
      0x816B0010,   /* lwz   r11,16(r11) */ \
      0x7D6903A6,   /* mtctr r11 */ \
      0x4E800420 }  /* bctr */

/* The padding at the start of the section */
#define SDL_X360_EXPORT_PADDING \
    __declspec(allocate(".sdlexp$a")) const unsigned int SDL_X360ExportPadding[4] = { 0, 0, 0, 0 };

#define SDL_X360_STRING2(x) #x
#define SDL_X360_STRING(x) SDL_X360_STRING2(x)

/* Exports fn, as number ordinal, through a stub */
#define SDL_X360_EXPORT(fn, ordinal) \
    __declspec(allocate(".sdlexp$b")) const SDL_X360ExportStub SDL_X360Export_##fn = { SDL_X360_EXPORT_STUB_CODE, (void *)fn }; \
    __pragma(comment(linker, "/EXPORT:" #fn "=SDL_X360Export_" #fn ",@" SDL_X360_STRING(ordinal)))

#endif /* SDL_xbox360dll_h_ */

/* vi: set ts=4 sw=4 expandtab: */
