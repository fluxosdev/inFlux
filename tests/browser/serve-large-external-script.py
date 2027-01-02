"""Run on the QEMU host and open http://10.0.2.2:18767/ in the guest browser."""

import gzip
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


MIB = 1024 * 1024
FIXTURE = Path(__file__).with_name('large-external-script.html').read_bytes()


def script(size, marker):
    tail = f'\nglobalThis.largeScriptTail = "{marker}";\n'.encode()
    return gzip.compress(b'//' + b' ' * (size - len(tail) - 2) + tail, compresslevel=1)


SCRIPTS = {
    '/large.js': script(12 * MIB, 'large'),
    '/at-limit.js': script(32 * MIB, 'at-limit'),
    '/over-limit.js': script(32 * MIB + 1, 'over-limit'),
    '/empty.js': gzip.compress(b''),
}


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == '/':
            content, media_type = FIXTURE, 'text/html; charset=utf-8'
        elif self.path in SCRIPTS:
            content, media_type = SCRIPTS[self.path], 'text/javascript'
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header('Content-Type', media_type)
        self.send_header('Content-Length', str(len(content)))
        if self.path in SCRIPTS:
            self.send_header('Content-Encoding', 'gzip')
        self.end_headers()
        try:
            self.wfile.write(content)
        except (BrokenPipeError, ConnectionResetError):
            pass


if __name__ == '__main__':
    with ThreadingHTTPServer(('127.0.0.1', 18767), Handler) as server:
        server.serve_forever()
