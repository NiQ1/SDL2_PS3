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

/* For PS3 PRX modules written in C++ (see SDL_ps3prx_module.c): new and
   delete, using malloc() and free(), which use the program's heap. Modules
   are built without exceptions, so new returns NULL when out of memory.
   Link such modules with -mprx-with-runtime, which runs their global
   constructors and destructors. */

#include <stdlib.h>
#include <new>

void *operator new(size_t size)
{
    return malloc(size ? size : 1);
}

void *operator new[](size_t size)
{
    return malloc(size ? size : 1);
}

void operator delete(void *mem)
{
    free(mem);
}

void operator delete[](void *mem)
{
    free(mem);
}

/* vi: set ts=4 sw=4 expandtab: */
