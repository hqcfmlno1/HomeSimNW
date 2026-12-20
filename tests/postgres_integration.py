#!/usr/bin/env python3
"""Kiểm thử PostgreSQL và server thiết bị trong container tạm riêng."""
import os
from pathlib import Path
import select
import socket
import subprocess
import tempfile
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
CONTAINER = 'homesim-test-' + uuid.uuid4().hex[:12]
APP = str(uuid.uuid4())


def docker(*args, input=None):
    return subprocess.run(['docker', *args], input=input, text=True, check=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout.strip()


def request(sock, message):
    sock.sendall((message + '\r\n').encode())
    data = bytearray()
    while not data.endswith(b'\r\n'):
        part = sock.recv(1)
        if not part:
            raise AssertionError(f'Mất kết nối sau {message}')
        data.extend(part)
    return data[:-2].decode()


def start_device(directory, device, ip, port, env):
    process = subprocess.Popen([str(ROOT / 'build/device'), device, ip, str(port)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, env=env,
                               cwd=directory)
    for _ in range(100):
        if process.poll() is not None:
            raise AssertionError(process.stderr.read().decode())
        try:
            conn = socket.create_connection((ip, port), timeout=.2)
            conn.settimeout(3)
            return process, conn
        except OSError:
            time.sleep(.05)
    process.terminate()
    process.wait(timeout=5)
    raise AssertionError('Thiết bị không khởi động')


def stop_device(process, conn):
    conn.close()
    process.terminate()
    process.wait(timeout=5)
    if process.returncode:
        raise AssertionError(process.stderr.read().decode())


def sql(statement):
    return docker('exec', CONTAINER, 'psql', '-v', 'ON_ERROR_STOP=1', '-U', 'postgres',
                  '-d', 'homesim', '-At', '-c', statement)


def test_cli_connections(directory, env):
    port = 45926
    fan, fan_probe = start_device(directory, 'fan-02', '127.0.0.14', port, env)
    try:
        lamp, lamp_probe = start_device(directory, 'lamp-03', '127.0.0.12', port, env)
        try:
            with subprocess.Popen([str(ROOT / 'build/client'), '127.0.0.0', str(port),
                                   str(Path(directory) / 'cli.state')],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, env=env) as client:
                pending_output = bytearray()

                def wait_prompt(prefix):
                    deadline = time.monotonic() + 5
                    while prefix not in pending_output:
                        ready, _, _ = select.select([client.stdout], [], [], max(0, deadline - time.monotonic()))
                        assert ready, pending_output.decode(errors='replace')
                        chunk = os.read(client.stdout.fileno(), 4096)
                        assert chunk, pending_output.decode(errors='replace')
                        pending_output.extend(chunk)
                    end = pending_output.index(prefix) + len(prefix)
                    output = pending_output[:end]
                    del pending_output[:end]
                    return output

                def send(value):
                    client.stdin.write(value.encode())
                    client.stdin.flush()

                def sockets():
                    return {link for path in Path(f'/proc/{client.pid}/fd').iterdir()
                            if (link := os.readlink(path)).startswith('socket:')}

                try:
                    wait_prompt(b'Lua chon: ')
                    assert 'ROOM ' not in (Path(directory) / 'cli.state').read_text()
                    send('2\n2\n1\n')
                    wait_prompt(b'Lua chon: ')
                    first = sockets()
                    assert len(first) == 1
                    send('0\n')
                    wait_prompt(b'Lua chon: ')
                    assert sockets() == first, 'Quay lại menu vẫn phải giữ socket của quạt'
                    send('2\n1\n1\n')
                    wait_prompt(b'Lua chon: ')
                    both = sockets()
                    assert len(both) == 2 and first < both
                    send('0\n2\n2\n')
                    wait_prompt(b'fan-02]\n')
                    wait_prompt(b'Lua chon: ')
                    assert sockets() == both, 'Chọn lại quạt phải dùng socket ban đầu'
                    send('5\n2\n120\n')
                    assert b'1. Tat luc ' in wait_prompt(b'Lua chon: ')
                    send('7\n')
                    wait_prompt(b'So lich can huy ')
                    send('1\n')
                    assert b'Khong co lich dang cho.' in wait_prompt(b'Lua chon: ')
                    send('8\n')
                    wait_prompt(b'Lua chon: ')
                    assert sockets() == both - first, 'Chỉ đóng socket của thiết bị đã chọn'
                    send('2\n2\n')
                    assert b'Mat khau' not in wait_prompt(b'Lua chon: ')
                    assert len(sockets()) == 2
                    send('0\n0\n')
                    assert client.wait(timeout=5) == 0
                finally:
                    if client.poll() is None:
                        client.terminate()
                        client.wait(timeout=5)
        finally:
            stop_device(lamp, lamp_probe)
    finally:
        stop_device(fan, fan_probe)


def run_tests():
    port = docker('port', CONTAINER, '5432').rsplit(':', 1)[1]
    env = dict(os.environ,
               HOMESIM_DATABASE_URL=f'postgresql://postgres:test@127.0.0.1:{port}/homesim')
    env.pop('HOMESIM_PASSWORD', None)
    with tempfile.TemporaryDirectory(prefix='homesim-test-') as directory:
        process, conn = start_device(directory, 'fan-01', '127.0.0.13', 45923, env)
        try:
            for message, expected in (
                ('POWE ON', '400 UNKNOWN_COMMAND'),
                ('MODE COOL', '400 UNKNOWN_COMMAND'),
                ('POWER', '400 INVALID_SYNTAX'),
                ('POWER ON EXTRA EXTRA EXTRA EXTRA', '400 INVALID_SYNTAX'),
                ('DISCOVER EXTRA', '400 INVALID_SYNTAX'),
                ('LOGS', '400 UNKNOWN_COMMAND'),
                ('DISCONNECT', '400 UNKNOWN_COMMAND'),
            ):
                assert request(conn, message) == expected, message
            assert request(conn, 'POWER ON') == '401 UNAUTHORIZED'
            reply = request(conn, f'CONNECT_PASS {APP} 1')
            assert reply.startswith('200 TOKEN '), reply
            token = reply.split()[2]
            for message in ('POWER ONN', 'STATS SADFSDF 2026', 'STATS DAY 2026-02-30',
                            'SPEED abc', 'SPEED 5', 'TIMER_ADD OFF 0', 'TIMER_CANCEL nope'):
                assert request(conn, message) == '422 INVALID_VALUE', message
            assert request(conn, 'SPEED 1') == '409 DEVICE_OFF'
            assert request(conn, 'SPEED 2') == '409 DEVICE_OFF'
            assert 'STATE OFF 1' in request(conn, 'INFO')
            sql("ALTER TABLE logs ADD CONSTRAINT reject_state_test CHECK (event <> 'STATE_CHANGED')")
            try:
                assert request(conn, 'POWER ON') == '500 STORAGE_FAILED'
                assert 'STATE OFF 1' in request(conn, 'INFO')
                assert sql("SELECT power_on FROM device_state WHERE device_id='fan-01'") == 'f'
            finally:
                sql('ALTER TABLE logs DROP CONSTRAINT reject_state_test')
            assert request(conn, 'POWER ON') == '200 POWER ON'
            assert request(conn, 'POWER ON') == '200 POWER ON'
            assert sql("SELECT count(*) FROM logs WHERE device_id='fan-01' AND event='STATE_CHANGED'") == '1'
            time.sleep(.15)
            assert request(conn, 'SPEED 2') == '200 SPEED 2'
            assert int(sql("SELECT on_time_ms FROM daily_stats WHERE device_id='fan-01'")) >= 100
            assert int(sql("SELECT energy_w_ms/on_time_ms FROM daily_stats WHERE device_id='fan-01'")) == 20
            year = time.gmtime(time.time() + 7 * 3600).tm_year
            stats = request(conn, f'STATS YEAR {year}').split()
            assert stats[:2] == ['200', 'STATS'] and int(stats[2]) >= 100
            assert request(conn, 'TIMER_ADD OFF 60').startswith('200 TIMER ')
            timer_id = sql("SELECT timer_id FROM timers WHERE device_id='fan-01'")
            assert timer_id in request(conn, 'TIMERS')
            with tempfile.TemporaryDirectory(prefix='homesim-lock-') as other_directory:
                duplicate = subprocess.run(
                    [str(ROOT / 'build/device'), 'fan-01', '127.0.0.13', '45925'],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, timeout=5,
                    text=True, cwd=other_directory)
                assert duplicate.returncode != 0 and 'tien trinh khac' in duplicate.stderr
        finally:
            stop_device(process, conn)
        process, conn = start_device(directory, 'fan-01', '127.0.0.13', 45923, env)
        try:
            assert request(conn, f'CONNECT_TOKEN {APP} {token}').startswith('200 INFO ')
            assert 'STATE ON 2' in request(conn, 'INFO')
            assert timer_id in request(conn, 'TIMERS')
            assert 'CANCELLED' in request(conn, f'TIMER_CANCEL {timer_id}')
            assert sql("SELECT count(*) FROM timers WHERE device_id='fan-01'") == '0'
            assert request(conn, f'TIMER_CANCEL {timer_id}') == '404 TIMER_NOT_FOUND'
            assert sql("SELECT count(*) FROM logs WHERE device_id='fan-01' AND event='TIMER_CANCELLED'") == '1'
            pending = [request(conn, 'TIMER_ADD ON 120').split()[2] for _ in range(32)]
            assert len(set(pending)) == 32
            assert request(conn, 'TIMER_ADD ON 120') == '409 TIMER_LIMIT'
            for timer in pending:
                assert 'CANCELLED' in request(conn, f'TIMER_CANCEL {timer}')
            assert request(conn, 'TIMER_ADD OFF 1').startswith('200 TIMER ')
            conn.close()
            time.sleep(1.3)
            conn = socket.create_connection(('127.0.0.13', 45923), timeout=3)
            assert request(conn, f'CONNECT_TOKEN {APP} {token}').startswith('200 INFO ')
            assert 'STATE OFF' in request(conn, 'INFO')
            assert sql("SELECT count(*) FROM logs WHERE device_id='fan-01' AND event='TIMER_EXECUTED'") == '1'
        finally:
            stop_device(process, conn)
        sql(f"UPDATE tokens SET expires_at_ms=1 WHERE device_id='fan-01' AND app_id='{APP}'")
        process, conn = start_device(directory, 'fan-01', '127.0.0.13', 45923, env)
        try:
            assert request(conn, f'CONNECT_TOKEN {APP} {token}') == '401 UNAUTHORIZED'
            assert sql(f"SELECT count(*) FROM tokens WHERE device_id='fan-01' AND app_id='{APP}'") == '0'
            assert request(conn, f'CONNECT_PASS {APP} 1').startswith('200 TOKEN ')
        finally:
            stop_device(process, conn)

        old_state = Path(directory) / 'ac-01.state'
        old_state.write_text('dữ liệu cũ không hợp lệ\n')
        process, conn = start_device(directory, 'ac-01', '127.0.0.16', 45924, env)
        try:
            assert request(conn, f'CONNECT_PASS {APP} 1').startswith('200 TOKEN ')
            assert 'STATE OFF NA COOL 24 0' in request(conn, 'INFO')
            assert old_state.read_text() == 'dữ liệu cũ không hợp lệ\n'
            timer_id = request(conn, 'TIMER_ADD ON 120').split()[2]
            assert timer_id in request(conn, 'TIMERS')
            assert request(conn, 'MODE DRY') == '409 DEVICE_OFF'
            assert request(conn, 'TEMPERATURE 20') == '409 DEVICE_OFF'
            assert request(conn, 'POWER ON') == '200 POWER ON'
            assert request(conn, 'MODE DRY') == '200 MODE DRY'
            assert request(conn, 'TEMPERATURE 20') == '200 TEMP 20'
            year = time.gmtime(time.time() + 7 * 3600).tm_year
            assert int(request(conn, f'STATS YEAR {year}').split()[2]) >= 0
            assert sql("SELECT timer_id FROM timers WHERE device_id='ac-01'") == timer_id
            assert request(conn, 'CHANGE_PASSWORD WrongPass NewPass123') == '403 WRONG_PASSWORD'
            assert request(conn, 'INFO').startswith('200 INFO ')
            assert request(conn, 'CHANGE_PASSWORD 1 1') == '422 INVALID_VALUE'
            assert request(conn, 'CHANGE_PASSWORD 1 HomeSim123') == '200 PASSWORD_CHANGED'
            assert request(conn, 'INFO') == '401 UNAUTHORIZED'
            reply = request(conn, f'CONNECT_PASS {APP} HomeSim123')
            assert reply.startswith('200 TOKEN '), reply
            token = reply.split()[2]
        finally:
            stop_device(process, conn)

        process, conn = start_device(directory, 'ac-01', '127.0.0.16', 45924, env)
        try:
            assert request(conn, f'CONNECT_TOKEN {APP} {token}').startswith('200 INFO ')
            assert request(conn, f'CONNECT_PASS {APP} 1') == '401 UNAUTHORIZED'
            assert request(conn, f'CONNECT_PASS {APP} HomeSim123').startswith('200 TOKEN ')
        finally:
            stop_device(process, conn)

        test_cli_connections(directory, env)

    sql("BEGIN; INSERT INTO devices VALUES ('test-boundary','FAN','Test','127.0.0.50',45001,20,40,60); "
        "INSERT INTO device_state VALUES ('test-boundary',true,1,NULL,NULL,(extract(epoch from timestamptz '2026-01-01 23:30:00+07')*1000)::bigint); "
        "UPDATE device_state SET speed=2,accounted_at_ms=(extract(epoch from timestamptz '2026-01-02 00:30:00+07')*1000)::bigint WHERE device_id='test-boundary'; "
        "DO $$ BEGIN IF (SELECT count(*) FROM daily_stats WHERE device_id='test-boundary' AND on_time_ms=1800000 AND energy_w_ms=36000000) <> 2 THEN RAISE EXCEPTION 'midnight split incorrect'; END IF; END $$; ROLLBACK;")


def main():
    try:
        docker('run', '--rm', '-d', '--name', CONTAINER, '-e', 'POSTGRES_PASSWORD=test',
               '-e', 'POSTGRES_DB=homesim', '-p', '127.0.0.1::5432', 'postgres:16')
        for _ in range(120):
            result = subprocess.run(['docker', 'exec', CONTAINER, 'pg_isready', '-h', '127.0.0.1', '-U', 'postgres', '-d', 'homesim'],
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if result.returncode == 0:
                break
            time.sleep(.5)
        else:
            raise AssertionError('PostgreSQL không sẵn sàng')
        docker('exec', '-i', CONTAINER, 'psql', '-v', 'ON_ERROR_STOP=1', '-U', 'postgres',
               '-d', 'homesim', input=(ROOT / 'sql/schema.sql').read_text())
        run_tests()
        print('PASS: giao thức, kết nối CLI, xác thực, hẹn giờ, thống kê và lưu trữ PostgreSQL')
    finally:
        subprocess.run(['docker', 'rm', '-f', CONTAINER], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False)


if __name__ == '__main__':
    main()
