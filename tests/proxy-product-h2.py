"""Portable owned-lab HTTP/2 acceptance through the installed MAPP CLI product.

The H2 peer is a separately linked nghttp2 fixture. Python uses only its
standard library; no host HTTP/2 package, network fetch, or external target is
involved. This test never exposes the synthetic bearer in output.
"""
import hashlib
import importlib.util
import queue
import subprocess
import sys
import threading
import time
from contextlib import contextmanager
from pathlib import Path

root = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('proxy_product', root / 'proxy-product-e2e.py')
product = importlib.util.module_from_spec(spec)
spec.loader.exec_module(product)
product.MAPP = sys.argv[1]
peer_binary = sys.argv[2]

def digest(body):
    return hashlib.sha256(body).hexdigest()

@contextmanager
def client(proxy, origin_port, token, ca):
    peer = subprocess.Popen(
        [peer_binary, 'client', str(proxy.port), str(origin_port), str(token), str(ca)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, bufsize=1)
    lines = queue.Queue()
    def read_output():
        for line in peer.stdout:
            lines.put(line.rstrip('\n'))
        lines.put(None)
    reader = threading.Thread(target=read_output, daemon=True)
    reader.start()
    try:
        output = []
        while len(output) < 6:
            line = lines.get(timeout=15)
            if line is None:
                raise AssertionError(f'HTTP/2 peer exited early: {peer.stderr.read()}')
            output.append(line)
            if line == 'VERIFIED TLS h2 localhost':
                break
        assert output[-1] == 'VERIFIED TLS h2 localhost', output
        rows = [line.split() for line in output if line.startswith('RESULT ')]
        assert len(rows) == 2 and {int(row[1]) for row in rows} == {1, 3}, output
        assert all(row[2] == '200' for row in rows), output
        yield rows, '\n'.join(output)
    finally:
        if peer.poll() is None:
            try:
                peer.stdin.write('CLOSE\n')
                peer.stdin.flush()
                peer.stdin.close()
                peer.wait(timeout=5)
            except (BrokenPipeError, OSError, subprocess.TimeoutExpired):
                peer.kill()
                peer.wait(timeout=5)
        reader.join(timeout=5)
        error = peer.stderr.read()
        assert peer.returncode == 0, (peer.returncode, error)

def history(proxy, count):
    for _ in range(100):
        result = proxy.command('HISTORY', 'history')
        if len(result['rows']) == count and all(
                row['outcome'] == 'complete' for row in result['rows']):
            return result['rows']
        time.sleep(0.02)
    raise AssertionError(f'paired product history incomplete: {result!r}')

roles = product.fixture.inspection_origin_roles()['inspection_origin_valid']
origin = subprocess.Popen(
    [peer_binary, 'origin', str(roles['certificate']), str(roles['private_key'])],
    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
try:
    ready = origin.stdout.readline().split()
    assert ready[0] == 'PORT' and len(ready) == 2, ready
    port = int(ready[1])
    class H2Origin:
        def port(self, _kind):
            return port
    with product.product_directory() as temp:
        token = temp / 'token.txt'
        token.write_text(product.TOKEN, encoding='ascii')
        product.secure_token_file(token)
        with product.ProductProxy(temp / 'h2-origin.db', token, H2Origin(),
                                  temp / 'ca', temp / 'public-ca.crt',
                                  roles['trust_certificate']) as proxy:
            body = b'fictional-portable-h2-origin\x00\xff'
            first = product.inspected_request(proxy.port, port, temp / 'public-ca.crt',
                                              'GET', '/portable-get')
            upload = bytes(range(256)) * 100
            second = product.inspected_request(proxy.port, port, temp / 'public-ca.crt',
                                               'POST', '/portable-upload', upload)
            assert first == second == (200, body), (first, second)
            with client(proxy, port, token, temp / 'public-ca.crt') as (peer_rows, peer_output):
                assert all(row[3:] == [str(len(body)), digest(body)]
                           for row in peer_rows), peer_output
                rows = history(proxy, 4)
            assert [(row['protocol'], row['origin_protocol'], row['normalization'],
                     row['outcome']) for row in rows] == [
                ('HTTP/1.1', 'HTTP/2', 'h1-to-h2', 'complete')] * 2 + [
                ('HTTP/2', 'HTTP/2', 'none', 'complete')] * 2, rows
            assert [(row['client_stream_id'], row['origin_stream_id']) for row in rows] == [
                (0, 1), (0, 1), (1, 1), (3, 1)], rows
            assert not any(field['name'].lower() == 'host' for field in
                           rows[2]['original_request']['headers']), rows[2]
            assert not any(field['name'].lower() == 'host' for field in
                           rows[2]['transmitted_request']['headers']), rows[2]
            assert rows[1]['original_request']['body']['observed_bytes'] == len(upload)
            proxy.command('STOP', 'stopped')
            print('H1_H2_AND_H2_H2_PASS', digest(body), digest(upload),
                  [(row['client_stream_id'], row['origin_stream_id']) for row in rows],
                  flush=True)
finally:
    origin.terminate()
    output, errors = origin.communicate(timeout=5)
    assert origin.returncode is not None
    assert output.count('ORIGIN ') == 4, (output, errors)

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-to-h1', 'inspection_origin_valid') as owned_h1:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    with product.ProductProxy(temp / 'h1-origin.db', token, owned_h1,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate']) as proxy:
        with client(proxy, owned_h1.port('https'), token,
                    temp / 'public-ca.crt') as (peer_rows, peer_output):
            assert peer_rows[0][3:] == ['2', digest(b'OK')], peer_output
            assert peer_rows[1][3:] == ['4', digest(b'\x00\xffOK')], peer_output
            rows = history(proxy, 2)
        assert [(row['protocol'], row['origin_protocol'], row['normalization'],
                 row['outcome']) for row in rows] == [
            ('HTTP/2', 'HTTP/1.1', 'h2-to-h1', 'complete')] * 2, rows
        assert [row['client_stream_id'] for row in rows] == [1, 3]
        assert all(row['origin_stream_id'] == 0 for row in rows)
        assert not any(field['name'].lower() == 'host' for field in
                       rows[0]['original_request']['headers'])
        assert rows[1]['original_request']['body']['observed_bytes'] == 25600
        transcript = owned_h1.transcript.snapshot()
        assert [entry.request_line for entry in transcript] == [
            b'GET /ok HTTP/1.1\r\n', b'POST /binary HTTP/1.1\r\n'], transcript
        assert len(transcript[1].body) == 25600
        proxy.command('STOP', 'stopped')
        print('H2_H1_PASS', [(row['client_stream_id'], row['outcome']) for row in rows],
              digest(transcript[1].body), flush=True)
