# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Local helper for generating Opus test streams in a browser.

Serves this folder (record.html, encode.html) on http://127.0.0.1:PORT/ and
stores what a page POSTs to /upload?name=FILE next to this script. Only
binds to 127.0.0.1. Usage: python server.py [PORT]
"""
import http.server, os, re, sys, urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k):
        super().__init__(*a, directory=HERE, **k)

    def do_POST(self):
        url = urllib.parse.urlparse(self.path)
        name = urllib.parse.parse_qs(url.query).get('name', [''])[0]
        if url.path != '/upload' or not re.fullmatch(r'[A-Za-z0-9_.-]{1,64}', name):
            self.send_error(400)
            return
        n = int(self.headers.get('Content-Length', '0'))
        data = self.rfile.read(n)
        with open(os.path.join(HERE, name), 'wb') as f:
            f.write(data)
        self.send_response(200)
        self.send_header('Content-Type', 'text/plain')
        self.end_headers()
        self.wfile.write(b'saved %d bytes' % len(data))


port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
http.server.ThreadingHTTPServer(('127.0.0.1', port), Handler).serve_forever()
