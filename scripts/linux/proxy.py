# A minimal HTTP proxy (plain GET and CONNECT) for building the container image on a Mac whose
# containers reach the host but not the internet (vmnet NAT blocked, e.g. by a VPN). It accepts
# connections from the container subnet only. Used by scripts/linux-test.sh with BRS_HOST_PROXY=1.
#   python3 -I proxy.py <port> <allowed network, e.g. 192.168.64.0/24>
import ipaddress
import socket
import sys
import threading


def pipe(a, b):
    try:
        while data := a.recv(65536):
            b.sendall(data)
    except OSError:
        pass
    finally:
        for s in (a, b):
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


def handle(client):
    try:
        data = b""
        while b"\r\n\r\n" not in data:
            chunk = client.recv(65536)
            if not chunk:
                return
            data += chunk
        head, rest = data.split(b"\r\n\r\n", 1)
        lines = head.split(b"\r\n")
        method, target, version = lines[0].split(b" ", 2)
        if method == b"CONNECT":
            host, port = target.rsplit(b":", 1)
            upstream = socket.create_connection((host.decode(), int(port)), timeout=30)
            client.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")
        else:
            hostport, _, path = target.split(b"://", 1)[1].partition(b"/")
            host, _, port = hostport.partition(b":")
            upstream = socket.create_connection((host.decode(), int(port or 80)), timeout=30)
            headers = [h for h in lines[1:] if not h.lower().startswith(b"proxy-")]
            upstream.sendall(b" ".join([method, b"/" + path, version]) + b"\r\n" + b"\r\n".join(headers) + b"\r\n\r\n" + rest)
        upstream.settimeout(None)
        client.settimeout(None)
        threading.Thread(target=pipe, args=(upstream, client), daemon=True).start()
        pipe(client, upstream)
    except Exception as e:
        print("proxy:", e, file=sys.stderr)
        client.close()


def main():
    port, allowed = int(sys.argv[1]), ipaddress.ip_network(sys.argv[2])
    server = socket.socket()
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("0.0.0.0", port))
    server.listen(64)
    while True:
        client, (addr, _) = server.accept()
        if ipaddress.ip_address(addr) not in allowed:
            client.close()
            continue
        threading.Thread(target=handle, args=(client,), daemon=True).start()


main()
