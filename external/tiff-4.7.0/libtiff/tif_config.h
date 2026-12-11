/* clang-format off */
/* clang-format disabled because CMake scripts are very sensitive to the
 * formatting of this file. configure_file variables of type "@VAR@" are
 * modified by clang-format and won't be substituted.
 */

/* libtiff/tif_config.h.in.  Not generated, but originated from autoheader.  */

#ifndef TIF_CONFIG_H
#define TIF_CONFIG_H

#include "tiffconf.h"

#ifdef __PS3__
#include "tif_config.ps3.h"
#elif defined(_XBOX) || defined(XBOX_360)
#include "tif_config.xbox360.h"
#else
#error This library is for PS3 and Xbox 360 only
#endif

#endif