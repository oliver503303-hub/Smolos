#!/usr/bin/env python3
"""Drive the web admin (built for the host by tools/test_webadmin.sh).

    python3 tools/test_webadmin.py build/hostwa/host_webadmind [fuzz rounds]

Starts it on 127.0.0.1:15000 (HTTP) / 15001 (HTTPS) with a fresh folder
for C:\\ and no accounts, then checks: the embedded UI, the setup wizard's
API (and that it can run only once), host-name and Origin checks, sign-in
with a pause after failed attempts, sessions (cookie flags, CSRF, tied to
the address, sign-out), the HTTPS redirect, every API, File Station
(uploads of several MB, downloads, copy, move, rename, delete, the
kernel's rules through the host's access checks), protocol edge cases
(pipelining, keep-alive, bad heads, lengths, sizes), and a fuzzer. Fails
on any failed check or any AddressSanitizer / UBSan report.
"""
import gzip, hashlib, http.client, json, os, random, re, shutil, signal, socket, ssl, subprocess, sys, tempfile, time, urllib.parse

EXE = os.path.abspath(sys.argv[1])
ROUNDS = int(sys.argv[2]) if len(sys.argv) > 2 else 3000
HTTP, HTTPS = 15000, 15001
passed = failed = 0
SID_NAME = 'smolos_sid'                 # the sign-in cookie's name (run() reads it; new at each start)


def ok(what, cond, extra=''):
    global passed, failed
    if cond:
        passed += 1
        print('  ok   ' + what)
    else:
        failed += 1
        print('  FAIL ' + what + ('  (' + str(extra)[:300] + ')' if extra != '' else ''))


CTX = ssl.create_default_context()
CTX.check_hostname = False
CTX.verify_mode = ssl.CERT_NONE


class Resp:
    def __init__(self, r, body):
        self.status = r.status
        self.headers = {k.lower(): v for k, v in r.getheaders()}
        self.raw = body
        if self.headers.get('content-encoding') == 'gzip':
            body = gzip.decompress(body)
        self.body = body
        try:
            self.json = json.loads(body.decode()) if body[:1] in (b'{', b'[') else None
        except Exception:
            self.json = None


def req(method, path, body=None, headers=None, tls=True, host='127.0.0.1', source=None, conn=None):
    hd = {'Host': host}
    hd.update(headers or {})
    c = conn
    if c is None:
        if tls:
            c = http.client.HTTPSConnection('127.0.0.1', HTTPS, context=CTX, timeout=20, source_address=(source, 0) if source else None)
        else:
            c = http.client.HTTPConnection('127.0.0.1', HTTP, timeout=20, source_address=(source, 0) if source else None)
    if isinstance(body, dict):
        body = urllib.parse.urlencode(body)
        hd.setdefault('Content-Type', 'application/x-www-form-urlencoded')
    c.request(method, path, body=body, headers=hd)
    r = c.getresponse()
    data = r.read()
    res = Resp(r, data)
    if conn is None:
        c.close()
    return res


def raw(data, port=HTTP, read=True, timeout=5):
    """Send raw bytes over plain HTTP; the answer (all of it until close or timeout)."""
    s = socket.create_connection(('127.0.0.1', port), timeout=timeout)
    s.sendall(data)
    out = b''
    if read:
        try:
            while True:
                k = s.recv(65536)
                if not k:
                    break
                out += k
        except (socket.timeout, ConnectionResetError):
            pass
    s.close()
    return out


def rd(root, rel):
    try:
        return open(os.path.join(root, rel), 'rb').read()
    except OSError:
        return None


def main():
    root = tempfile.mkdtemp(prefix='wa-root-')
    for d in ('system', 'system/webadmin', 'system/ssh', 'system/smb', 'www', 'Users', 'Users/Public', 'Docs'):
        os.makedirs(os.path.join(root, d), exist_ok=True)
    open(os.path.join(root, 'system/webadmin/webadmin.cfg'), 'w').write('http_port=%d\nhttps_port=%d\nattempts=3\npause=1\n' % (HTTP, HTTPS))
    open(os.path.join(root, 'system/users.cfg'), 'w').write('secret account list\n')
    open(os.path.join(root, 'www/index.html'), 'w').write('<p>site</p>\n')
    open(os.path.join(root, 'www/site.cfg'), 'w').write('name=Test site\nport=80\nhttps_port=443\nhome=index.html\n')
    env = dict(os.environ, SMOL_ROOT=root, SMOL_NOACCOUNTS='1',
               ASAN_OPTIONS='detect_leaks=0:abort_on_error=1', UBSAN_OPTIONS='print_stacktrace=1:halt_on_error=1')
    log = open(os.path.join(root, 'daemon.log'), 'w')
    p = subprocess.Popen([EXE], env=env, stdout=log, stderr=subprocess.STDOUT, cwd=root)
    try:
        for _ in range(100):
            try:
                socket.create_connection(('127.0.0.1', HTTPS), timeout=1).close()
                break
            except OSError:
                time.sleep(0.1)
        run(root)
        fuzz(root)
        ok('the daemon is still running at the end', p.poll() is None)
    finally:
        if p.poll() is None:
            p.send_signal(signal.SIGTERM)
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()
        log.close()
        text = open(os.path.join(root, 'daemon.log'), errors='replace').read()
        bad = [l for l in text.splitlines() if 'ERROR: AddressSanitizer' in l or 'runtime error' in l]
        ok('no AddressSanitizer / UBSan report', not bad, '\n'.join(bad[:5]))
        if bad or failed:
            print('--- daemon log (tail) ---')
            print('\n'.join(text.splitlines()[-40:]))
        shutil.rmtree(root, ignore_errors=True)
    print('test_webadmin: %d passed, %d failed' % (passed, failed))
    sys.exit(1 if failed else 0)


def run(root):
    print('== the embedded UI')
    r = req('GET', '/', tls=False, headers={'Accept-Encoding': 'gzip'})
    ok('GET / is the page (gzip)', r.status == 200 and r.headers.get('content-encoding') == 'gzip' and b'<title>SmolOS Server</title>' in r.body, r.status)
    ok('security headers', 'default-src' in r.headers.get('content-security-policy', '') and r.headers.get('x-frame-options') == 'DENY'
       and r.headers.get('x-content-type-options') == 'nosniff')
    for f, t in (('/style.css', 'text/css'), ('/app.js', 'text/javascript'), ('/apps.js', 'text/javascript'), ('/icons.js', 'text/javascript'), ('/favicon.svg', 'image/svg+xml')):
        r = req('GET', f, tls=False)
        ok('GET %s (%s)' % (f, t), r.status == 200 and r.headers.get('content-type', '').startswith(t) and len(r.body) > 100, r.status)
    etag = r.headers.get('etag')
    r = req('GET', '/favicon.svg', tls=False, headers={'If-None-Match': etag})
    ok('ETag gives 304', r.status == 304 and not r.raw)
    r = req('HEAD', '/app.js', tls=False)
    ok('HEAD has no body', r.status == 200 and not r.raw)
    ok('unknown page 404', req('GET', '/nope', tls=False).status == 404)
    ok('/app/... is the page too (deep links)', b'SmolOS' in req('GET', '/app/files', tls=False).body)
    st = json.loads(req('GET', '/webapi/state', tls=False).body or b'{}')
    ok('state: C: is on a disk (ramdisk 0; tools/test_vm.py checks 1 on a q35 machine)', st.get('ramdisk') == 0, st)

    print('== host names (DNS rebinding) and methods')
    ok('Host: evil.example is refused (421)', req('GET', '/webapi/state', tls=False, host='evil.example').status == 421)
    ok('Host: 999.1.1.1 is refused', req('GET', '/webapi/state', tls=False, host='999.1.1.1').status == 421)
    ok('Host: hosttest.local answers', req('GET', '/webapi/state', tls=False, host='hosttest.local:15000').status == 200)
    ok('Host: HOSTTEST answers', req('GET', '/webapi/state', tls=False, host='HOSTTEST').status == 200)
    ok('Host: localhost answers', req('GET', '/webapi/state', tls=False, host='localhost:15000').status == 200)
    ok('DELETE is refused', req('DELETE', '/webapi/state', tls=False).status == 405)

    print('== a new server: setup')
    st = req('GET', '/webapi/state', tls=False).json
    ok('state: not set up', st and st['setup'] == 0 and st['name'] == 'HOSTTEST', st)
    ok('API needs a session before setup', req('GET', '/webapi/info', tls=False).status == 401)
    ok('login before setup is refused', req('POST', '/webapi/login', {'user': 'x', 'password': 'y'}, tls=False).status == 409)
    ok('setup from another site is refused', req('POST', '/webapi/setup', {'name': 'srv', 'user': 'admin', 'password': 'correcthorse'}, tls=False,
                                                headers={'Origin': 'http://evil.example'}).status == 403)
    ok('setup: bad server name', req('POST', '/webapi/setup', {'name': 'bad name!', 'user': 'admin', 'password': 'correcthorse'}, tls=False).status == 400)
    ok('setup: short password', req('POST', '/webapi/setup', {'name': 'srv', 'user': 'admin', 'password': 'short'}, tls=False).status == 400)
    ok('setup: passwords differ', req('POST', '/webapi/setup', {'name': 'srv', 'user': 'admin', 'password': 'correcthorse', 'confirm': 'other'}, tls=False).status == 400)
    ok('setup: bad user name', req('POST', '/webapi/setup', {'name': 'srv', 'user': 'bad/name', 'password': 'correcthorse'}, tls=False).status == 400)
    r = req('POST', '/webapi/setup', {'name': 'MyServer', 'user': 'admin', 'password': 'correcthorse', 'confirm': 'correcthorse', 'ssh': '1'},
            tls=False, host='127.0.0.1:15000', headers={'Origin': 'http://127.0.0.1:15000'})
    ok('setup works', r.status == 200 and r.json and r.json.get('ok') and r.json.get('name') == 'MyServer', (r.status, r.body))
    ok('setup cannot run twice', req('POST', '/webapi/setup', {'name': 'x', 'user': 'evil', 'password': 'correcthorse'}, tls=True).status == 409)
    ok('state: set up', req('GET', '/webapi/state').json['setup'] == 1)
    ok('the new name answers (myserver.local)', req('GET', '/webapi/state', host='myserver.local').status == 200)

    print('== plain HTTP after setup')
    r = req('GET', '/', tls=False)
    ok('HTTP / redirects to HTTPS', r.status == 302 and r.headers.get('location') == 'https://127.0.0.1:%d/' % HTTPS, (r.status, r.headers.get('location')))
    ok('HTTP API is refused', req('POST', '/webapi/login', {'user': 'admin', 'password': 'correcthorse'}, tls=False).status == 403)

    print('== sign-in')
    ok('wrong password', req('POST', '/webapi/login', {'user': 'admin', 'password': 'wrong'}).status == 401)
    for i in range(3):
        r = req('POST', '/webapi/login', {'user': 'admin', 'password': 'wrong%d' % i}, source='127.0.0.2')
    r = req('POST', '/webapi/login', {'user': 'admin', 'password': 'correcthorse'}, source='127.0.0.2')
    ok('3 failures pause that address (429, even with the right password)', r.status == 429 and 'minute' in (r.json or {}).get('error', ''), (r.status, r.body))
    r = req('POST', '/webapi/login', {'user': 'admin', 'password': 'correcthorse'}, headers={'Origin': 'https://evil.example'})
    ok('sign-in from another site is refused', r.status == 403)
    r = req('POST', '/webapi/login', {'user': 'admin', 'password': 'correcthorse'}, host='127.0.0.1:15001', headers={'Origin': 'https://127.0.0.1:15001'})
    ok('sign-in works', r.status == 200 and r.json and r.json.get('csrf'), (r.status, r.body))
    cookie = r.headers.get('set-cookie', '')
    ok('cookie is HttpOnly, Secure, SameSite=Strict', 'HttpOnly' in cookie and 'Secure' in cookie and 'SameSite=Strict' in cookie, cookie)
    sid = cookie.split(';')[0]
    global SID_NAME
    SID_NAME, _, token = sid.partition('=')
    ok('the cookie has a name of its own (smolos_sid_ + 8 hex, new at each start)',
       re.fullmatch(r'smolos_sid_[0-9a-f]{8}', SID_NAME) is not None and re.fullmatch(r'[0-9a-f]{64}', token) is not None, sid)
    csrf = r.json['csrf']
    A = {'Cookie': sid, 'X-CSRF-Token': csrf}
    G = {'Cookie': sid}

    def api(path, fields=None, headers=None, tls=True, host='127.0.0.1'):
        hd = dict(A)
        hd.update(headers or {})
        return req('POST' if fields is not None else 'GET', '/webapi/' + path, fields, headers=hd, tls=tls, host=host)

    print('== cookies and Origin (v5.5 security check)')
    ok('a cookie planted ahead of ours (same name, a longer Path) does not hide ours',
       req('GET', '/webapi/info', headers={'Cookie': '%s=%s; %s' % (SID_NAME, 'b' * 64, sid)}).status == 200)
    ok('a long Cookie line (other sites\' cookies first) still finds ours',
       req('GET', '/webapi/info', headers={'Cookie': '; '.join('c%d=%s' % (i, 'x' * 40) for i in range(40)) + '; ' + sid}).status == 200)
    ok('the old fixed name (smolos_sid) is not a sign-in', req('GET', '/webapi/info', headers={'Cookie': 'smolos_sid=' + token}).status == 401)
    ok('Origin on this host but another port is refused',
       api('shell', {'line': 'whoami'}, host='127.0.0.1:15001', headers={'Origin': 'https://127.0.0.1:8443'}).status == 403)
    ok('Origin with the port the browser asked for works',
       api('shell', {'line': 'whoami'}, host='127.0.0.1:15001', headers={'Origin': 'https://127.0.0.1:15001'}).status == 200)
    ok('Origin and Host without ports (both 443) work', api('shell', {'line': 'whoami'}, headers={'Origin': 'https://127.0.0.1'}).status == 200)
    ok('Origin :443 and Host without a port work', api('shell', {'line': 'whoami'}, headers={'Origin': 'https://127.0.0.1:443'}).status == 200)
    ok('a bad Origin port is refused', api('shell', {'line': 'whoami'}, host='127.0.0.1:15001', headers={'Origin': 'https://127.0.0.1:99999'}).status == 403)
    ok('Origin with rubbish after the port is refused', api('shell', {'line': 'whoami'}, host='127.0.0.1:15001', headers={'Origin': 'https://127.0.0.1:15001x'}).status == 403)
    r = req('POST', '/webapi/login', {'user': 'zz\n[auth] FORGED-7731 accepted', 'password': 'wrong'}, host='127.0.0.1:15001', source='127.0.0.6')
    ok('a sign-in name with a line break is refused', r.status == 401, r.status)
    time.sleep(1.5)
    r = api('log?limit=400&q=FORGED')
    ents = (r.json or {}).get('entries', [])
    ok('it stays on one line of the log (no forged entry)', r.status == 200 and ents and all('FORGED' not in e[3] or e[2] == 'webadmind' for e in ents)
       and not any(e[3].startswith('FORGED') or e[3].startswith('[auth]') for e in ents), ents[:4])

    st = req('GET', '/webapi/state', headers=G).json
    ok('state knows the user', st.get('user') == 'admin' and st.get('csrf') == csrf, st)
    ok('the session is tied to the address', req('GET', '/webapi/info', headers=G, source='127.0.0.3').status == 401)
    # (the session ended on that mismatch? no: only the other address was refused)
    r = api('info')
    ok('info', r.status == 200 and r.json['name'] == 'MyServer' and 'net' in r.json and 'services' in r.json, (r.status, r.body[:200]))
    ok('POST without CSRF token is refused', req('POST', '/webapi/shell', {'line': 'whoami'}, headers=G).status == 403)
    ok('POST with a wrong CSRF token is refused', req('POST', '/webapi/shell', {'line': 'whoami'}, headers={'Cookie': sid, 'X-CSRF-Token': 'x' * 64}).status == 403)
    ok('POST from another origin is refused', api('shell', {'line': 'whoami'}, headers={'Origin': 'https://evil.example'}).status == 403)
    r = api('shell', {'line': 'whoami', 'cwd': '/'})
    ok('Terminal runs as the signed-in account', r.status == 200 and r.json['out'].strip() == 'admin', r.body)
    r = api('shell', {'line': 'cd Docs', 'cwd': '/'})
    ok('Terminal keeps the folder', r.json.get('cwd') == '/Docs', r.body)
    time.sleep(2.5)
    r = api('stats?since=0')
    ok('stats has samples', r.status == 200 and len(r.json['samples']) >= 1 and len(r.json['samples'][0]) == 11, r.body[:200])
    # v5.6 Phase 5: the 11th element is each core's use (the host stand-in has 2 cores)
    cores = r.json['samples'][-1][10] if r.status == 200 and r.json['samples'] else None
    ok('stats: each core\'s use (0-100) in every sample', isinstance(cores, list) and len(cores) == 2 and all(0 <= v <= 100 for v in cores), cores)
    r = api('log?limit=50')
    ok('log has entries (sign-in logged)', r.status == 200 and any('signed in' in e[3] for e in r.json['entries']), r.body[:300])
    r = api('log?src=webadmind&q=signed')
    ok('log filter', r.status == 200 and all('signed' in e[3] or 'signed' in e[2] for e in r.json['entries']))
    r = api('settings')
    ok('settings', r.status == 200 and r.json['portal']['https_port'] == HTTPS and 'web' in r.json and r.json['web'].get('name') == 'Test site', r.body[:300])

    print('== accounts')
    r = api('users')
    ok('users list', r.status == 200 and [u['name'] for u in r.json['users']] == ['admin'] and r.json['users'][0]['me'] == 1, r.body)
    ok('add: short password refused', api('users', {'op': 'add', 'name': 'bob', 'password': 'short'}).status == 400)
    ok('add bob (Standard)', api('users', {'op': 'add', 'name': 'bob', 'password': 'bobpassword', 'admin': '0'}).status == 200)
    ok('add bob again: exists', api('users', {'op': 'add', 'name': 'bob', 'password': 'bobpassword'}).status == 400)
    r = req('POST', '/webapi/login', {'user': 'bob', 'password': 'bobpassword'})
    ok('a Standard user cannot sign in', r.status == 403 and 'Administrators' in r.json.get('error', ''), r.body)
    ok('removing yourself is refused', api('users', {'op': 'remove', 'name': 'admin'}).status == 400)
    ok('making the last Administrator Standard is refused', api('users', {'op': 'type', 'name': 'admin', 'admin': '0'}).status == 400)
    ok('own password: wrong old one refused', api('users', {'op': 'password', 'name': 'admin', 'old': 'nope', 'password': 'newpassword1'}).status == 400)
    ok('sharing password for bob', api('users', {'op': 'sharepw', 'name': 'bob', 'password': 'sharebob1'}).status == 200)
    ok('remove bob', api('users', {'op': 'remove', 'name': 'bob'}).status == 200)

    print('== File Station')
    ok('list /', api('files?path=%2F').status == 200)
    r = api('files?path=%2Fnope')
    ok('list a missing folder: 404', r.status == 404)
    ok('mkdir', api('files', {'op': 'mkdir', 'path': '/Users/Public', 'name': 'up'}).status == 200)
    ok('mkdir again: exists (409)', api('files', {'op': 'mkdir', 'path': '/Users/Public', 'name': 'up'}).status == 409)
    ok('mkdir with a bad name', api('files', {'op': 'mkdir', 'path': '/Users/Public', 'name': 'a/b'}).status == 400)
    big = os.urandom(3 * 1024 * 1024 + 123)
    r = req('POST', '/webapi/upload?dir=%2FUsers%2FPublic%2Fup&name=big.bin', big, headers=dict(A, **{'Content-Type': 'application/octet-stream'}))
    ok('upload 3 MB', r.status == 200 and r.json.get('size') == len(big), (r.status, r.body))
    ok('uploaded file on disk matches', rd(root, 'Users/Public/up/big.bin') == big)
    ok('no temporary file left', not os.path.exists(os.path.join(root, 'Users/Public/up/.big.bin.upload')))
    r = req('POST', '/webapi/upload?dir=%2FUsers%2FPublic%2Fup&name=big.bin', b'x', headers=dict(A))
    ok('upload onto an existing file: 409 unless overwrite', r.status == 409)
    r = req('POST', '/webapi/upload?dir=%2FUsers%2FPublic%2Fup&name=big.bin&overwrite=1', b'small', headers=dict(A))
    ok('overwrite', r.status == 200 and rd(root, 'Users/Public/up/big.bin') == b'small')
    r = req('POST', '/webapi/upload?dir=%2FUsers%2FPublic%2Fup&name=big.bin&overwrite=1', b'x' * 1000, headers={'Cookie': sid})
    ok('upload without CSRF token refused', r.status == 403)
    r = req('POST', '/webapi/upload?dir=%2Fsystem&name=users.cfg&overwrite=1', b'owned', headers=dict(A))
    ok('uploading over the account list is refused (kernel rules)', r.status in (403, 409) and b'secret' in (rd(root, 'system/users.cfg') or b''), (r.status, r.body))
    r = req('POST', '/webapi/upload?dir=%2FUsers%2FPublic%2Fup&name=..&overwrite=1', b'x', headers=dict(A))
    ok('upload named ".." refused', r.status == 400)
    open(os.path.join(root, 'Users/Public/up/big.bin'), 'wb').write(big)
    r = req('GET', '/webapi/download?path=%2FUsers%2FPublic%2Fup%2Fbig.bin', headers=G)
    ok('download 3 MB', r.status == 200 and r.body == big and 'attachment' in r.headers.get('content-disposition', ''), r.status)
    ok('download the account list is refused', req('GET', '/webapi/download?path=%2Fsystem%2Fusers.cfg', headers=G).status == 403)
    ok('download a folder is refused', req('GET', '/webapi/download?path=%2FUsers', headers=G).status == 404)
    ok('rename', api('files', {'op': 'rename', 'path': '/Users/Public/up/big.bin', 'name': 'renamed.bin'}).status == 200 and
       os.path.exists(os.path.join(root, 'Users/Public/up/renamed.bin')))
    ok('copy a folder', api('files', {'op': 'copy', 'paths': '/Users/Public/up', 'to': '/Docs'}).status == 200 and
       rd(root, 'Docs/up/renamed.bin') == big)
    ok('copy a folder into itself is refused', api('files', {'op': 'copy', 'paths': '/Docs/up', 'to': '/Docs/up'}).status == 409)
    ok('move', api('files', {'op': 'move', 'paths': '/Docs/up/renamed.bin', 'to': '/Docs'}).status == 200 and
       os.path.exists(os.path.join(root, 'Docs/renamed.bin')))
    ok('delete (folder with contents)', api('files', {'op': 'delete', 'paths': '/Docs/up\n/Docs/renamed.bin'}).status == 200 and
       not os.path.exists(os.path.join(root, 'Docs/up')) and not os.path.exists(os.path.join(root, 'Docs/renamed.bin')))
    ok('delete / is refused', api('files', {'op': 'delete', 'paths': '/'}).status == 409 and os.path.exists(os.path.join(root, 'Users')))
    r = api('files', {'op': 'delete', 'paths': '/system/users.cfg'})
    ok('delete the account list is refused', r.status == 409 and os.path.exists(os.path.join(root, 'system/users.cfg')), r.body)
    # an upload that breaks off in the middle leaves nothing behind
    s = ssl.create_default_context()
    s.check_hostname = False
    s.verify_mode = ssl.CERT_NONE
    t = s.wrap_socket(socket.create_connection(('127.0.0.1', HTTPS)))
    t.sendall(('POST /webapi/upload?dir=%%2FUsers%%2FPublic&name=cut.bin HTTP/1.1\r\nHost: 127.0.0.1\r\nCookie: %s\r\nX-CSRF-Token: %s\r\n'
               'Content-Length: 1000000\r\n\r\n' % (sid, csrf)).encode() + b'y' * 50000)
    time.sleep(0.5)
    t.close()
    time.sleep(1.0)
    ok('a broken upload leaves no file', not os.path.exists(os.path.join(root, 'Users/Public/.cut.bin.upload')) and not os.path.exists(os.path.join(root, 'Users/Public/cut.bin')))

    print('== update file (Update & Restore)')
    top = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ver = [l.split('"')[1] for l in open(os.path.join(top, 'include', 'smolos', 'version.h')) if l.startswith('#define SMOLOS_VERSION_STR')][0]
    sup_path = os.path.join(top, 'build-server', 'smolos-%s-server.sup' % ver)
    sup = open(sup_path, 'rb').read() if os.path.exists(sup_path) else None
    ok('the Server update file was built (make BUILD=build-server SERVER=1)', sup is not None, sup_path)
    O = dict(A, **{'Content-Type': 'application/octet-stream'})
    if sup:
        r = req('POST', '/webapi/update', sup, headers=O)
        ok('upload the update file: checked and described', r.status == 200 and r.json.get('ok') and r.json.get('version') == ver
           and r.json.get('edition') == 'server' and r.json.get('size') == len(sup) and r.json.get('kernel', 0) > 100000, (r.status, r.body[:300]))
        ok('it waits in C:\\system\\update.sup', rd(root, 'system/update.sup') == sup)
        ok('discard removes it', api('update/discard', {}).status == 200 and not os.path.exists(os.path.join(root, 'system/update.sup')))
        bad = bytearray(sup)
        bad[len(bad) // 2] ^= 0x40
        r = req('POST', '/webapi/update', bytes(bad), headers=O)
        ok('a damaged update file is refused (422) and removed', r.status == 422 and 'damaged' in r.json.get('error', '')
           and not os.path.exists(os.path.join(root, 'system/update.sup')), (r.status, r.body[:300]))
        r = req('POST', '/webapi/update', sup[:-1000], headers=O)
        ok('a cut update file is refused', r.status == 422 and not os.path.exists(os.path.join(root, 'system/update.sup')), (r.status, r.body[:200]))
        wrong = bytearray(sup)
        wrong[16:32] = b'xp'.ljust(16, b'\0')
        import hashlib
        wrong[224:256] = hashlib.sha256(bytes(wrong[:224])).digest()
        r = req('POST', '/webapi/update', bytes(wrong), headers=O)
        ok('an update file for another edition is refused', r.status == 422 and 'another edition' in r.json.get('error', ''), (r.status, r.body[:200]))
        r = req('POST', '/webapi/update', b'x' * 100, headers=O)
        ok('a tiny file is refused (400)', r.status == 400)
        r = req('POST', '/webapi/update', sup, headers={'Cookie': sid, 'Content-Type': 'application/octet-stream'})
        ok('upload without CSRF token refused', r.status == 403 and not os.path.exists(os.path.join(root, 'system/update.sup')))
        r = req('POST', '/webapi/update', sup, headers={'Content-Type': 'application/octet-stream'})
        ok('upload without signing in refused', r.status == 401)
        # too large: refused from the head, without reading 3 MB
        t0 = time.time()
        sc = ssl.create_default_context()
        sc.check_hostname = False
        sc.verify_mode = ssl.CERT_NONE
        t = sc.wrap_socket(socket.create_connection(('127.0.0.1', HTTPS), timeout=5))
        t.sendall(('POST /webapi/update HTTP/1.1\r\nHost: 127.0.0.1\r\nCookie: %s\r\nX-CSRF-Token: %s\r\nContent-Length: 9000000\r\n\r\n' % (sid, csrf)).encode())
        got = b''
        try:
            while b'\r\n\r\n' not in got:
                k = t.recv(4096)
                if not k:
                    break
                got += k
        except (socket.timeout, ConnectionResetError, ssl.SSLError):
            pass
        t.close()
        ok('a too large update file is refused from its head (413)', b' 413 ' in got[:20] and time.time() - t0 < 5, got[:120])
        ok('apply without a file: an error', api('update/apply', {}).status == 422)
        r = req('POST', '/webapi/update', sup, headers=O)
        ok('upload again', r.status == 200 and r.json.get('ok'))
        r = api('update/apply', {})
        ok('apply: installed (the host stand-in removes the file)', r.status == 200 and r.json.get('ok') and r.json.get('version') == ver
           and not os.path.exists(os.path.join(root, 'system/update.sup')), (r.status, r.body[:200]))

    print('== services switches (Package Center, Security, Terminal & SSH, Hardware & Power)')
    sv = api('settings').json.get('services', {})
    ok('the settings carry serial and qga (on by default)', sv.get('serial') == '1' and sv.get('qga') == '1', sv)
    r = api('settings', {'section': 'services', 'serial': '0', 'qga': '0'})
    sv = api('settings').json.get('services', {})
    ok('the serial console and the guest agent switched off', r.status == 200 and sv.get('serial') == '0' and sv.get('qga') == '0', (r.status, sv))
    r = api('settings', {'section': 'services', 'serial': '1', 'qga': '1', 'icmp': '1'})
    sv = api('settings').json.get('services', {})
    ok('... and on again', r.status == 200 and sv.get('serial') == '1' and sv.get('qga') == '1', (r.status, sv))

    print('== Storage Manager (disk)')
    r = api('settings')
    d = r.json.get('disk', {}) if r.status == 200 else {}
    ok('the settings carry the disk and C:', d.get('model') == 'QEMU HARDDISK' and d.get('grow_possible') == '1' and d.get('grow_pending') == '0', d)
    r = api('settings', {'section': 'disk', 'op': 'grow'})
    ok('expand C: at the next restart', r.status == 200 and 'next restart' in r.json.get('message', ''), (r.status, r.body[:200]))
    ok('... then it is pending', api('settings').json.get('disk', {}).get('grow_pending') == '1')
    r = api('settings', {'section': 'disk', 'op': 'cancel'})
    ok('cancel expanding C:', r.status == 200 and api('settings').json.get('disk', {}).get('grow_pending') == '0', (r.status, r.body[:200]))
    ok('a bad disk op is refused', api('settings', {'section': 'disk', 'op': 'format'}).status == 400)
    r = req('POST', '/webapi/settings', b'section=disk&op=grow', headers={'Cookie': sid, 'Content-Type': 'application/x-www-form-urlencoded'})
    ok('expand C: without the CSRF token is refused', r.status == 403)

    print('== settings')
    r = api('settings', {'section': 'portal', 'http_port': HTTP, 'https_port': HTTPS, 'redirect': 1, 'timeout': 20, 'attempts': 3, 'pause': 1, 'hosts': 'nas.example.org'})
    ok('login portal saved', r.status == 200 and b'timeout=20' in (rd(root, 'system/webadmin/webadmin.cfg') or b''), r.body)
    ok('an extra host name answers', req('GET', '/webapi/state', host='nas.example.org').status == 200)
    ok('portal: same ports refused', api('settings', {'section': 'portal', 'http_port': 1, 'https_port': 1}).status == 400)
    r = api('settings', {'section': 'ssh', 'port': 2222, 'password_login': 0, 'max_sessions': 3})
    ok('SSH settings written', r.status == 200 and b'port=2222' in (rd(root, 'system/ssh/sshd.cfg') or b''), r.body)
    ok('SSH port = web admin port refused', api('settings', {'section': 'ssh', 'port': HTTPS}).status == 400)
    r = api('settings', {'section': 'smb', 'share': 'Data', 'read_only': 1, 'signing': 'required'})
    ok('SMB settings written', r.status == 200 and b'share=Data' in (rd(root, 'system/smb/smb.cfg') or b''))
    ok('SMB share name with $ refused', api('settings', {'section': 'smb', 'share': 'IPC$'}).status == 400)
    r = api('settings', {'section': 'web', 'name': 'New site', 'port': 8080, 'https_port': 8443, 'home': 'index.html', 'not_found': '404.html', 'listing': 1, 'log': 1})
    txt = (rd(root, 'www/site.cfg') or b'').decode()
    ok('web settings written', r.status == 200 and 'name=New site' in txt and 'port=8080' in txt and 'listing=1' in txt, r.body)
    ok('web: page name with a slash refused', api('settings', {'section': 'web', 'home': '../x'}).status == 400)
    ok('unknown section', api('settings', {'section': 'nope'}).status == 400)
    r = req('GET', '/webapi/export', headers=G)
    ok('export', r.status == 200 and b'[server]' in r.body and b'name=MyServer' in r.body and b'share=Data' in r.body, r.body[:200])
    exported = r.body.decode()
    ok('import of garbage refused', api('import', {'data': 'hello'}).status == 400)
    r = api('import', {'data': exported})
    ok('import', r.status == 200 and r.json.get('applied', 0) > 0, r.body)

    print('== protocol')
    body = b'GET /favicon.svg HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n'
    out = raw(body * 3 + b'GET /webapi/info HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n')
    ok('pipelined requests answered in order', out.count(b'HTTP/1.1 302') == 3 and out.count(b'HTTP/1.1 403') == 1 and out.index(b'403') > out.rindex(b'302'), out[:200])
    out = raw(b'GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 5\r\nContent-Length: 6\r\n\r\nhello')
    ok('two Content-Lengths: 400', out.startswith(b'HTTP/1.1 400'), out[:60])
    out = raw(b'POST /webapi/login HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n')
    ok('chunked body: 411', out.startswith(b'HTTP/1.1 411'), out[:60])
    out = raw(b'GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nX: ' + b'a' * 9000 + b'\r\n\r\n')
    ok('huge head: 431', out.startswith(b'HTTP/1.1 431'), out[:60])
    out = raw(b'GET / HTTP/1.1\r\n\r\n')
    ok('no Host: 400', out.startswith(b'HTTP/1.1 400'), out[:60])
    out = raw(b'FOO\r\n\r\n')
    ok('garbage: 400', out.startswith(b'HTTP/1.1 400'), out[:60])
    out = raw(b'GET /%00 HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n')
    ok('%00 in a path: 400', out.startswith(b'HTTP/1.1 400'), out[:60])
    out = raw(b'GET / HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n')
    ok('HTTP/1.0 closes', b'Connection: close' in out)
    r = req('POST', '/webapi/shell', b'x' * 300000, headers=A)
    ok('a big form body: 413', r.status == 413)
    # many connections at once from one address: 16 are served at a time
    # (MAX_PER_IP), the rest are closed so that other addresses keep room
    socks = [socket.create_connection(('127.0.0.1', HTTP)) for _ in range(16)]
    for s2 in socks:
        s2.sendall(b'GET /favicon.svg HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n')
    got = 0
    for s2 in socks:
        s2.settimeout(10)
        try:
            d = b''
            while True:
                k = s2.recv(65536)
                if not k:
                    break
                d += k
            got += d.startswith(b'HTTP/1.1 ')
        except socket.timeout:
            pass
        s2.close()
    ok('16 connections at once from one address: all answered', got == 16, got)
    socks = [socket.create_connection(('127.0.0.1', HTTP)) for _ in range(20)]
    other = socket.create_connection(('127.0.0.1', HTTP), source_address=('127.0.0.4', 0))
    other.sendall(b'GET /favicon.svg HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n')
    other.settimeout(10)
    d = b''
    try:
        while True:
            k = other.recv(65536)
            if not k:
                break
            d += k
    except (socket.timeout, ConnectionResetError):
        pass
    other.close()
    for s2 in socks:
        s2.close()
    ok('another address is served while one address holds 20 connections', d.startswith(b'HTTP/1.1 302'), d[:40])

    print('== sign-out')
    r = api('logout', {})
    ok('sign out', r.status == 200 and 'Max-Age=0' in r.headers.get('set-cookie', ''))
    ok('the old cookie no longer works', req('GET', '/webapi/info', headers=G).status == 401)


def fuzz(root):
    print('== fuzzing the HTTP parser and the API (%d requests)' % ROUNDS)
    rnd = random.Random(1234)
    seeds = [
        b'GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n',
        b'GET /webapi/state HTTP/1.1\r\nHost: 127.0.0.1\r\nAccept-Encoding: gzip\r\n\r\n',
        b'POST /webapi/login HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 27\r\n\r\nuser=admin&password=nopenop',
        b'POST /webapi/setup HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 40\r\nOrigin: http://127.0.0.1\r\n\r\nname=a&user=b&password=cccccccc&confirm=',
        b'GET /webapi/files?path=%2FUsers HTTP/1.1\r\nHost: 127.0.0.1\r\nCookie: ' + SID_NAME.encode() + b'=' + b'a' * 64 + b'\r\n\r\n',
        b'POST /webapi/upload?dir=%2F&name=x HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 10\r\n\r\n0123456789',
        b'GET /webapi/log?since=0&src=kernel&q=a%20b HTTP/1.1\r\nHost: hosttest.local:5000\r\n\r\n',
    ]
    tokens = [b'\r\n', b'\n', b' ', b'%', b'%0', b'%zz', b'?', b'&', b'=', b':', b'Content-Length: ', b'999999999999', b'-1',
              b'Host: ', b'Cookie: ' + SID_NAME.encode() + b'=', b';', b'\x00', b'\xff', b'/../', b'//', b'HTTP/1.1', b'Transfer-Encoding: chunked\r\n']
    alive = 0
    for i in range(ROUNDS):
        d = bytearray(rnd.choice(seeds))
        for _ in range(rnd.randint(1, 6)):
            op = rnd.randint(0, 4)
            pos = rnd.randint(0, len(d))
            if op == 0 and d:
                del d[pos:pos + rnd.randint(1, 8)]
            elif op == 1:
                d[pos:pos] = rnd.choice(tokens)
            elif op == 2 and d:
                d[min(pos, len(d) - 1)] = rnd.randint(0, 255)
            elif op == 3:
                d[pos:pos] = bytes(rnd.randint(0, 255) for _ in range(rnd.randint(1, 30)))
            else:
                d += d[:rnd.randint(0, len(d))]
        try:
            s = socket.create_connection(('127.0.0.1', HTTP), timeout=2)
            s.sendall(bytes(d))
            s.shutdown(socket.SHUT_WR)
            s.settimeout(0.3)
            try:
                s.recv(4096)
            except socket.timeout:
                pass
            s.close()
            alive += 1
        except OSError:
            pass
    ok('fuzz: %d requests sent' % alive, alive > ROUNDS * 0.9, alive)
    r = req('GET', '/webapi/state', tls=True)
    ok('still answers after the fuzzer', r.status == 200)
    # TLS: garbage at the handshake
    for i in range(200):
        try:
            s = socket.create_connection(('127.0.0.1', HTTPS), timeout=2)
            s.sendall(bytes(random.getrandbits(8) for _ in range(random.randint(1, 600))))
            s.settimeout(0.2)
            try:
                s.recv(100)
            except socket.timeout:
                pass
            s.close()
        except OSError:
            pass
    ok('HTTPS still answers after garbage handshakes', req('GET', '/webapi/state', tls=True).status == 200)


if __name__ == '__main__':
    main()
