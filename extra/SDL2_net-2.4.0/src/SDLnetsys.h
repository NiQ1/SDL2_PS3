/*
  SDL_net:  An example cross-platform network library for use with SDL
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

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

/* Include normal system headers */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__OS2__) && !defined(__EMX__)
#include <nerrno.h>
#else
#include <errno.h>
#endif

/* Include system network headers */
#if defined(_XBOX_VER) && defined(_M_PPC)
/* Xbox 360: Winsock through the XDK's XNet stack */
#define SDLNET_XBOX360 1
#define __USE_W32_SOCKETS
#ifndef WIN32
#define WIN32 /* selects the Winsock code paths below and in SDLnetTCP.c */
#endif
#include <xtl.h>
#include <winsockx.h>
#elif defined(__WIN32__) || defined(WIN32)
#define __USE_W32_SOCKETS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else /* UNIX */
#if defined(__OS2__) || defined(__PSP__)
#include <sys/param.h>
#endif
#include <sys/types.h>
#ifdef __FreeBSD__
#include <sys/socket.h>
#endif
#if !defined(__vita__) && !defined(__PS3__)
#include <sys/ioctl.h>
#endif
#include <sys/time.h>
#include <unistd.h>
#include <fcntl.h>
#include <netinet/in.h>
#ifndef __BEOS__
#include <arpa/inet.h>
#endif
#include <netinet/tcp.h>
#include <sys/socket.h>
#if !defined (__PSP__) && !defined (__vita__) && !defined(__PS3__)
#include <net/if.h>
#endif
#include <netdb.h>
#endif /* WIN32 */

#ifdef __PSP__
#include <sys/select.h> /* for FD_SET, etc */
#endif

#ifdef __PS3__
#include <sys/select.h>
/* for starting the network stack in SDLNet_Init() */
#include <cell/sysmodule.h>
#include <netex/net.h>
#include <netex/errno.h>
/* for SDLNet_GetLocalAddresses() */
#include <netex/libnetctl.h>

/* The Cell SDK's socket functions fail with any negative number, which
   SDL_net expects to be -1, and its select() is socketselect() */
static __inline__ int SDLNet_PS3Result(int result)
{
    return (result < 0) ? -1 : result;
}
#define socket(d, t, p)          SDLNet_PS3Result(socket(d, t, p))
#define bind(s, a, l)            SDLNet_PS3Result(bind(s, a, l))
#define connect(s, a, l)         SDLNet_PS3Result(connect(s, a, l))
#define listen(s, b)             SDLNet_PS3Result(listen(s, b))
#define accept(s, a, l)          SDLNet_PS3Result(accept(s, a, l))
#define send(s, d, l, f)         SDLNet_PS3Result(send(s, d, l, f))
#define recv(s, d, l, f)         SDLNet_PS3Result(recv(s, d, l, f))
#define sendto(s, d, l, f, a, n) SDLNet_PS3Result(sendto(s, d, l, f, a, n))
#define recvfrom(s, d, l, f, a, n) SDLNet_PS3Result(recvfrom(s, d, l, f, a, n))
#define getsockname(s, a, l)     SDLNet_PS3Result(getsockname(s, a, l))
#define select(n, r, w, e, t)    SDLNet_PS3Result(socketselect(n, r, w, e, t))
#endif

#if defined(__OS2__) && !(defined(__INNOTEK_LIBC__) || defined(__KLIBC__))
typedef int socklen_t;
#elif defined(__USE_W32_SOCKETS) && !defined(IP_MSFILTER_SIZE)
typedef int socklen_t;
#elif 0
/* FIXME: What platforms need this? */
typedef Uint32 socklen_t;
#endif

/* System-dependent definitions */
#ifndef __USE_W32_SOCKETS
#ifdef __OS2__
#define closesocket     soclose
#elif defined(__PS3__)
/* close() doesn't free a socket on the PS3 */
#define closesocket     socketclose
#else  /* !__OS2__ */
#define closesocket close
#endif /* __OS2__ */
#define SOCKET  int
#define INVALID_SOCKET  -1
#define SOCKET_ERROR    -1
#endif /* __USE_W32_SOCKETS */

#ifdef __USE_W32_SOCKETS
#define SDLNet_GetLastError WSAGetLastError
#define SDLNet_SetLastError WSASetLastError
#ifndef EINTR
#define EINTR WSAEINTR
#endif
#else
int SDLNet_GetLastError(void);
void SDLNet_SetLastError(int err);
#endif

