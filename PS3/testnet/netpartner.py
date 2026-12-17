"""PC side of PS3/testnet: TCP echo on PORT, UDP echo on PORT+2, and connects to
the PS3's server on PORT+1 when the PS3's log says it listens. The PS3's
address is taken from its first connection.

Usage: netpartner.py <port> <ps3 log file> <seconds>

Start it first, then run testnet with ps3run, writing its output to the log
file, for example:
  python netpartner.py 47000 net.txt 90
  ps3run -r -p -e "NET done" testnet.self <PC address> 47000 > net.txt"""
import socket, sys, threading, time

PORT = int(sys.argv[1])
LOG = sys.argv[2]
DURATION = float(sys.argv[3])
SERVER_SIZE = 1024 * 1024
ps3_address = [None]


def log(*a):
    print('partner:', *a, flush=True)


def pattern(n):
    return bytes((((i * 7) ^ (i >> 9)) & 0xFF) for i in range(n))


def echo(conn, addr):
    total = 0
    try:
        while True:
            data = conn.recv(65536)
            if not data:
                break
            conn.sendall(data)
            total += len(data)
    except OSError as e:
        log('tcp echo error', e)
    conn.close()
    log('tcp echo from %s done, %d bytes' % (addr[0], total))


def tcp_server():
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('', PORT))
    s.listen(5)
    while True:
        conn, addr = s.accept()
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        if ps3_address[0] is None:
            ps3_address[0] = addr[0]
        log('tcp connection from', addr)
        threading.Thread(target=echo, args=(conn, addr), daemon=True).start()


def udp_server():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('', PORT + 2))
    n = 0
    while True:
        data, addr = s.recvfrom(65536)
        s.sendto(data, addr)
        n += 1
        if n in (1, 100, 200):
            log('udp echoed %d packets from %s' % (n, addr))


def client():
    seen = 0
    while True:
        try:
            text = open(LOG, encoding='utf-8', errors='replace').read()
        except OSError:
            text = ''
        if text.count('NET listening on port') > seen:
            seen += 1
            break
        time.sleep(0.1)
    host = ps3_address[0]
    log('connecting to the PS3 at %s:%d' % (host, PORT + 1))
    data = pattern(SERVER_SIZE)
    try:
        c = socket.create_connection((host, PORT + 1), timeout=10)
        c.sendall(data)
        back = b''
        while len(back) < SERVER_SIZE:
            chunk = c.recv(65536)
            if not chunk:
                break
            back += chunk
        log('PS3 server echo', 'ok' if back == data else 'MISMATCH (%d bytes)' % len(back))
        c.close()
    except OSError as e:
        log('client error', e)


for f in (tcp_server, udp_server, client):
    threading.Thread(target=f, daemon=True).start()
time.sleep(DURATION)
