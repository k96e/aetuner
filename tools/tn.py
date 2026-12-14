import socket, sys, time

HOST = sys.argv[1] if len(sys.argv) > 1 else "192.168.1.138"
CMDS = sys.argv[2:] or ["uname -a"]
IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240

s = socket.create_connection((HOST, 23), timeout=5)
s.settimeout(0.5)

def read(wait=1.5):
    out = bytearray()
    end = time.time() + wait
    while time.time() < end:
        try:
            d = s.recv(4096)
        except socket.timeout:
            continue
        if not d:
            break
        i = 0
        while i < len(d):
            b = d[i]
            if b == IAC and i + 1 < len(d):
                c = d[i + 1]
                if c in (DO, DONT, WILL, WONT) and i + 2 < len(d):
                    opt = d[i + 2]
                    if c == DO:
                        s.sendall(bytes([IAC, WONT, opt]))
                    elif c == WILL:
                        s.sendall(bytes([IAC, DO if opt in (1, 3) else DONT, opt]))
                    i += 3
                    continue
                if c == SB:
                    j = d.find(bytes([IAC, SE]), i)
                    i = j + 2 if j >= 0 else len(d)
                    continue
                i += 2
                continue
            out.append(b)
            i += 1
    return out.decode(errors="replace")

buf = read(2)
sys.stdout.write(buf)
if "login" in buf.lower():
    s.sendall(b"root\r\n")
    buf = read(2)
    sys.stdout.write(buf)
    if "password" in buf.lower():
        s.sendall(b"\r\n")
        sys.stdout.write(read(2))
for c in CMDS:
    s.sendall(c.encode() + b"\r\n")
    sys.stdout.write(read(2))
s.sendall(b"exit\r\n")
s.close()
