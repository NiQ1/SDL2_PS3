#ifndef INC_CONFIG_H
#define INC_CONFIG_H

#ifdef __PS3__
#include "config_ps3.h"
#elif defined(_XBOX) || defined(XBOX_360)
#include "config_xbox360.h"
#else
#error Only PS3 and Xbox 360 are supported
#endif

#endif