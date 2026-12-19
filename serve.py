#!/usr/bin/env python3
"""Serve dist/ on http://localhost:8080 with Cross-Origin Isolation headers (COOP + COEP),
unlocking SharedArrayBuffer and multi-threaded WebAssembly SIMD workers.
Usage:  python3 serve.py [port]"""
import functools
import http.server
import os
import sys


class IsolatedHandler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        '.wasm': 'application/wasm',
        '.js': 'text/javascript',
        '.mjs': 'text/javascript',
    }

    def end_headers(self):
        self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
        self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        self.send_header('Cross-Origin-Resource-Policy', 'cross-origin')
        self.send_header('Cache-Control', 'no-store')
        super().end_headers()


class ReusableThreadingServer(http.server.ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True


if __name__ == '__main__':
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8080
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dist')
    handler = functools.partial(IsolatedHandler, directory=root)
    print(f'Serving {root} at http://localhost:{port}  (COOP/COEP cross-origin isolated)', flush=True)
    with ReusableThreadingServer(('0.0.0.0', port), handler) as httpd:
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print('\nShutting down.')
