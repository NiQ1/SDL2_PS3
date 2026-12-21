/*
  testnet: checks SDL_net on the PS3 and the Xbox 360 against a partner on
  a PC.

  Usage: testnet.self <PC address> <port> [host name to look up]

  Without arguments (the Xbox 360 doesn't pass them), it reads them from
  testnet.txt next to the program, on one line.

  The PC runs an echo server for TCP on <port> and for UDP on <port>+2, and
  connects to the PS3's TCP server on <port>+1 when the log says it listens.
  The test:
    - starts SDL_net and lists the local addresses
    - resolves the PC's address, a host name, and the PC's address back
    - connects to the PC, sends 4 MB and checks the echo, and measures round
      trips of small messages
    - listens, accepts the PC with a socket set, echoes what it sends
    - sends UDP packets to the PC and checks the echoes
    - opens and closes more sockets than the system has, one at a time
    - stops and starts SDL_net again, and connects once more
  Each check logs "NET ok" or "NET FAILED", and "NET done" at the end.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"
#include "SDL_net.h"
#define BULK_SIZE       (4 * 1024 * 1024)
#define CHUNK_SIZE      (64 * 1024)
#define ROUND_TRIPS     200
#define SERVER_SIZE     (1024 * 1024)
#define UDP_PACKETS     200
#define UDP_SIZE        1400
#define TIMEOUT_MS      10000

static int failures = 0;

static void Check(SDL_bool ok, const char *what)
{
    SDL_Log("NET %s %s", ok ? "ok    " : "FAILED", what);
    if (!ok) {
        ++failures;
    }
}

static const char *AddressString(const IPaddress *address)
{
    static char buffer[32];
    const Uint8 *bytes = (const Uint8 *)&address->host;

    SDL_snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u:%u", bytes[0], bytes[1], bytes[2], bytes[3],
                 SDLNet_Read16(&address->port));
    return buffer;
}

static Uint8 Pattern(Uint32 i)
{
    return (Uint8)((i * 7) ^ (i >> 9));
}

static void LogRate(const char *what, Uint64 elapsed)
{
    const double seconds = (double)elapsed / SDL_GetPerformanceFrequency();
    SDL_Log("NET   %s 1 MB in %.0f ms, %.1f MB/s", what, seconds * 1000.0,
            (SERVER_SIZE / 1048576.0) / seconds);
}

/* Receive exactly len bytes */
static SDL_bool ReceiveAll(TCPsocket sock, Uint8 *data, int len)
{
    while (len > 0) {
        const int got = SDLNet_TCP_Recv(sock, data, len);
        if (got <= 0) {
            return SDL_FALSE;
        }
        data += got;
        len -= got;
    }
    return SDL_TRUE;
}

static void TestTCPClient(IPaddress *pc)
{
    TCPsocket sock = SDLNet_TCP_Open(pc);
    Uint8 *send_buf, *recv_buf;
    Uint32 i;
    Uint64 start, elapsed;
    SDL_bool same = SDL_TRUE;

    Check(sock != NULL, "TCP connect to the PC");
    if (!sock) {
        SDL_Log("NET   %s", SDLNet_GetError());
        return;
    }
    Check(SDLNet_TCP_GetPeerAddress(sock) && SDLNet_TCP_GetPeerAddress(sock)->host == pc->host,
          "TCP peer address");

    send_buf = (Uint8 *)SDL_malloc(BULK_SIZE);
    recv_buf = (Uint8 *)SDL_malloc(BULK_SIZE);
    for (i = 0; i < BULK_SIZE; ++i) {
        send_buf[i] = Pattern(i);
    }

    /* The echo comes back while we send, so send and receive in chunks */
    start = SDL_GetPerformanceCounter();
    for (i = 0; i < BULK_SIZE; i += CHUNK_SIZE) {
        if (SDLNet_TCP_Send(sock, send_buf + i, CHUNK_SIZE) != CHUNK_SIZE ||
            !ReceiveAll(sock, recv_buf + i, CHUNK_SIZE)) {
            same = SDL_FALSE;
            break;
        }
    }
    elapsed = SDL_GetPerformanceCounter() - start;
    if (same && SDL_memcmp(send_buf, recv_buf, BULK_SIZE) != 0) {
        same = SDL_FALSE;
    }
    Check(same, "TCP 4 MB echo");
    SDL_Log("NET   4 MB both ways in %.0f ms, %.1f MB/s each way",
            elapsed * 1000.0 / SDL_GetPerformanceFrequency(),
            (BULK_SIZE / 1048576.0) / ((double)elapsed / SDL_GetPerformanceFrequency()));

    /* Small messages, one at a time */
    start = SDL_GetPerformanceCounter();
    for (i = 0; same && i < ROUND_TRIPS; ++i) {
        Uint8 message[64];
        SDL_memset(message, (int)i, sizeof(message));
        if (SDLNet_TCP_Send(sock, message, sizeof(message)) != (int)sizeof(message) ||
            !ReceiveAll(sock, recv_buf, sizeof(message)) ||
            SDL_memcmp(message, recv_buf, sizeof(message)) != 0) {
            same = SDL_FALSE;
        }
    }
    elapsed = SDL_GetPerformanceCounter() - start;
    Check(same, "TCP small message round trips");
    SDL_Log("NET   %d round trips, %.0f us each", ROUND_TRIPS,
            elapsed * 1000000.0 / SDL_GetPerformanceFrequency() / ROUND_TRIPS);

    SDL_free(send_buf);
    SDL_free(recv_buf);
    SDLNet_TCP_Close(sock);
}

static void TestTCPServer(Uint16 port)
{
    IPaddress any;
    TCPsocket server, client = NULL;
    SDLNet_SocketSet set;
    Uint8 *buf;
    int ready, sent;
    SDL_bool same = SDL_TRUE;
    Uint32 i;
    Uint64 start;

    SDLNet_ResolveHost(&any, NULL, port);
    server = SDLNet_TCP_Open(&any);
    Check(server != NULL, "TCP listen");
    if (!server) {
        SDL_Log("NET   %s", SDLNet_GetError());
        return;
    }

    /* Nobody has connected yet: accept doesn't block */
    Check(SDLNet_TCP_Accept(server) == NULL, "TCP accept without a connection returns at once");

    set = SDLNet_AllocSocketSet(1);
    SDLNet_TCP_AddSocket(set, server);
    SDL_Log("NET listening on port %u", port);
    ready = SDLNet_CheckSockets(set, TIMEOUT_MS);
    Check(ready == 1 && SDLNet_SocketReady(server), "socket set reports the connection");
    if (ready == 1) {
        client = SDLNet_TCP_Accept(server);
    }
    Check(client != NULL, "TCP accept");
    if (client) {
        SDL_Log("NET   accepted %s", AddressString(SDLNet_TCP_GetPeerAddress(client)));

        /* The PC sends SERVER_SIZE bytes of the pattern, then reads them back */
        buf = (Uint8 *)SDL_malloc(SERVER_SIZE);
        start = SDL_GetPerformanceCounter();
        if (!ReceiveAll(client, buf, SERVER_SIZE)) {
            same = SDL_FALSE;
        }
        LogRate("received", SDL_GetPerformanceCounter() - start);
        for (i = 0; same && i < SERVER_SIZE; ++i) {
            if (buf[i] != Pattern(i)) {
                same = SDL_FALSE;
            }
        }
        Check(same, "TCP receive 1 MB from the PC");
        start = SDL_GetPerformanceCounter();
        sent = SDLNet_TCP_Send(client, buf, SERVER_SIZE);
        LogRate("sent", SDL_GetPerformanceCounter() - start);
        Check(sent == SERVER_SIZE, "TCP send 1 MB to the PC");
        SDL_free(buf);

        /* The PC closes the connection: a read returns 0 */
        {
            Uint8 byte;
            Check(SDLNet_TCP_Recv(client, &byte, 1) <= 0, "TCP read after the PC closed");
        }
        SDLNet_TCP_Close(client);
    }
    SDLNet_FreeSocketSet(set);
    SDLNet_TCP_Close(server);
}

static void TestUDP(IPaddress *pc)
{
    UDPsocket sock = SDLNet_UDP_Open(0);
    UDPpacket *out, *in;
    SDLNet_SocketSet set;
    int sent = 0, received = 0, good = 0, i;
    Uint64 start;

    Check(sock != NULL, "UDP open");
    if (!sock) {
        SDL_Log("NET   %s", SDLNet_GetError());
        return;
    }
    out = SDLNet_AllocPacket(UDP_SIZE);
    in = SDLNet_AllocPacket(UDP_SIZE);
    set = SDLNet_AllocSocketSet(1);
    SDLNet_UDP_AddSocket(set, sock);

    /* Nothing has arrived: a receive returns at once */
    Check(SDLNet_UDP_Recv(sock, in) == 0, "UDP receive without a packet returns at once");

    start = SDL_GetTicks64();
    for (i = 0; i < UDP_PACKETS; ++i) {
        int j;

        out->address = *pc;
        out->len = (i % 2) ? UDP_SIZE : 32;
        for (j = 0; j < out->len; ++j) {
            out->data[j] = (Uint8)(i + j);
        }
        if (SDLNet_UDP_Send(sock, -1, out)) {
            ++sent;
        }

        /* Wait for the echo, so the PC's buffers don't overflow */
        while (SDLNet_CheckSockets(set, 1000) > 0 && SDLNet_UDP_Recv(sock, in) > 0) {
            ++received;
            if (in->len == out->len && SDL_memcmp(in->data, out->data, out->len) == 0 &&
                in->address.host == pc->host && in->address.port == pc->port) {
                ++good;
                break;
            }
        }
    }
    SDL_Log("NET   UDP: %d sent, %d received, %d matched, in %d ms", sent, received, good,
            (int)(SDL_GetTicks64() - start));
    Check(sent == UDP_PACKETS, "UDP send");
    Check(good >= UDP_PACKETS * 95 / 100, "UDP echoes (95% or more)");

    SDLNet_FreeSocketSet(set);
    SDLNet_FreePacket(out);
    SDLNet_FreePacket(in);
    SDLNet_UDP_Close(sock);
}

/* Closed sockets must be freed, or this runs out of them */
static void TestSocketReuse(void)
{
    int i;

    for (i = 0; i < 500; ++i) {
        UDPsocket sock = SDLNet_UDP_Open(0);
        if (!sock) {
            SDL_Log("NET   socket %d: %s", i, SDLNet_GetError());
            break;
        }
        SDLNet_UDP_Close(sock);
    }
    Check(i == 500, "open and close 500 sockets");
}

/* The arguments from testnet.txt next to the program, separated by spaces */
static int ReadArguments(char *argv[], int max)
{
    static char line[256];
    char *base = SDL_GetBasePath();
    char *path = NULL;
    SDL_RWops *file;
    size_t len = 0;
    int argc = 1;
    char *p;

    if (base) {
        SDL_asprintf(&path, "%stestnet.txt", base);
        SDL_free(base);
    }
    file = path ? SDL_RWFromFile(path, "rb") : NULL;
    SDL_free(path);
    if (file) {
        len = SDL_RWread(file, line, 1, sizeof(line) - 1);
        SDL_RWclose(file);
    }
    line[len] = '\0';
    for (p = line; *p && argc < max;) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            *p++ = '\0';
        }
        if (*p) {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
                ++p;
            }
            if (*p) {
                *p++ = '\0';
            }
        }
    }
    return argc;
}

int main(int argc, char *argv[])
{
    IPaddress pc, addresses[8];
    Uint16 port;
    int count, i;
    char *file_argv[5] = { "testnet", NULL, NULL, NULL, NULL };

    if (argc < 2) {
        argc = ReadArguments(file_argv, 4);
        argv = file_argv;
    }
    if (argc < 3) {
        SDL_Log("NET usage: testnet <PC address> <port> [host name]");
        return 1;
    }
    port = (Uint16)SDL_atoi(argv[2]);
    if (SDL_Init(0) < 0) {
        SDL_Log("NET SDL_Init failed: %s", SDL_GetError());
        return 1;
    }

    Check(SDLNet_Init() == 0, "SDLNet_Init");
    count = SDLNet_GetLocalAddresses(addresses, SDL_arraysize(addresses));
    SDL_Log("NET   %d local addresses", count);
    for (i = 0; i < count && i < (int)SDL_arraysize(addresses); ++i) {
        SDL_Log("NET     %s", AddressString(&addresses[i]));
    }
    Check(count > 0, "SDLNet_GetLocalAddresses");

    Check(SDLNet_ResolveHost(&pc, argv[1], port) == 0, "resolve the PC's address");
    SDL_Log("NET   PC is %s", AddressString(&pc));
    if (argc > 3) {
        IPaddress named;
        const int result = SDLNet_ResolveHost(&named, argv[3], 80);
        Check(result == 0, "resolve a host name");
        if (result == 0) {
            SDL_Log("NET   %s is %s", argv[3], AddressString(&named));
        }
    }
    {
        const Uint64 start = SDL_GetTicks64();
        const char *name = SDLNet_ResolveIP(&pc);
        Check(name != NULL, "resolve the PC's address back to a name");
        SDL_Log("NET   PC's name: %s (%d ms)", name ? name : "(none)", (int)(SDL_GetTicks64() - start));
    }

    TestTCPClient(&pc);
    TestTCPServer((Uint16)(port + 1));
    {
        IPaddress udp = pc;
        SDLNet_Write16((Uint16)(port + 2), &udp.port);
        TestUDP(&udp);
    }

    TestSocketReuse();

    SDLNet_Quit();
    Check(SDLNet_Init() == 0, "SDLNet_Init again");
    {
        TCPsocket sock = SDLNet_TCP_Open(&pc);
        Check(sock != NULL, "TCP connect after starting again");
        if (sock) {
            Uint8 msg[4] = { 1, 2, 3, 4 }, reply[4];
            Check(SDLNet_TCP_Send(sock, msg, 4) == 4 && ReceiveAll(sock, reply, 4) &&
                  SDL_memcmp(msg, reply, 4) == 0, "TCP echo after starting again");
            SDLNet_TCP_Close(sock);
        }
    }
    SDLNet_Quit();

    SDL_Log("NET %d failures", failures);
    SDL_Log("NET done");
    SDL_Quit();
    return 0;
}
