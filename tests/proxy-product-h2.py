"""Portable owned-lab HTTP/2 acceptance through the built MAPP CLI product.

The H2 peer is a separately linked nghttp2 fixture. Python uses only its
standard library; no host HTTP/2 package, network fetch, or external target is
involved. This test never exposes the synthetic bearer in output.
"""
import hashlib
import importlib.util
import base64
import http.client
import json
from collections import Counter
import queue
import subprocess
import sys
import threading
import time
from contextlib import contextmanager
from concurrent.futures import ThreadPoolExecutor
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
def client(proxy, origin_port, token, ca, before_ready=None, expected_status=None,
           expected_reset=(), mode='client'):
    peer = subprocess.Popen(
        [peer_binary, mode, str(proxy.port), str(origin_port), str(token), str(ca)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, bufsize=1)
    lines = queue.Queue()
    def read_output():
        for line in peer.stdout:
            lines.put(line.rstrip('\n'))
        lines.put(None)
    reader = threading.Thread(target=read_output, daemon=True)
    reader.start()
    entered = False
    try:
        if before_ready:
            before_ready(peer)
        output = []
        while len(output) < 8:
            line = lines.get(timeout=15)
            if line is None:
                raise AssertionError(f'HTTP/2 peer exited early: {peer.stderr.read()}')
            output.append(line)
            if line == 'VERIFIED TLS h2 localhost':
                break
        assert output[-1] == 'VERIFIED TLS h2 localhost', output
        rows = [line.split() for line in output if line.startswith('RESULT ')]
        reset_rows = [line.split() for line in output if line.startswith('RESET ')]
        if mode == 'client-slow-stop':
            assert not rows and not reset_rows and \
                   any(line.startswith('SIBLING_COMPLETE 1 ') for line in output) and \
                   any(line.startswith('STOPPED_FLOW 1 ') for line in output), output
        elif mode == 'client-overflow-length':
            result_status = {int(row[1]): row[2] for row in rows}
            resets = {int(row[1]) for row in reset_rows}
            assert result_status.get(3) == '200' and (
                (1 in resets and 1 not in result_status) or
                (not resets and result_status.get(1) in ('400', '413'))), output
        else:
            assert {int(row[1]) for row in reset_rows} == set(expected_reset), output
            assert {int(row[1]) for row in rows} == {1, 3} - set(expected_reset), output
            expected = expected_status if expected_status is not None else {
                stream: '200' for stream in {1, 3} - set(expected_reset)}
            assert {int(row[1]): row[2] for row in rows} == expected, output
        entered = True
        yield rows, '\n'.join(output)
    finally:
        if peer.poll() is None:
            try:
                if entered:
                    if mode != 'client-slow-stop':
                        peer.stdin.write('CLOSE\n')
                        peer.stdin.flush()
                    peer.stdin.close()
                    peer.wait(timeout=5)
                else:
                    peer.kill()
                    peer.wait(timeout=5)
            except (BrokenPipeError, OSError, subprocess.TimeoutExpired):
                peer.kill()
                peer.wait(timeout=5)
        reader.join(timeout=5)
        error = peer.stderr.read()
        if entered:
            assert peer.returncode == 0, (peer.returncode, error)

def history(proxy, count):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        result = proxy.command('HISTORY', 'history')
        if len(result['rows']) == count and all(
                row['outcome'] == 'complete' for row in result['rows']):
            return result['rows']
        time.sleep(0.02)
    raise AssertionError(f'paired product history incomplete: {result!r}')

def outcomes(proxy, expected):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        rows = proxy.command('HISTORY', 'history')['rows']
        if [row['outcome'] for row in rows] == expected:
            return rows
        time.sleep(0.02)
    raise AssertionError(f'paired product outcomes differ: {rows!r}')

roles = product.fixture.inspection_origin_roles()['inspection_origin_valid']
origin = subprocess.Popen(
    [peer_binary, 'origin', str(roles['certificate']), str(roles['private_key'])],
    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
try:
    ready_lines = queue.Queue()
    threading.Thread(target=lambda: ready_lines.put(origin.stdout.readline()),
                     daemon=True).start()
    ready = ready_lines.get(timeout=10).split()
    assert ready[0] == 'PORT' and len(ready) == 2, ready
    port = int(ready[1])
    class H2Origin:
        def port(self, _kind):
            return port
    with product.product_directory() as temp:
        token = temp / 'token.txt'
        token.write_text(product.TOKEN, encoding='ascii')
        product.secure_token_file(token)
        scope = product.private_scope_file(temp, (
            f'pause-h2-origin intercept response include localhost {port} '
            '/portable-get GET 200 application/octet-stream',
        ))
        with product.ProductProxy(temp / 'h2-origin.db', token, H2Origin(),
                                  temp / 'ca', temp / 'public-ca.crt',
                                  roles['trust_certificate'], scope_file=scope) as proxy:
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
            expected_requests = [('GET', '/portable-get', 0),
                                 ('POST', '/portable-upload', len(upload)),
                                 ('GET', '/ok', 0), ('POST', '/binary', 25600)]
            assert [(row['original_request']['method'],
                     row['original_request']['target'],
                     row['original_request']['body']['observed_bytes'])
                    for row in rows] == expected_requests, rows
            assert all(row['transmitted_request']['body']['observed_bytes'] ==
                       row['original_request']['body']['observed_bytes'] and
                       row['received_response']['status'] == 200 and
                       row['delivered_response']['status'] == 200 and
                       row['received_response']['body']['observed_bytes'] == len(body) and
                       row['delivered_response']['body']['observed_bytes'] == len(body)
                       for row in rows), rows
            proxy.command('INTERCEPT ON', 'intercept-action')
            edited_h1_response = b'edited-h1-client-response\x00\xff'
            with ThreadPoolExecutor(max_workers=1) as clients:
                request = clients.submit(product.inspected_request, proxy.port, port,
                                         temp / 'public-ca.crt', 'GET', '/portable-get')
                queued = product.wait_for_intercepts(proxy, 1)['queued'][0]
                assert queued['phase'] == 'response' and \
                       queued['client_stream_id'] == 0 and queued['status'] == 200, queued
                prepared = proxy.command(f'INTERCEPT PREPARE {queued["id"]} 1',
                                         'intercept-edit')
                assert prepared['revision'] == 1, prepared
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    view = proxy.command(f'INTERCEPT VIEW {queued["id"]} 1',
                                         'intercept-view')
                    if view['body_ready']:
                        break
                    time.sleep(0.02)
                assert view['body_ready'] and \
                       base64.b64decode(view['source_body_b64']) == body, view
                edited = proxy.command(
                    f'INTERCEPT EDIT {queued["id"]} 1 BODY '
                    f'{base64.b64encode(edited_h1_response).decode()}',
                    'intercept-edit')
                assert edited['revision'] == 2 and edited['body_ready'], edited
                assert proxy.command(f'INTERCEPT FORWARD {queued["id"]}',
                                     'intercept-action')['affected'] == 1
                assert request.result(timeout=10) == (200, edited_h1_response)
            rows = history(proxy, 5)
            assert rows[4]['origin_protocol'] == 'HTTP/2' and \
                   rows[4]['received_response']['body']['observed_bytes'] == len(body) and \
                   rows[4]['delivered_response']['body']['observed_bytes'] == \
                   len(edited_h1_response), rows[4]
            with client(proxy, port, token, temp / 'public-ca.crt',
                        expected_status={1: '502', 3: '200'},
                        mode='client-origin-reset') as (peer_rows, peer_output):
                assert peer_rows[0][3:] == ['0', digest(b'')], peer_output
                assert peer_rows[1][3:] == [str(len(body)), digest(body)], peer_output
                rows = outcomes(proxy, ['complete'] * 5 + ['incomplete', 'complete'])
            assert rows[5]['protocol'] == 'HTTP/2' and \
                   rows[5]['origin_protocol'] == 'HTTP/2' and \
                   rows[5]['transmitted_request']['body']['known_total'] == 0 and \
                   rows[5]['received_response'] is None and \
                   rows[5]['delivered_response']['status'] == 502 and \
                   rows[5]['delivered_response']['body']['availability'] == 'none', rows[5]
            assert rows[6]['received_response']['status'] == 200 and \
                   rows[6]['delivered_response']['status'] == 200, rows[6]
            edited_h2_response = b'edited-h2-to-h2-response\x00\xff'
            def review_h2_response(_peer):
                queued = product.wait_for_intercepts(proxy, 1)['queued'][0]
                assert (queued['phase'], queued['client_stream_id'], queued['status']) == (
                    'response', 1, 200), queued
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    observed = proxy.command('HISTORY', 'history')['rows']
                    if len(observed) == 9 and observed[8]['outcome'] == 'complete':
                        break
                    time.sleep(0.02)
                assert len(observed) == 9 and observed[8]['outcome'] == 'complete', observed
                assert observed[7]['received_response']['status'] == 200 and \
                       observed[7]['delivered_response'] is None, observed[7]
                prepared = proxy.command(f'INTERCEPT PREPARE {queued["id"]} 1',
                                         'intercept-edit')
                assert prepared['revision'] == 1, prepared
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    viewed = proxy.command(f'INTERCEPT VIEW {queued["id"]} 1',
                                           'intercept-view')
                    if viewed['body_ready']:
                        break
                    time.sleep(0.02)
                assert viewed['body_ready'] and \
                       base64.b64decode(viewed['source_body_b64']) == body, viewed
                edited = proxy.command(f'INTERCEPT EDIT {queued["id"]} 1 STATUS 202',
                                       'intercept-edit')
                assert edited['revision'] == 2, edited
                edited = proxy.command(
                    f'INTERCEPT EDIT {queued["id"]} 2 BODY '
                    f'{base64.b64encode(edited_h2_response).decode()}', 'intercept-edit')
                assert edited['revision'] == 3 and edited['body_ready'], edited
                assert proxy.command(f'INTERCEPT FORWARD {queued["id"]}',
                                     'intercept-action')['affected'] == 1
            with client(proxy, port, token, temp / 'public-ca.crt',
                        review_h2_response, {1: '202', 3: '200'},
                        mode='client-h2-response-edit') as (peer_rows, peer_output):
                assert peer_rows[0][3:] == [str(len(edited_h2_response)),
                                            digest(edited_h2_response)], peer_output
                assert peer_rows[1][3:] == [str(len(body)), digest(body)], peer_output
                rows = outcomes(proxy, ['complete'] * 5 +
                                ['incomplete', 'complete', 'complete', 'complete'])
            assert rows[7]['received_response']['status'] == 200 and \
                   rows[7]['delivered_response']['status'] == 202 and \
                   rows[7]['received_response']['body']['observed_bytes'] == len(body) and \
                   rows[7]['delivered_response']['body']['observed_bytes'] == \
                   len(edited_h2_response), rows[7]
            with client(proxy, port, token, temp / 'public-ca.crt',
                        mode='client-h2-trailers') as (peer_rows, peer_output):
                assert all(row[3:] == [str(len(body)), digest(body)]
                           for row in peer_rows), peer_output
                assert 'TRAILER 1 x-origin-end complete' in peer_output, peer_output
                rows = outcomes(proxy, ['complete'] * 5 + ['incomplete'] +
                                ['complete'] * 5)
            assert [row['client_stream_id'] for row in rows[9:]] == [1, 3] and \
                   all(row['origin_protocol'] == 'HTTP/2' for row in rows[9:]), rows[9:]
            assert rows[10]['original_request']['body']['observed_bytes'] == 25600 and \
                   rows[10]['transmitted_request']['body']['observed_bytes'] == 25600, rows[10]
            with client(proxy, port, token, temp / 'public-ca.crt',
                        expected_status={3: '200'}, expected_reset=(1,),
                        mode='client-bad-origin-length') as (peer_rows, peer_output):
                assert peer_rows[0][3:] == [str(len(body)), digest(body)], peer_output
                rows = outcomes(proxy, ['complete'] * 5 + ['incomplete'] +
                                ['complete'] * 5 + ['incomplete', 'complete'])
            assert rows[11]['received_response']['status'] == 200 and \
                   rows[11]['received_response']['body']['availability'] == \
                   'incomplete_transfer' and \
                   (rows[11]['delivered_response'] is None or
                    rows[11]['delivered_response']['body']['availability'] ==
                    'incomplete_transfer'), rows[11]
            try:
                product.inspected_request(proxy.port, port, temp / 'public-ca.crt',
                                          'GET', '/bad-length')
            except (http.client.IncompleteRead, ConnectionError, OSError):
                pass
            else:
                raise AssertionError('malformed H2 origin length looked complete to H1 client')
            rows = outcomes(proxy, ['complete'] * 5 + ['incomplete'] +
                            ['complete'] * 5 + ['incomplete', 'complete', 'incomplete'])
            assert rows[13]['protocol'] == 'HTTP/1.1' and \
                   rows[13]['origin_protocol'] == 'HTTP/2' and \
                   rows[13]['received_response']['body']['availability'] == \
                   'incomplete_transfer', rows[13]
            with client(proxy, port, token, temp / 'public-ca.crt',
                        expected_status={1: '502', 3: '200'},
                        mode='client-origin-goaway') as (peer_rows, peer_output):
                assert peer_rows[0][3:] == ['0', digest(b'')], peer_output
                assert peer_rows[1][3:] == [str(len(body)), digest(body)], peer_output
                rows = outcomes(proxy, ['complete'] * 5 + ['incomplete'] +
                                ['complete'] * 5 + ['incomplete', 'complete',
                                                   'incomplete', 'incomplete', 'complete'])
            assert rows[14]['received_response'] is None and \
                   rows[14]['delivered_response']['status'] == 502 and \
                   rows[14]['origin_protocol'] == 'HTTP/2', rows[14]
            proxy.command('STOP', 'stopped')
            revision = proxy.command('FREEZE', 'frozen')['revision']
        reopened = subprocess.run(
            [product.MAPP, 'proxy', 'reopen', '--project',
             str(temp / 'h2-origin.db'), '--revision', str(revision)],
            text=True, capture_output=True, timeout=10)
        assert reopened.returncode == 0 and \
               json.loads(reopened.stdout)['rows'] == rows, reopened.stderr
        print('H1_H2_AND_H2_H2_PASS', digest(body), digest(upload),
              [(row['client_stream_id'], row['origin_stream_id']) for row in rows],
              flush=True)
finally:
    origin.terminate()
    try:
        output, errors = origin.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        origin.kill()
        output, errors = origin.communicate(timeout=5)
    assert origin.returncode is not None
    observations = Counter(tuple(line.split()[2:]) for line in output.splitlines()
                           if line.startswith('ORIGIN '))
    expected = Counter([
        ('GET', '/portable-get', '0', digest(b'')),
        ('GET', '/portable-get', '0', digest(b'')),
        ('POST', '/portable-upload', '25600', digest(bytes(range(256)) * 100)),
        ('GET', '/ok', '0', digest(b'')),
        ('POST', '/binary', '25600', digest(b'P' * 25600)),
        ('GET', '/abort', '0', digest(b'')),
        ('POST', '/binary', '25600', digest(b'P' * 25600)),
        ('GET', '/portable-get', '0', digest(b'')),
        ('POST', '/binary', '25600', digest(b'P' * 25600)),
        ('GET', '/with-trailer', '0', digest(b'')),
        ('POST', '/binary', '25600', digest(b'P' * 25600)),
        ('GET', '/bad-length', '0', digest(b'')),
        ('GET', '/goaway', '0', digest(b'')),
        ('POST', '/binary', '25600', digest(b'P' * 25600)),
        ('POST', '/binary', '25600', digest(b'P' * 25600)),
        ('GET', '/bad-length', '0', digest(b'')),
    ])
    assert observations == expected, (observations, errors)
    assert [line.split()[2:] for line in output.splitlines()
            if line.startswith('ORIGIN_TRAILER ')] == [
                ['x-tail', 'owned-h2-tail']], output

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-to-h1', 'inspection_origin_valid') as owned_h1:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    scope = product.private_scope_file(temp, (
        f'pause-post intercept request include localhost {owned_h1.port("https")} '
        '/binary POST * *',
    ))
    edited_upload = b'R' * 30000 + b'\x00\xff'
    with product.ProductProxy(temp / 'h1-origin.db', token, owned_h1,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate'], scope_file=scope) as proxy:
        proxy.command('INTERCEPT ON', 'intercept-action')
        def review_post(_peer):
            pending = product.wait_for_intercepts(proxy, 1)
            item = pending['queued'][0]
            assert (item['phase'], item['client_stream_id'], item['target']) == (
                'request', 3, '/binary'), item
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                rows = proxy.command('HISTORY', 'history')['rows']
                if len(rows) == 2 and rows[0]['outcome'] == 'complete':
                    break
                time.sleep(0.02)
            assert len(rows) == 2 and rows[0]['outcome'] == 'complete', rows
            assert rows[1]['origin_protocol'] == 'unknown' and \
                   rows[1]['transmitted_request'] is None, rows[1]
            viewed = proxy.command(f'INTERCEPT VIEW {item["id"]} 1', 'intercept-view')
            assert viewed['source_kind'] == 'parsed-normalized', viewed
            assert proxy.command(
                f'INTERCEPT EDIT {item["id"]} 1 HEADER Host '
                f'{base64.b64encode(b"wrong.invalid").decode()}', 'error')['reason'] == \
                'intercept-invalid-edit'
            edited = proxy.command(
                f'INTERCEPT EDIT {item["id"]} 1 HEADER X-Fixture-ID '
                f'{base64.b64encode(b"reviewed-h2").decode()}', 'intercept-edit')
            assert edited['revision'] == 2, edited
            assert proxy.command(f'INTERCEPT VIEW {item["id"]} 1', 'error')['reason'] == \
                'intercept-stale-revision'
            prepared = proxy.command(f'INTERCEPT PREPARE {item["id"]} 2',
                                     'intercept-edit')
            assert prepared['revision'] == 2, prepared
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                changed = proxy.command(f'INTERCEPT VIEW {item["id"]} 2',
                                        'intercept-view')
                if changed['body_ready']:
                    break
                time.sleep(0.02)
            assert changed['body_ready'] and changed['header_changed'], changed
            assert base64.b64decode(changed['source_body_b64']) == b'P' * 25600
            edited = proxy.command(
                f'INTERCEPT EDIT {item["id"]} 2 BODY '
                f'{base64.b64encode(edited_upload).decode()}', 'intercept-edit')
            assert edited['revision'] == 3 and edited['body_ready'], edited
            changed = proxy.command(f'INTERCEPT VIEW {item["id"]} 3',
                                    'intercept-view')
            assert base64.b64decode(changed['staged_body_b64']) == edited_upload
            assert proxy.command(f'INTERCEPT FORWARD {item["id"]}',
                                 'intercept-action')['affected'] == 1
        with client(proxy, owned_h1.port('https'), token,
                    temp / 'public-ca.crt', review_post) as (peer_rows, peer_output):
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
        assert transcript[1].body == edited_upload
        assert ('X-Fixture-ID', 'reviewed-h2') in transcript[1].headers, transcript[1]
        sent_headers = {field['name'].lower(): field['value'] for field in
                        rows[1]['transmitted_request']['headers']}
        assert sent_headers['x-fixture-id'] == 'reviewed-h2', sent_headers
        assert sent_headers['content-length'] == str(len(edited_upload)), sent_headers
        assert [(row['original_request']['method'],
                 row['original_request']['target'],
                 row['original_request']['body']['observed_bytes'])
                for row in rows] == [('GET', '/ok', 0), ('POST', '/binary', 25600)]
        assert rows[0]['transmitted_request']['body']['observed_bytes'] == 0
        assert rows[1]['transmitted_request']['body']['observed_bytes'] == len(edited_upload)
        assert all(row['received_response']['status'] == 200 and
                   row['delivered_response']['status'] == 200 and
                   row['received_response']['body']['observed_bytes'] ==
                   row['delivered_response']['body']['observed_bytes']
                   for row in rows), rows
        proxy.command('INTERCEPT OFF', 'intercept-action')
        with client(proxy, owned_h1.port('https'), token, temp / 'public-ca.crt',
                    expected_status={1: '502', 3: '200'},
                    mode='client-nine-interim') as (peer_rows, peer_output):
            assert peer_rows[0][3:] == ['0', digest(b'')], peer_output
            assert peer_rows[1][3:] == ['4', digest(b'\x00\xffOK')], peer_output
            rows = outcomes(proxy, ['complete', 'complete', 'incomplete', 'complete'])
        assert rows[2]['received_response'] is None and \
               rows[2]['delivered_response']['status'] == 502 and \
               rows[2]['delivered_response']['body']['availability'] == 'none', rows[2]
        assert [entry.request_line for entry in owned_h1.transcript.snapshot()] == [
            b'GET /ok HTTP/1.1\r\n', b'POST /binary HTTP/1.1\r\n',
            b'GET /response-9-interim HTTP/1.1\r\n', b'POST /binary HTTP/1.1\r\n']
        with client(proxy, owned_h1.port('https'), token, temp / 'public-ca.crt',
                    mode='client-trailers') as (peer_rows, peer_output):
            assert peer_rows[0][3:] == ['5', digest(b'hello')], peer_output
            assert peer_rows[1][3:] == ['4', digest(b'\x00\xffOK')], peer_output
            assert 'TRAILER 1 x-end yes' in peer_output, peer_output
            rows = outcomes(proxy, ['complete', 'complete', 'incomplete',
                                    'complete', 'complete', 'complete'])
        transcript = owned_h1.transcript.snapshot()
        assert transcript[5].trailers == (('x-tail', 'owned-h2-tail'),), transcript[5]
        assert rows[4]['received_response']['body']['observed_bytes'] == 5 and \
               rows[4]['delivered_response']['body']['observed_bytes'] == 5, rows[4]
        proxy.command('STOP', 'stopped')
        print('H2_H1_PASS', [(row['client_stream_id'], row['outcome']) for row in rows],
              digest(transcript[1].body), flush=True)

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-slow-consumer', 'inspection_origin_valid') as owned_large:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    large_body = product.fixture.large_binary_body()
    with product.ProductProxy(temp / 'slow-consumer.db', token, owned_large,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate']) as proxy:
        def release_first_stream(peer):
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                observed = proxy.command('HISTORY', 'history')['rows']
                if len(observed) == 2 and observed[1]['outcome'] == 'complete':
                    break
                time.sleep(0.02)
            assert len(observed) == 2 and observed[1]['outcome'] == 'complete', observed
            assert observed[0]['delivered_response'] is None or \
                   observed[0]['delivered_response']['body']['availability'] == \
                   'incomplete_transfer', observed[0]
            if observed[0]['delivered_response'] is not None:
                assert observed[0]['delivered_response']['body']['observed_bytes'] <= 65535
            status = proxy.command('STATUS', 'status')
            assert status['capture_failures'] == 0 and \
                   status['capture_admission_failures'] == 0 and \
                   status['pending_intercepts'] == 0, status
            peer.stdin.write('CREDIT 1\n')
            peer.stdin.flush()
        with client(proxy, owned_large.port('https'), token,
                    temp / 'public-ca.crt', release_first_stream,
                    mode='client-slow') as (peer_rows, peer_output):
            assert peer_rows[0][3:] == [str(len(large_body)), digest(large_body)], \
                peer_output
            assert peer_rows[1][3:] == ['4', digest(b'\x00\xffOK')], peer_output
            assert 'SIBLING_COMPLETE 1 ' in peer_output, peer_output
            rows = history(proxy, 2)
        assert [row['client_stream_id'] for row in rows] == [1, 3] and \
               all(row['origin_protocol'] == 'HTTP/1.1' for row in rows), rows
        assert rows[0]['received_response']['body']['observed_bytes'] == len(large_body) and \
               rows[0]['delivered_response']['body']['observed_bytes'] == len(large_body), rows[0]
        assert rows[0]['received_response']['body']['availability'] == \
               'omitted_by_policy' and \
               rows[0]['delivered_response']['body']['availability'] == \
               'omitted_by_policy', rows[0]
        assert [entry.request_line for entry in owned_large.transcript.snapshot()] == [
            b'GET /large-binary HTTP/1.1\r\n', b'POST /binary HTTP/1.1\r\n']
        proxy.command('STOP', 'stopped')
        print('H2_SLOW_CONSUMER_PASS', len(large_body), digest(large_body), flush=True)

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-stalled-stop', 'inspection_origin_valid') as owned_stopped:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    with product.ProductProxy(temp / 'stalled-stop.db', token, owned_stopped,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate']) as proxy:
        def stop_stalled_stream(peer):
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                observed = proxy.command('HISTORY', 'history')['rows']
                if len(observed) == 2 and observed[1]['outcome'] == 'complete':
                    break
                time.sleep(0.02)
            assert len(observed) == 2 and observed[1]['outcome'] == 'complete', observed
            assert observed[0]['outcome'] == 'in_flight', observed[0]
            stopped = proxy.command('STOP', 'stopped')
            assert stopped['state'] == 'stopped' and stopped['active'] == 0, stopped
            peer.stdin.write('STOP\n')
            peer.stdin.flush()
        with client(proxy, owned_stopped.port('https'), token,
                    temp / 'public-ca.crt', stop_stalled_stream,
                    mode='client-slow-stop') as (_peer_rows, peer_output):
            assert 'STOPPED_FLOW 1 ' in peer_output, peer_output
            rows = outcomes(proxy, ['cancelled', 'complete'])
        assert rows[0]['delivered_response'] is None or \
               rows[0]['delivered_response']['body']['availability'] == \
               'incomplete_transfer', rows[0]
        stop_drain = next(line for line in peer_output.splitlines()
                          if line.startswith('STOP_DRAIN '))
        print('H2_STALLED_STOP_PASS', [row['outcome'] for row in rows],
              stop_drain, flush=True)

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-overflow-length', 'inspection_origin_valid') as owned_overflow:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    with product.ProductProxy(temp / 'overflow-length.db', token, owned_overflow,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate']) as proxy:
        assert owned_overflow.accepted_connections('https') == 0
        with client(proxy, owned_overflow.port('https'), token,
                    temp / 'public-ca.crt', mode='client-overflow-length') as (
                        peer_rows, peer_output):
            assert any(row[1] == '3' and row[3:] == ['4', digest(b'\x00\xffOK')]
                       for row in peer_rows), peer_output
            rows = history(proxy, 1)
        assert rows[0]['client_stream_id'] == 3 and \
               rows[0]['original_request']['target'] == '/binary', rows
        assert [entry.request_line for entry in owned_overflow.transcript.snapshot()] == [
            b'POST /binary HTTP/1.1\r\n']
        # One authorized CONNECT verification socket plus stream 3's origin
        # socket; the malformed stream never opens a per-stream origin leg.
        assert owned_overflow.accepted_connections('https') == 2
        proxy.command('STOP', 'stopped')
        print('H2_OVERFLOW_LENGTH_DENIED_PASS', flush=True)

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-authority-scope', 'inspection_origin_valid') as owned_scope:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    port = owned_scope.port('https')
    scope = product.private_scope_file(temp, (
        f'deny-h2-path route request exclude localhost {port} /excluded GET * *',
    ))
    project = temp / 'authority-scope.db'
    with product.ProductProxy(project, token, owned_scope,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate'], scope_file=scope) as proxy:
        assert owned_scope.accepted_connections('https') == 0
        for mode, denied_status in (('client-wrong-authority', '400'),
                                    ('client-route-excluded', '403')):
            with client(proxy, port, token, temp / 'public-ca.crt',
                        expected_status={1: denied_status, 3: '200'},
                        mode=mode) as (peer_rows, peer_output):
                by_stream = {int(row[1]): row for row in peer_rows}
                assert by_stream[1][3:] == ['0', digest(b'')] and \
                       by_stream[3][3:] == ['4', digest(b'\x00\xffOK')], peer_output
                rows = history(proxy, 1 if mode == 'client-wrong-authority' else 2)
            assert all(row['client_stream_id'] == 3 and
                       row['original_request']['target'] == '/binary' and
                       row['outcome'] == 'complete' for row in rows), rows
            assert [entry.request_line for entry in
                    owned_scope.transcript.snapshot()] == [
                        b'POST /binary HTTP/1.1\r\n'] * len(rows)
            # Each client first verifies one CONNECT origin. Only its allowed
            # sibling stream may open one additional per-stream origin socket.
            assert owned_scope.accepted_connections('https') == 2 * len(rows)
        assert proxy.command('STATUS', 'status')['route_excluded'] == 1
        assert f'localhost:{port}' not in json.dumps(rows)
        proxy.command('STOP', 'stopped')
        revision = proxy.command('FREEZE', 'frozen')['revision']
    reopened = subprocess.run(
        [product.MAPP, 'proxy', 'reopen', '--project', str(project),
         '--revision', str(revision)], text=True, capture_output=True, timeout=10)
    assert reopened.returncode == 0 and \
           json.loads(reopened.stdout)['rows'] == rows, reopened.stderr
    saved_output = ('\n'.join(proxy.output) + proxy.stderr + reopened.stdout +
                    reopened.stderr).encode('utf-8')
    project_files = list(temp.glob('authority-scope.db*'))
    assert project_files
    for authority in (f'synthetic-secret.invalid:{port}', f'localhost:{port}'):
        encoded = authority.encode('ascii')
        assert encoded not in saved_output
        assert all(encoded not in path.read_bytes() for path in project_files)
    print('H2_AUTHORITY_SCOPE_DENIED_PASS',
          [row['client_stream_id'] for row in rows], flush=True)

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-response-edit', 'inspection_origin_valid') as owned_response:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    scope = product.private_scope_file(temp, (
        f'pause-text intercept response include localhost {owned_response.port("https")} '
        '/ok GET 200 text/plain',
    ))
    edited_response = b'edited-h2-response\x00\xff'
    with product.ProductProxy(temp / 'response-edit.db', token, owned_response,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate'], scope_file=scope) as proxy:
        proxy.command('INTERCEPT ON', 'intercept-action')
        def review_get_response(_peer):
            queued = product.wait_for_intercepts(proxy, 1)['queued'][0]
            assert (queued['phase'], queued['client_stream_id'], queued['status']) == (
                'response', 1, 200), queued
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                rows = proxy.command('HISTORY', 'history')['rows']
                if len(rows) == 2 and rows[1]['outcome'] == 'complete':
                    break
                time.sleep(0.02)
            assert len(rows) == 2 and rows[1]['outcome'] == 'complete', rows
            assert rows[0]['received_response']['status'] == 200 and \
                   rows[0]['delivered_response'] is None, rows[0]
            viewed = proxy.command(f'INTERCEPT VIEW {queued["id"]} 1', 'intercept-view')
            assert viewed['source_kind'] == 'parsed-normalized', viewed
            edited = proxy.command(f'INTERCEPT EDIT {queued["id"]} 1 STATUS 202',
                                   'intercept-edit')
            assert edited['revision'] == 2, edited
            edited = proxy.command(
                f'INTERCEPT EDIT {queued["id"]} 2 HEADER X-Fixture-ID '
                f'{base64.b64encode(b"reviewed-response").decode()}', 'intercept-edit')
            assert edited['revision'] == 3, edited
            prepared = proxy.command(f'INTERCEPT PREPARE {queued["id"]} 3',
                                     'intercept-edit')
            assert prepared['revision'] == 3, prepared
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                changed = proxy.command(f'INTERCEPT VIEW {queued["id"]} 3',
                                        'intercept-view')
                if changed['body_ready']:
                    break
                time.sleep(0.02)
            assert changed['body_ready'] and \
                   base64.b64decode(changed['source_body_b64']) == b'OK', changed
            edited = proxy.command(
                f'INTERCEPT EDIT {queued["id"]} 3 BODY '
                f'{base64.b64encode(edited_response).decode()}', 'intercept-edit')
            assert edited['revision'] == 4 and edited['body_ready'], edited
            assert proxy.command(f'INTERCEPT FORWARD {queued["id"]}',
                                 'intercept-action')['affected'] == 1
        with client(proxy, owned_response.port('https'), token,
                    temp / 'public-ca.crt', review_get_response,
                    {1: '202', 3: '200'}) as (peer_rows, peer_output):
            assert peer_rows[0][3:] == [str(len(edited_response)),
                                        digest(edited_response)], peer_output
            assert peer_rows[1][3:] == ['4', digest(b'\x00\xffOK')], peer_output
            rows = history(proxy, 2)
        assert rows[0]['received_response']['status'] == 200
        assert rows[0]['delivered_response']['status'] == 202
        assert rows[0]['received_response']['body']['observed_bytes'] == 2
        assert rows[0]['delivered_response']['body']['observed_bytes'] == len(edited_response)
        delivered_fields = {field['name'].lower(): field['value'] for field in
                            rows[0]['delivered_response']['headers']}
        assert delivered_fields['x-fixture-id'] == 'reviewed-response'
        assert rows[1]['received_response']['status'] == 200 and \
               rows[1]['delivered_response']['status'] == 200
        proxy.command('STOP', 'stopped')
        print('H2_RESPONSE_INTERCEPT_PASS',
              [(row['client_stream_id'], row['delivered_response']['status'])
               for row in rows], flush=True)

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-drop', 'inspection_origin_valid') as owned_drop:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    scope = product.private_scope_file(temp, (
        f'pause-post intercept request include localhost {owned_drop.port("https")} '
        '/binary POST * *',
    ))
    with product.ProductProxy(temp / 'drop.db', token, owned_drop,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate'], scope_file=scope) as proxy:
        proxy.command('INTERCEPT ON', 'intercept-action')
        def drop_post(_peer):
            queued = product.wait_for_intercepts(proxy, 1)['queued'][0]
            assert queued['client_stream_id'] == 3 and queued['phase'] == 'request'
            assert proxy.command(f'INTERCEPT DROP {queued["id"]}',
                                 'intercept-action')['affected'] == 1
        with client(proxy, owned_drop.port('https'), token,
                    temp / 'public-ca.crt', drop_post,
                    expected_reset=(3,), mode='client-drop') as (peer_rows, _):
            assert peer_rows[0][3:] == ['2', digest(b'OK')]
            rows = outcomes(proxy, ['complete', 'dropped'])
        assert rows[1]['transmitted_request'] is None and \
               rows[1]['origin_protocol'] == 'unknown'
        assert [entry.request_line for entry in owned_drop.transcript.snapshot()] == [
            b'GET /ok HTTP/1.1\r\n']
        proxy.command('INTERCEPT ON', 'intercept-action')
        def turn_off(_peer):
            queued = product.wait_for_intercepts(proxy, 1)['queued'][0]
            assert queued['client_stream_id'] == 3
            assert proxy.command('INTERCEPT OFF', 'intercept-action')['affected'] == 1
        with client(proxy, owned_drop.port('https'), token,
                    temp / 'public-ca.crt', turn_off,
                    expected_reset=(3,), mode='client-drop') as (peer_rows, _):
            assert peer_rows[0][3:] == ['2', digest(b'OK')]
            rows = outcomes(proxy, ['complete', 'dropped', 'complete', 'dropped'])
        assert proxy.command('INTERCEPT LIST', 'intercept')['queued'] == []
        assert [entry.request_line for entry in owned_drop.transcript.snapshot()] == [
            b'GET /ok HTTP/1.1\r\n'] * 2
        proxy.command('STOP', 'stopped')
        print('H2_DROP_OFF_PASS', [row['outcome'] for row in rows], flush=True)

with product.product_directory() as temp, product.fixture.OriginFixture(
        'portable-h2-client-controls', 'inspection_origin_valid') as owned_controls:
    token = temp / 'token.txt'
    token.write_text(product.TOKEN, encoding='ascii')
    product.secure_token_file(token)
    scope = product.private_scope_file(temp, (
        f'pause-get intercept request include localhost {owned_controls.port("https")} '
        '/ok GET * *',
    ))
    with product.ProductProxy(temp / 'client-controls.db', token, owned_controls,
                              temp / 'ca', temp / 'public-ca.crt',
                              roles['trust_certificate'], scope_file=scope) as proxy:
        proxy.command('INTERCEPT ON', 'intercept-action')
        def client_reset(peer):
            queued = product.wait_for_intercepts(proxy, 1)['queued'][0]
            assert queued['client_stream_id'] == 1 and queued['phase'] == 'request'
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                rows = proxy.command('HISTORY', 'history')['rows']
                if len(rows) == 2 and rows[1]['outcome'] == 'complete':
                    break
                time.sleep(0.02)
            assert len(rows) == 2 and rows[1]['outcome'] == 'complete', rows
            assert rows[0]['transmitted_request'] is None
            peer.stdin.write('RST 1\n')
            peer.stdin.flush()
        with client(proxy, owned_controls.port('https'), token,
                    temp / 'public-ca.crt', client_reset,
                    expected_status={3: '200'}, expected_reset=(1,),
                    mode='client-rst') as (peer_rows, output):
            assert peer_rows[0][3:] == ['4', digest(b'\x00\xffOK')], output
            rows = outcomes(proxy, ['cancelled', 'complete'])
            assert proxy.command('INTERCEPT LIST', 'intercept')['queued'] == []
        assert [entry.request_line for entry in owned_controls.transcript.snapshot()] == [
            b'POST /binary HTTP/1.1\r\n']
        def client_goaway(peer):
            queued = product.wait_for_intercepts(proxy, 1)['queued'][0]
            assert queued['client_stream_id'] == 1
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                rows = proxy.command('HISTORY', 'history')['rows']
                if len(rows) == 4 and rows[3]['outcome'] == 'complete':
                    break
                time.sleep(0.02)
            assert len(rows) == 4 and rows[3]['outcome'] == 'complete', rows
            peer.stdin.write('GOAWAY\n')
            peer.stdin.flush()
            assert proxy.command(f'INTERCEPT FORWARD {queued["id"]}',
                                 'intercept-action')['affected'] == 1
        with client(proxy, owned_controls.port('https'), token,
                    temp / 'public-ca.crt', client_goaway,
                    mode='client-goaway') as (peer_rows, output):
            assert peer_rows[0][3:] == ['2', digest(b'OK')], output
            assert peer_rows[1][3:] == ['4', digest(b'\x00\xffOK')], output
            rows = outcomes(proxy, ['cancelled', 'complete', 'complete', 'complete'])
        assert [entry.request_line for entry in owned_controls.transcript.snapshot()] == [
            b'POST /binary HTTP/1.1\r\n', b'POST /binary HTTP/1.1\r\n',
            b'GET /ok HTTP/1.1\r\n']
        proxy.command('STOP', 'stopped')
        print('H2_RST_GOAWAY_PASS', [row['outcome'] for row in rows], flush=True)
