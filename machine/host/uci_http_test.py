# SPDX-License-Identifier: GPL-2.0-or-later
"""UCI HTTP target against a server on this PC. In machine/:
  gcc -O1 -std=gnu11 -w host/uci_http_test.c host/uci_net_host.c -lws2_32 -o ../build/machine/uci_http_test.exe
  python host/uci_http_test.py ../build/machine/uci_http_test.exe"""
import http.server, json, subprocess, sys, threading

got = []
class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *a): pass
    def do_GET(self):
        n = int(self.headers.get('Content-Length', 0))
        got.append((self.command, self.path, self.headers.get('Content-Type'), self.headers.get('X-Test'), self.rfile.read(n)))
        body = b'0123456789' * 200 if self.path == '/big' else b'<p>' if self.path == '/html' else json.dumps({'user': 'Bart', 'cars': [1, {'n': -2}], 'ok': True}).encode()
        self.send_response(404 if self.path == '/html' else 200)
        self.send_header('X-Answer', 'yes')
        if self.path == '/chunks':
            self.send_header('Transfer-Encoding', 'chunked'); self.end_headers()
            for i in range(0, len(body), 7): self.wfile.write(b'%x\r\n%s\r\n' % (len(body[i:i + 7]), body[i:i + 7]))
            self.wfile.write(b'0\r\n\r\n')
        else:
            self.send_header('Content-Length', str(len(body))); self.end_headers(); self.wfile.write(body)
    do_POST = do_PUT = do_GET

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
U = b'http://127.0.0.1:%d' % srv.server_address[1]
s = lambda t: bytes([len(t)]) + t
OK = b'000 OK'
steps = [                                  # command, reply, start of the status
    (b'\x06\x01', b'ULTIMATE HTTP TARGET V1.0', OK), (b'\x06\x10', b'', OK),
    (b'\x06\x11\x01' + U + b'/get', b'\0', OK), (b'\x06\x13\0X-Test: 1', b'', OK),
    (b'\x06\x14\0x-test', b'1', OK), (b'\x06\x15\0\x01', b'Host: 127.0.0.1\r', OK),
    (b'\x06\x31\0\xff', b'\x01\0', b'200 OK'), (b'\x06\x14\x01x-answer', b'yes', OK),
    (b'\x06\x2a\0user', b'\x03\x04Bart', OK), (b'\x06\x2a\0cars[1]/n', b'\x01\xfe\xff\xff\xff', OK),
    (b'\x06\x2a\0cars', b'\x05\x02\x01\x01\0\0\0\x04\x01\x01n\x01\xfe\xff\xff\xff', OK),
    (b'\x06\x2a\0nix', b'', b'400 BAD FORMAT: ELEMENT nix NOT FOUND'),
    (b'\x06\x11\x01' + U + b'/chunks', b'\x02', OK), (b'\x06\x31\x02\xff', b'\x03\x01', b'200 OK'), (b'\x06\x2a\x01ok', b'\x02\x01', OK),
    (b'\x06\x11\x01' + U + b'/big', b'\x04', OK), (b'\x06\x32\x04\xff', b'0123456789' * 200, b'HTTP/1.1 200 OK\r\n'),
    (b'\x06\x11\x01' + U + b'/html', b'\x05', OK), (b'\x06\x31\x05\xff', b'', b'400 NO VALID JSON'),
    (b'\x06\x11\x03' + U + b'/post', b'\x06', OK), (b'\x06\x21\x02', b'\x02', OK), (b'\x06\x21\x04', b'\x03', OK), (b'\x06\x21\x01', b'\x04', OK)]
for b in (2, 3):
    steps += [(bytes([6, 0x23, b]) + s(b'n') + b'\xf4\x01', b'', OK), (bytes([6, 0x25, b]) + s(b't') + s(b'a&b'), b'', OK),
              (bytes([6, 0x27, b]) + s(b'l'), b'', OK), (bytes([6, 0x24, b, 0, 1]), b'', OK), (bytes([6, 0x28, b]), b'', OK)]
steps += [(b'\x06\x2c\x04\0\x01\xff', b'', OK)] + [(bytes([6, 0x32, 6, b]), None, b'HTTP/1.1 200 OK') for b in (2, 3, 4)]
steps += [(b'\x06\x11\x01https://example.com/', b'\x07', OK), (b'\x06\x32\x07\xff', b'', b'503 SERVICE UNAVAILABLE')]
out = subprocess.run([sys.argv[1]], input='\n'.join(c.hex() for c, _, _ in steps) + '\nreset\n', capture_output=True, text=True, timeout=60).stdout.splitlines()
bad = 0
for (c, reply, stat), l in zip(steps, out):
    r, t = (bytes.fromhex(x) for x in l[2:].split(' S '))
    if (reply is not None and r != reply) or not t.startswith(stat): bad += 1; print('WRONG', c, r[:80], t[:80])
want = [('GET', '/get', None, '1', b''), ('GET', '/chunks', None, None, b''), ('GET', '/big', None, None, b''), ('GET', '/html', None, None, b''),
        ('POST', '/post', 'application/json', None, b'{ \n  "n" : 500,\n  "t" : "a&b",\n  "l" : [ true ]\n}\n'),
        ('POST', '/post', 'application/x-www-form-urlencoded', None, b'n=500&t=a%26b&l=%5Btrue%5D\n'), ('POST', '/post', 'application/octet-stream', None, b'\0\x01\xff')]
if got != want: bad += 1; print('WRONG requests', got)
if out[-1] != 'mem 0': bad += 1; print('memory left:', out[-1])
print(len(steps), 'commands:', 'FAILED %d' % bad if bad or len(out) != len(steps) + 1 else 'ok')
sys.exit(bool(bad))
