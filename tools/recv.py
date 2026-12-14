import socket, sys
port, out = int(sys.argv[1]), sys.argv[2]
srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("0.0.0.0", port)); srv.listen(1); srv.settimeout(120)
c, a = srv.accept()
n = 0
with open(out, "wb") as f:
    while True:
        d = c.recv(65536)
        if not d: break
        f.write(d); n += len(d)
print(f"received {n} bytes from {a}")
