"""Local development server for the ARP Wasm game."""
import argparse
import functools
import http.server
from pathlib import Path


class Handler(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
        self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        self.send_header('Cache-Control', 'no-cache')
        super().end_headers()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, default=8098)
    parser.add_argument('--directory', type=Path, default=Path(__file__).resolve().parents[2] / 'build/web-webgpu-debug')
    args = parser.parse_args()
    with http.server.ThreadingHTTPServer(('127.0.0.1', args.port), functools.partial(Handler, directory=str(args.directory.resolve()))) as server:
        print(f'http://127.0.0.1:{server.server_port}/arp_jimao.html', flush=True)
        server.serve_forever()
