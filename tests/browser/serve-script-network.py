"""On the QEMU host, serve the script networking fixture on two distinct origins.

Run this script, then open http://10.0.2.2:18765/ in the guest browser.
The page and the guest's terminal report PASS or FAIL.
"""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Thread
from time import sleep


FIXTURE = Path(__file__).with_name('script-network.html').read_bytes()


class Handler(BaseHTTPRequestHandler):
    def reply(self, data=b'', status=200, fields=(), length=None):
        self.send_response(status)
        self.send_header('Content-Length', str(len(data) if length is None else length))
        for name, value in fields:
            self.send_header(name, value)
        self.end_headers()
        if self.command == 'HEAD':
            return
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def cors_headers(self):
        return [('Access-Control-Allow-Origin', '*'), ('Access-Control-Expose-Headers', 'x-fixture'),
                ('X-Fixture', 'yes'), ('X-Hidden', 'hidden')]

    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/':
            self.reply(FIXTURE, fields=[('Content-Type', 'text/html; charset=utf-8')])
        elif path == '/json':
            self.reply(b'{"fixture":true}', fields=[('Content-Type', 'application/json'),
                                                    ('X-Fixture', 'yes'), ('Set-Cookie', 'fixture=yes; Path=/')])
        elif path in ('/cookie', '/cors-cookie'):
            self.reply(self.headers.get('Cookie', '').encode(), fields=self.cors_headers())
        elif path == '/redirect':
            self.reply(status=303, fields=[('Location', '/json')])
        elif path == '/redirect-cross':
            self.reply(status=302, fields=[('Location', 'http://10.0.2.2:18766/cors')])
        elif path == '/cors':
            self.reply(b'{}', fields=self.cors_headers())
        elif path == '/denied':
            self.reply(b'unexposed')
        elif path in ('/slow', '/nav-slow'):
            sleep(1)
            self.reply(b'late')
        elif path == '/slow-body':
            self.send_response(200)
            self.send_header('Content-Length', '4')
            self.end_headers()
            try:
                self.wfile.write(b'la')
                self.wfile.flush()
                sleep(1)
                self.wfile.write(b'te')
            except (BrokenPipeError, ConnectionResetError):
                pass
        elif path == '/big':
            self.send_response(200)
            self.send_header('Content-Length', str(9 * 1024 * 1024))
            self.end_headers()
            chunk = b'A' * (64 * 1024)
            try:
                for _ in range(9 * 16):
                    self.wfile.write(chunk)
            except (BrokenPipeError, ConnectionResetError):
                pass
        elif path == '/navigate':
            self.reply(b'''<!doctype html><script>
                fetch('/nav-slow').catch(() => {});
                setTimeout(() => location.assign('/arrived'), 80);
                </script>''', fields=[('Content-Type', 'text/html')])
        elif path == '/arrived':
            self.reply(b'<script>console.log("PASS reached replacement document")</script>',
                       fields=[('Content-Type', 'text/html')])
        elif path == '/incomplete':
            self.reply(b'short', length=10)
        else:
            self.reply(status=404)

    def do_HEAD(self):
        self.do_GET()

    def do_POST(self):
        data = self.rfile.read(int(self.headers.get('Content-Length', '0')))
        if self.path in ('/echo', '/cors'):
            self.reply(data, fields=self.cors_headers())
        else:
            self.do_GET()

    def do_OPTIONS(self):
        self.reply(status=204, fields=self.cors_headers() + [
            ('Access-Control-Allow-Methods', 'POST'),
            ('Access-Control-Allow-Headers', 'content-type, x-fixture-request'),
        ])


if __name__ == '__main__':
    with ThreadingHTTPServer(('127.0.0.1', 18765), Handler) as same_origin, \
         ThreadingHTTPServer(('127.0.0.1', 18766), Handler) as cross_origin:
        Thread(target=cross_origin.serve_forever, daemon=True).start()
        same_origin.serve_forever()
