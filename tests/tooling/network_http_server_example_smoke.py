"""Finite real loopback smoke for the shipped C++ server example."""
import json
import subprocess
import socket
import sys
import threading

flags = subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0
with subprocess.Popen([sys.argv[1], "--port", "0", "--duration-ms", "2000"],
                      stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                      creationflags=flags) as process:
    # Startup can stall before the child writes its first line (e.g. a missing
    # Windows runtime DLL). Do not let the test runner orphan this process.
    watchdog = threading.Timer(10, process.kill)
    watchdog.start()
    try:
        line = process.stdout.readline().strip()
        if not line.startswith("listening_port="):
            raise RuntimeError(f"ARP-HTTP-START: {line!r} (check runtime DLLs)")
        port = int(line.split("=", 1)[1])
        statuses = []
        for request, status, body in [
            (b"GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n", 200, b"healthy"),
            (b"GET /users/a%2Fb?q=raw HTTP/1.1\r\nHost: localhost\r\n\r\n", 200, b"a%2Fb"),
            (b"POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\n\r\necho", 200, b"echo"),
            (b"GET /missing HTTP/1.1\r\nHost: localhost\r\n\r\n", 404, None),
            (b"GET /echo HTTP/1.1\r\nHost: localhost\r\n\r\n", 405, None),
        ]:
            with socket.create_connection(("127.0.0.1", port), timeout=3) as client:
                client.sendall(request)
                wire = bytearray()
                while block := client.recv(4096):
                    wire.extend(block)
                headers, received = bytes(wire).split(b"\r\n\r\n", 1)
                if not headers.startswith(f"HTTP/1.1 {status} ".encode()) or b"Connection: close" not in headers:
                    raise RuntimeError(f"ARP-HTTP-STATUS: {headers!r}")
                if body is not None and (b"X-ARP: cpp-server" not in headers or received != body):
                    raise RuntimeError(f"ARP-HTTP-REPLY: {wire!r}")
                statuses.append(status)
        _, error = process.communicate(timeout=5)
        if process.returncode != 0:
            raise RuntimeError(error)
        print(json.dumps({"statuses": statuses}))
    finally:
        watchdog.cancel()
        watchdog.join()
        if process.poll() is None:
            process.kill()
            process.wait()
