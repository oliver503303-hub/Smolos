#!/usr/bin/env python3
"""Test web site for the SmolOS Web Browser (tools/qemu_browser.txt,
tools/test_browser.sh).

    python3 tools/browser_testsite.py OUTDIR [--host-ip 10.0.2.2]

Starts, all on 0.0.0.0:
  18090  plain http
  18443  https, certificate for <host-ip> and 'smoltest.example' signed by a
         test CA made here (OUTDIR/ca.pem; install it into C:\\system\\certs)
  18444  https with a self-signed certificate (the browser must warn)
  18445  https, CA-signed but for the wrong name (must fail, no bypass)
  18446  https, TLS 1.3 only (must fail with a clear message)
Every request is logged to OUTDIR/requests.log (method, path, headers,
body), which the tests read back.
"""
import gzip
import hashlib
import http.server
import io
import json
import os
import socketserver
import ssl
import subprocess
import sys
import threading
import time
import urllib.parse

OUT = sys.argv[1] if len(sys.argv) > 1 else '/tmp/testsite'
HOST_IP = '10.0.2.2'
if '--host-ip' in sys.argv:
    HOST_IP = sys.argv[sys.argv.index('--host-ip') + 1]
os.makedirs(OUT, exist_ok=True)
LOG = open(os.path.join(OUT, 'requests.log'), 'a', buffering=1)


def sh(*a):
    subprocess.check_call(a, cwd=OUT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def make_certs():
    if os.path.exists(os.path.join(OUT, 'server.pem')):
        return
    sh('openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes',
       '-keyout', 'ca.key', '-out', 'ca.pem', '-days', '3650', '-subj', '/CN=SmolOS Test CA',
       '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign')
    def leaf(name, sans, days='825'):
        sh('openssl', 'req', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{name}.key', '-out', f'{name}.csr',
           '-subj', f'/CN={sans[0]}')
        ext = os.path.join(OUT, f'{name}.ext')
        with open(ext, 'w') as f:
            f.write('subjectAltName=' + ','.join('DNS:' + s for s in sans) + '\n')
            f.write('extendedKeyUsage=serverAuth\nkeyUsage=critical,digitalSignature,keyEncipherment\n')
        sh('openssl', 'x509', '-req', '-in', f'{name}.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-CAcreateserial',
           '-out', f'{name}.pem', '-days', days, '-extfile', ext)
    leaf('server', [HOST_IP, 'smoltest.example', '127.0.0.1'])
    leaf('wrongname', ['somewhere-else.example'])
    sh('openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes',
       '-keyout', 'self.key', '-out', 'self.pem', '-days', '365', '-subj', f'/CN={HOST_IP}',
       '-addext', f'subjectAltName=DNS:{HOST_IP},DNS:127.0.0.1')


def make_images():
    from PIL import Image, ImageDraw
    d = os.path.join(OUT, 'img')
    os.makedirs(d, exist_ok=True)
    im = Image.new('RGBA', (120, 80), (0, 0, 0, 0))
    dr = ImageDraw.Draw(im)
    dr.ellipse((10, 10, 110, 70), fill=(220, 40, 40, 255))
    dr.text((40, 32), 'PNG', fill=(255, 255, 255, 255))
    im.save(os.path.join(d, 'red.png'))
    im = Image.new('RGB', (160, 100), (30, 90, 200))
    dr = ImageDraw.Draw(im)
    for i in range(0, 160, 20):
        dr.line((i, 0, i, 100), fill=(250, 250, 250), width=3)
    dr.text((60, 45), 'JPEG', fill=(255, 255, 0))
    im.save(os.path.join(d, 'blue.jpg'), quality=85)
    im = Image.new('P', (64, 64), 0)
    im.putpalette([0, 150, 0, 255, 255, 255] + [0] * 762)
    dr = ImageDraw.Draw(im)
    dr.rectangle((16, 16, 48, 48), fill=1)
    im.save(os.path.join(d, 'green.gif'))
    Image.new('RGB', (40, 30), (200, 120, 20)).save(os.path.join(d, 'orange.bmp'))
    # a big one that must be scaled down to the window
    im = Image.new('RGB', (1600, 400), (240, 240, 240))
    dr = ImageDraw.Draw(im)
    for i in range(0, 1600, 100):
        dr.rectangle((i, 0, i + 50, 400), fill=(100, 100, 100))
    im.save(os.path.join(d, 'wide.png'))
    # "picture" that is not one
    with open(os.path.join(d, 'broken.png'), 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + os.urandom(200))


INDEX = """<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>SmolOS browser test</title>
<style>body { font-family: sans-serif } .hidden { display: none }</style>
<script>document.write("SCRIPT MUST NOT SHOW");</script></head>
<body bgcolor="#FFFFF0">
<h1>Browser test page</h1>
<p>Plain text with <b>bold</b>, <i>italic</i>, <u>underline</u>, <s>strike</s>, <code>code</code>,
entities &amp; &lt;tags&gt; &copy; &mdash; caf&eacute; &#8220;quotes&#8221; and UTF-8: café “smart” — done.</p>
<p style="color: #C00000">This paragraph is red (inline style).</p>
<p style="display:none">HIDDEN TEXT MUST NOT SHOW</p>
<p align="center">Centred paragraph.</p>
<h2 id="links">Links</h2>
<ul>
 <li><a href="page2.html">Second page</a></li>
 <li><a href="/redirect">A redirect (302 to page2.html#sec2)</a></li>
 <li><a href="page2.html#sec2">Page 2, section 2</a></li>
 <li><a href="#bottom">Jump to the bottom of this page</a></li>
 <li><a href="/cookie/set">Set a cookie</a> then <a href="/cookie/show">show cookies</a></li>
 <li><a href="/chunked">Chunked reply</a>, <a href="/gzip">gzip reply</a>, <a href="/latin1">Latin-1 page</a></li>
 <li><a href="/download.bin">Download a file (300 KB)</a></li>
 <li><a href="/plain.txt">A text file</a>, <a href="img/blue.jpg">a picture on its own</a></li>
 <li><a href="/refresh">Meta refresh (1 s) to page 2</a></li>
 <li><a href="/slow">A slow page (press Stop)</a></li>
 <li><a href="/big">A big page (1 MB)</a></li>
</ul>
<ol start="3"><li>three</li><li>four<ol type="a"><li>four-a</li><li>four-b</li></ol></li></ol>
<h2>Pictures</h2>
<p><img src="img/red.png" alt="red PNG"> <img src="img/blue.jpg" alt="blue JPEG" width="80" height="50">
<img src="img/green.gif" alt="green GIF"> <img src="img/orange.bmp"> <img src="img/broken.png" alt="broken picture">
<img src="img/missing.png" alt="missing picture"></p>
<p><img src="img/wide.png" alt="wide"></p>
<h2>A table</h2>
<table border="1" cellpadding="4" cellspacing="0" width="90%">
<tr bgcolor="#DDDDFF"><th>Name</th><th>Value</th><th>Notes</th></tr>
<tr><td>alpha</td><td align="right">1</td><td rowspan="2">spans two rows of the table</td></tr>
<tr><td>beta</td><td align="right">22</td></tr>
<tr><td colspan="2" bgcolor="#FFDDDD">colspan 2</td><td>last</td></tr>
</table>
<h2>Forms</h2>
<form action="/form" method="get">
<p>Search: <input name="q" value="smol os" size="20">
<select name="lang"><option value="en">English</option><option value="de" selected>Deutsch</option><option>Other</option></select>
<input type="checkbox" name="safe" checked> safe
<input type="radio" name="r" value="1" checked> one <input type="radio" name="r" value="2"> two
<input type="hidden" name="h" value="x&y">
<input type="submit" name="go" value="Search"></p>
</form>
<form action="/form" method="post">
<p>User: <input name="user" size="12"> Password: <input type="password" name="pw" size="12"></p>
<p><textarea name="msg" rows="3" cols="30">first line
second line</textarea></p>
<p><button type="submit" name="b" value="sent">Send it</button> <input type="reset"></p>
</form>
<pre>
pre-formatted    text
  keeps   spaces
</pre>
<blockquote>A block quote, indented on both sides.</blockquote>
<hr>
<p id="bottom">Bottom of the page. <a href="#links">Back to the links</a>.</p>
</body></html>
"""

PAGE2 = """<html><head><title>Second page</title></head><body>
<h1>Page two</h1><p>Came here by a link.</p>
""" + "".join(f"<p>Filler paragraph {i} so that section 2 is further down the page.</p>\n" for i in range(60)) + """
<h2 id="sec2">Section 2</h2><p>This is section 2.</p>
<p><a href="/">Back to the index</a></p></body></html>
"""


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, fmt, *a):
        pass

    def _log(self, body=b''):
        LOG.write(json.dumps({'t': time.time(), 'port': self.server.server_address[1], 'method': self.command,
                              'path': self.path, 'headers': dict(self.headers.items()),
                              'body': body.decode('latin-1')}) + '\n')

    def send(self, code, body, ctype='text/html; charset=utf-8', extra=None):
        if isinstance(body, str):
            body = body.encode('utf-8')
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(body)))
        for k, v in (extra or []):
            self.send_header(k, v)
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        self._log()
        u = urllib.parse.urlsplit(self.path)
        p = u.path
        if p in ('/', '/index.html'):
            return self.send(200, INDEX)
        if p == '/page2.html':
            return self.send(200, PAGE2)
        if p == '/redirect':
            return self.send(302, 'moved', extra=[('Location', '/page2.html#sec2')])
        if p == '/cookie/set':
            return self.send(200, '<html><body><p>Cookie set.</p><p><a href="/cookie/show">show</a></p></body></html>',
                             extra=[('Set-Cookie', 'session=abc123; Path=/; HttpOnly'),
                                    ('Set-Cookie', 'other=zz; Domain=elsewhere.example; Path=/')])
        if p == '/cookie/show':
            c = self.headers.get('Cookie', '(none)')
            return self.send(200, f'<html><head><title>Cookies</title></head><body><p>Cookies received: <b>{c}</b></p></body></html>')
        if p == '/form':
            q = urllib.parse.parse_qs(u.query, keep_blank_values=True)
            items = ''.join(f'<li>{k} = [{", ".join(v)}]</li>' for k, v in sorted(q.items()))
            return self.send(200, f'<html><head><title>Form GET</title></head><body><h2>GET form</h2><p>query: <tt>{u.query}</tt></p><ul>{items}</ul></body></html>')
        if p == '/chunked':
            self.send_response(200)
            self.send_header('Content-Type', 'text/html')
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            for part in [b'<html><head><title>Chunked</title></head><body><p>chunk one, ', b'chunk two, ',
                         b'x' * 5000, b' chunk four</p></body></html>']:
                self.wfile.write(b'%x;ext=1\r\n' % len(part) + part + b'\r\n')
            self.wfile.write(b'0\r\nX-Trailer: y\r\n\r\n')
            return
        if p == '/gzip':
            body = gzip.compress(b'<html><head><title>Gzip</title></head><body><p>This reply was gzip-compressed. ' + b'z' * 3000 + b'</p></body></html>')
            return self.send(200, body, extra=[('Content-Encoding', 'gzip')])
        if p == '/latin1':
            return self.send(200, '<html><head><title>Latin-1</title></head><body><p>Gr\xfc\xdfe aus K\xf6ln, \xa92026</p></body></html>'.encode('latin-1'),
                             ctype='text/html; charset=iso-8859-1')
        if p == '/download.bin':
            data = hashlib.sha256(b'smolos').digest() * (300 * 1024 // 32)
            return self.send(200, data, ctype='application/octet-stream',
                             extra=[('Content-Disposition', 'attachment; filename="test-download.bin"')])
        if p == '/plain.txt':
            return self.send(200, 'Just text.\n  indented <b>not bold</b>\n\ttab\n', ctype='text/plain')
        if p == '/refresh':
            return self.send(200, '<html><head><meta http-equiv="refresh" content="1; url=/page2.html"><title>Refreshing</title></head><body><p>Going to page 2 in 1 second...</p></body></html>')
        if p == '/slow':
            self.send_response(200)
            self.send_header('Content-Type', 'text/html')
            self.send_header('Content-Length', '100000')
            self.end_headers()
            self.wfile.write(b'<html><body><p>slow...')
            self.wfile.flush()
            time.sleep(40)
            return
        if p == '/big':
            body = '<html><head><title>Big</title></head><body>' + ''.join(
                f'<p>Paragraph {i}: ' + 'lorem ipsum dolor sit amet ' * 8 + '</p>\n' for i in range(4500)) + '<p id="end">END</p></body></html>'
            return self.send(200, body)
        if p.startswith('/real/'):
            # saved copies of real pages (tests put them into OUTDIR)
            f = os.path.join(OUT, os.path.basename(p))
            if not os.path.exists(f):
                return self.send(404, 'not saved', ctype='text/plain')
            return self.send(200, open(f, 'rb').read())
        if p.startswith('/img/'):
            f = os.path.join(OUT, 'img', os.path.basename(p))
            if not os.path.exists(f):
                return self.send(404, 'no such picture', ctype='text/plain')
            ext = f.rsplit('.', 1)[-1]
            ct = {'png': 'image/png', 'jpg': 'image/jpeg', 'gif': 'image/gif', 'bmp': 'image/bmp'}[ext]
            return self.send(200, open(f, 'rb').read(), ctype=ct)
        return self.send(404, '<html><head><title>404</title></head><body><h1>Not found</h1></body></html>')

    def do_POST(self):
        n = int(self.headers.get('Content-Length', '0'))
        body = self.rfile.read(n)
        self._log(body)
        if self.path == '/form':
            ct = self.headers.get('Content-Type', '')
            q = urllib.parse.parse_qs(body.decode('latin-1'), keep_blank_values=True)
            items = ''.join(f'<li>{k} = [{", ".join(v)}]</li>' for k, v in sorted(q.items()))
            return self.send(200, f'<html><head><title>Form POST</title></head><body><h2>POST form</h2><p>type: {ct}</p><ul>{items}</ul></body></html>')
        return self.send(404, 'no')


class TS(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def serve(port, cert=None, key=None, tls13_only=False):
    s = TS(('0.0.0.0', port), H)
    if cert:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(os.path.join(OUT, cert), os.path.join(OUT, key))
        if tls13_only:
            ctx.minimum_version = ssl.TLSVersion.TLSv1_3
        else:
            ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        s.socket = ctx.wrap_socket(s.socket, server_side=True)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s


if __name__ == '__main__':
    make_certs()
    make_images()
    serve(18090)
    serve(18443, 'server.pem', 'server.key')
    serve(18444, 'self.pem', 'self.key')
    serve(18445, 'wrongname.pem', 'wrongname.key')
    serve(18446, 'server.pem', 'server.key', tls13_only=True)
    print('test site up', flush=True)
    while True:
        time.sleep(3600)
