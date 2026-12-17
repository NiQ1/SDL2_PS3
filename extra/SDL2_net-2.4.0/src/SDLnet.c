/*
  SDL_net:  An example cross-platform network library for use with SDL
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>
  Copyright (C) 2012 Simeon Maxein <smaxein@googlemail.com>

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

#include "SDLnetsys.h"
#include "SDL_net.h"

#ifdef WITHOUT_SDL
#include <string.h>
#include <stdarg.h>
#endif

#if defined(SDL_BUILD_MAJOR_VERSION) && defined(SDL_COMPILE_TIME_ASSERT)
SDL_COMPILE_TIME_ASSERT(SDL_BUILD_MAJOR_VERSION,
                        SDL_NET_MAJOR_VERSION == SDL_BUILD_MAJOR_VERSION);
SDL_COMPILE_TIME_ASSERT(SDL_BUILD_MINOR_VERSION,
                        SDL_NET_MINOR_VERSION == SDL_BUILD_MINOR_VERSION);
SDL_COMPILE_TIME_ASSERT(SDL_BUILD_MICRO_VERSION,
                        SDL_NET_PATCHLEVEL == SDL_BUILD_MICRO_VERSION);
#endif

#if defined(SDL_COMPILE_TIME_ASSERT)
SDL_COMPILE_TIME_ASSERT(SDL_NET_MAJOR_VERSION_min, SDL_NET_MAJOR_VERSION >= 0);
/* Limited only by the need to fit in SDL_version */
SDL_COMPILE_TIME_ASSERT(SDL_NET_MAJOR_VERSION_max, SDL_NET_MAJOR_VERSION <= 255);

SDL_COMPILE_TIME_ASSERT(SDL_NET_MINOR_VERSION_min, SDL_NET_MINOR_VERSION >= 0);
/* Limited only by the need to fit in SDL_version */
SDL_COMPILE_TIME_ASSERT(SDL_NET_MINOR_VERSION_max, SDL_NET_MINOR_VERSION <= 255);

SDL_COMPILE_TIME_ASSERT(SDL_NET_PATCHLEVEL_min, SDL_NET_PATCHLEVEL >= 0);
/* Limited by its encoding in SDL_VERSIONNUM and in the ABI versions */
SDL_COMPILE_TIME_ASSERT(SDL_NET_PATCHLEVEL_max, SDL_NET_PATCHLEVEL <= 99);
#endif

const SDLNet_version *SDLNet_Linked_Version(void)
{
    static SDLNet_version linked_version;
    SDL_NET_VERSION(&linked_version);
    return(&linked_version);
}

/* Since the UNIX/Win32/BeOS code is so different from MacOS,
   we'll just have two completely different sections here.
*/
static int SDLNet_started = 0;

#ifdef __PS3__
/* What SDLNet_Init() started, so SDLNet_Quit() only undoes that */
static SDL_bool SDLNet_ps3_loaded_module = SDL_FALSE;
static SDL_bool SDLNet_ps3_started_network = SDL_FALSE;
#endif

#if !defined(__USE_W32_SOCKETS) && !defined(__PS3__)
#include <signal.h>
#endif

#ifndef __USE_W32_SOCKETS

int SDLNet_GetLastError(void)
{
    #if defined(__OS2__) && !defined(__EMX__)
    return sock_errno();
    #elif defined(__PS3__)
    /* The sockets have their own error numbers */
    return (sys_net_errno == SYS_NET_EINTR) ? EINTR : sys_net_errno;
    #else
    return errno;
    #endif
}

void SDLNet_SetLastError(int err)
{
    #if defined(__OS2__) && !defined(__EMX__)
    (void) err; /* FIXME: OS2 doesn't have a function to reset socket errno */
    #elif defined(__PS3__)
    sys_net_errno = (err == EINTR) ? SYS_NET_EINTR : err;
    #else
    errno = err;
    #endif
}

#endif

static char errorbuf[1024];

void SDLCALL SDLNet_SetError(const char *fmt, ...)
{
    va_list argp;
    va_start(argp, fmt);
    SDL_vsnprintf(errorbuf, sizeof(errorbuf), fmt, argp);
    va_end(argp);
#ifndef WITHOUT_SDL
    SDL_SetError("%s", errorbuf);
#endif
}

const char * SDLCALL SDLNet_GetError(void)
{
#ifdef WITHOUT_SDL
    return errorbuf;
#else
    return SDL_GetError();
#endif
}

/* Initialize/Cleanup the network API */
int  SDLNet_Init(void)
{
    if ( !SDLNet_started ) {
#ifdef __USE_W32_SOCKETS
        /* Start up the windows networking */
        WORD version_wanted = MAKEWORD(1,1);
        WSADATA wsaData;
#ifdef SDLNET_XBOX360
        /* XNet has to be started before Winsock. Without bypassing security
           only Xbox Live secured connections work; bypassing it only works
           on development kits. */
        XNetStartupParams xnsp;

        SDL_zero(xnsp);
        xnsp.cfgSizeOfStruct = sizeof(xnsp);
        xnsp.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
        if ( XNetStartup(&xnsp) != 0 ) {
            SDLNet_SetError("Couldn't initialize XNet");
            return(-1);
        }
        version_wanted = MAKEWORD(2,2);
#endif

        if ( WSAStartup(version_wanted, &wsaData) != 0 ) {
            SDLNet_SetError("Couldn't initialize Winsock 1.1\n");
            return(-1);
        }
#elif defined(__OS2__) && !defined(__EMX__)
        if (sock_init() < 0) {
            SDLNet_SetError("Couldn't initialize IBM OS/2 sockets");
            return(-1);
        }
#elif defined(__PS3__)
        /* Load the network module and start the network stack, unless the
           application already did. No signals on the PS3. */
        if ( cellSysmoduleIsLoaded(CELL_SYSMODULE_NET) != CELL_SYSMODULE_LOADED ) {
            if ( cellSysmoduleLoadModule(CELL_SYSMODULE_NET) != CELL_OK ) {
                SDLNet_SetError("Couldn't load the network module");
                return(-1);
            }
            SDLNet_ps3_loaded_module = SDL_TRUE;
        }
        if ( sys_net_initialize_network() == 0 ) {
            SDLNet_ps3_started_network = SDL_TRUE;
        } else if ( SDLNet_ps3_loaded_module ) {
            /* We loaded the module, so nobody else started the network */
            cellSysmoduleUnloadModule(CELL_SYSMODULE_NET);
            SDLNet_ps3_loaded_module = SDL_FALSE;
            SDLNet_SetError("Couldn't initialize the network");
            return(-1);
        } /* else the application already started the network */
#else
        /* SIGPIPE is generated when a remote socket is closed */
        void (*handler)(int);
        handler = signal(SIGPIPE, SIG_IGN);
        if ( handler != SIG_DFL ) {
            signal(SIGPIPE, handler);
        }
#endif
    }
    ++SDLNet_started;
    return(0);
}

void SDLNet_Quit(void)
{
    if ( SDLNet_started == 0 ) {
        return;
    }
    if ( --SDLNet_started == 0 ) {
#ifdef __USE_W32_SOCKETS
        /* Clean up windows networking */
        if ( WSACleanup() == SOCKET_ERROR ) {
            if ( WSAGetLastError() == WSAEINPROGRESS ) {
                WSACleanup();
            }
        }
#ifdef SDLNET_XBOX360
        XNetCleanup();
#endif
#elif defined(__OS2__) && !defined(__EMX__)
        /* -- nothing */
#elif defined(__PS3__)
        if ( SDLNet_ps3_started_network ) {
            sys_net_finalize_network();
            SDLNet_ps3_started_network = SDL_FALSE;
        }
        if ( SDLNet_ps3_loaded_module ) {
            cellSysmoduleUnloadModule(CELL_SYSMODULE_NET);
            SDLNet_ps3_loaded_module = SDL_FALSE;
        }
#else
        /* Restore the SIGPIPE handler */
        void (*handler)(int);
        handler = signal(SIGPIPE, SIG_DFL);
        if ( handler != SIG_IGN ) {
            signal(SIGPIPE, handler);
        }
#endif
    }
}

/* Resolve a host name and port to an IP address in network form */
int SDLNet_ResolveHost(IPaddress *address, const char *host, Uint16 port)
{
    int retval = 0;

    /* Perform the actual host resolution */
    if ( host == NULL ) {
        address->host = INADDR_ANY;
    } else {
        address->host = inet_addr(host);
        if ( address->host == INADDR_NONE ) {
#ifdef SDLNET_XBOX360
            /* There's no gethostbyname(); XNet does DNS asynchronously */
            XNDNS *dns = NULL;

            retval = -1;
            if ( XNetDnsLookup(host, NULL, &dns) == 0 && dns ) {
                while ( dns->iStatus == WSAEINPROGRESS ) {
                    SDL_Delay(5);
                }
                if ( dns->iStatus == 0 && dns->cina > 0 ) {
                    address->host = dns->aina[0].s_addr;
                    retval = 0;
                }
                XNetDnsRelease(dns);
            }
#else
            struct hostent *hp;

            hp = gethostbyname(host);
            if ( hp ) {
                SDL_memcpy(&address->host,hp->h_addr_list[0],hp->h_length);
            } else {
                retval = -1;
            }
#endif
        }
    }
    address->port = SDLNet_Read16(&port);

    /* Return the status */
    return(retval);
}

/* Resolve an ip address to a host name in canonical form.
   If the ip couldn't be resolved, this function returns NULL,
   otherwise a pointer to a static buffer containing the hostname
   is returned.  Note that this function is not thread-safe.
*/
/* Written by Miguel Angel Blanch.
 * Main Programmer of Arianne RPG.
 * http://come.to/arianne_rpg
 */
const char *SDLNet_ResolveIP(const IPaddress *ip)
{
#ifdef SDLNET_XBOX360
    /* No reverse DNS on the Xbox 360, return the address as a string */
    static char buffer[16];
    const Uint8 *bytes = (const Uint8 *)&ip->host;

    SDL_snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
    return buffer;
#else
    struct hostent *hp;
    struct in_addr in;

    hp = gethostbyaddr((const char *)&ip->host, sizeof(ip->host), AF_INET);
    if ( hp != NULL ) {
        return hp->h_name;
    }

    in.s_addr = ip->host;
    return inet_ntoa(in);
#endif
}

int SDLNet_GetLocalAddresses(IPaddress *addresses, int maxcount)
{
    int count = 0;
#ifdef SIOCGIFCONF
/* Defined on Mac OS X */
#ifndef _SIZEOF_ADDR_IFREQ
#define _SIZEOF_ADDR_IFREQ sizeof
#endif
    SOCKET sock;
    struct ifconf conf;
    char data[4096];
    struct ifreq *ifr;
    struct sockaddr_in *sock_addr;

    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if ( sock == INVALID_SOCKET ) {
        return 0;
    }

    conf.ifc_len = sizeof(data);
    conf.ifc_buf = (caddr_t) data;
    if ( ioctl(sock, SIOCGIFCONF, &conf) < 0 ) {
        closesocket(sock);
        return 0;
    }

    ifr = (struct ifreq*)data;
    while ((char*)ifr < data+conf.ifc_len) {
        if (ifr->ifr_addr.sa_family == AF_INET) {
            if (count < maxcount) {
                sock_addr = (struct sockaddr_in*)&ifr->ifr_addr;
                addresses[count].host = sock_addr->sin_addr.s_addr;
                addresses[count].port = sock_addr->sin_port;
            }
            ++count;
        }
        ifr = (struct ifreq*)((char*)ifr + _SIZEOF_ADDR_IFREQ(*ifr));
    }
    closesocket(sock);
#elif defined(__PS3__)
    /* The network control library knows the address, once there is one */
    SDL_bool loaded_module = SDL_FALSE;
    int result;

    if ( cellSysmoduleIsLoaded(CELL_SYSMODULE_NETCTL) != CELL_SYSMODULE_LOADED ) {
        if ( cellSysmoduleLoadModule(CELL_SYSMODULE_NETCTL) != CELL_OK ) {
            return 0;
        }
        loaded_module = SDL_TRUE;
    }
    result = cellNetCtlInit();
    if ( result == 0 || result == (int)CELL_NET_CTL_ERROR_NOT_TERMINATED ) {
        int state;
        union CellNetCtlInfo info;

        if ( cellNetCtlGetState(&state) == 0 && state == CELL_NET_CTL_STATE_IPObtained &&
             cellNetCtlGetInfo(CELL_NET_CTL_INFO_IP_ADDRESS, &info) == 0 ) {
            if ( count < maxcount ) {
                addresses[count].host = inet_addr(info.ip_address);
                addresses[count].port = 0;
            }
            ++count;
        }
        if ( result == 0 ) {
            /* The application didn't use the library already */
            cellNetCtlTerm();
        }
    }
    if ( loaded_module ) {
        cellSysmoduleUnloadModule(CELL_SYSMODULE_NETCTL);
    }
#elif defined(SDLNET_XBOX360)
    XNADDR xna;
    const DWORD status = XNetGetTitleXnAddr(&xna);

    if ( status != XNET_GET_XNADDR_PENDING && !(status & XNET_GET_XNADDR_NONE) ) {
        if ( count < maxcount ) {
            addresses[count].host = xna.ina.s_addr;
            addresses[count].port = 0;
        }
        ++count;
    }
#elif defined(__WIN32__)
    PIP_ADAPTER_INFO pAdapterInfo;
    PIP_ADAPTER_INFO pAdapter;
    PIP_ADDR_STRING pAddress;
    DWORD dwRetVal = 0;
    ULONG ulOutBufLen = sizeof (IP_ADAPTER_INFO);

    pAdapterInfo = (IP_ADAPTER_INFO *) SDL_malloc(sizeof (IP_ADAPTER_INFO));
    if (pAdapterInfo == NULL) {
        return 0;
    }

    if ((dwRetVal = GetAdaptersInfo(pAdapterInfo, &ulOutBufLen)) == ERROR_BUFFER_OVERFLOW) {
        PIP_ADAPTER_INFO pAdapterInfoTmp = (PIP_ADAPTER_INFO) SDL_realloc(pAdapterInfo, ulOutBufLen);
        if (pAdapterInfoTmp == NULL) {
            SDL_free(pAdapterInfo);
            return 0;
        }
        pAdapterInfo = pAdapterInfoTmp;
        dwRetVal = GetAdaptersInfo(pAdapterInfo, &ulOutBufLen);
    }

    if (dwRetVal == NO_ERROR) {
        for (pAdapter = pAdapterInfo; pAdapter; pAdapter = pAdapter->Next) {
            for (pAddress = &pAdapter->IpAddressList; pAddress; pAddress = pAddress->Next) {
                if (count < maxcount) {
                    addresses[count].host = inet_addr(pAddress->IpAddress.String);
                    addresses[count].port = 0;
                }
                ++count;
            }
        }
    }
    SDL_free(pAdapterInfo);
#endif
    return count;
}

/* function versions for binary compatibility */

#undef SDLNet_Write16
#undef SDLNet_Write32
#undef SDLNet_Read16
#undef SDLNet_Read32

/* Write a 16/32 bit value to network packet buffer */
extern DECLSPEC void SDLCALL SDLNet_Write16(Uint16 value, void *area);
extern DECLSPEC void SDLCALL SDLNet_Write32(Uint32 value, void *area);

/* Read a 16/32 bit value from network packet buffer */
extern DECLSPEC Uint16 SDLCALL SDLNet_Read16(const void *area);
extern DECLSPEC Uint32 SDLCALL SDLNet_Read32(const void *area);

void  SDLNet_Write16(Uint16 value, void *areap)
{
    _SDLNet_Write16(value, areap);
}

void   SDLNet_Write32(Uint32 value, void *areap)
{
    _SDLNet_Write32(value, areap);
}

Uint16 SDLNet_Read16(const void *areap)
{
    return _SDLNet_Read16(areap);
}

Uint32 SDLNet_Read32(const void *areap)
{
    return _SDLNet_Read32(areap);
}
