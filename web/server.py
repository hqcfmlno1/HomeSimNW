"""Local HomeSim dashboard and TCP test client."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import threading
import time
import uuid

WEB = Path(__file__).resolve().parent
ROOT = WEB.parent
DATA = Path(os.environ.get("HOMESIM_WEB_DATA_DIR", ROOT / "data" / "web"))
DB_CONTAINER = os.environ.get("HOMESIM_DB_CONTAINER", "homesim-web-postgres")
FRAMING = b"\r\n"
APP_ID = str(uuid.uuid4())
DEVICE_PREFIXES = {"LAMP": "lamp", "FAN": "fan", "AIR_CONDITIONER": "ac"}
DEVICES = (
    ("lamp-01", "Đèn 01", "LAMP", 10),
    ("lamp-02", "Đèn 02", "LAMP", 11),
    ("lamp-03", "Đèn 03", "LAMP", 12),
    ("fan-01", "Quạt 01", "FAN", 13),
    ("fan-02", "Quạt 02", "FAN", 14),
    ("fan-03", "Quạt 03", "FAN", 15),
    ("ac-01", "Điều hòa 01", "AIR_CONDITIONER", 16),
)
STATIC = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/monitor": ("monitor.html", "text/html; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
    "/monitor.js": ("monitor.js", "text/javascript; charset=utf-8"),
}
TELEMETRY_QUERY = """
SELECT coalesce(json_agg(row_to_json(reading)), '[]'::json)
FROM (
    SELECT s.device_id, s.power_on, s.speed, s.ac_mode, s.temperature_c,
           CASE WHEN NOT s.power_on THEN 0 WHEN d.device_type = 'LAMP' THEN d.watts_1
                WHEN s.speed = 1 OR s.ac_mode = 'COOL' THEN d.watts_1
                WHEN s.speed = 2 OR s.ac_mode = 'HEAT' THEN d.watts_2
                ELSE d.watts_3 END AS watts,
           (SELECT count(*) FROM timers t
            WHERE t.device_id = s.device_id AND t.status = 'PENDING') AS pending
    FROM device_state s JOIN devices d USING (device_id)
) AS reading;
"""
CATALOG_QUERY = """
SELECT coalesce(json_agg(row_to_json(device)), '[]'::json)
FROM (
    SELECT device_id, product_name, device_type, host(bind_ip) AS ip
    FROM devices
    WHERE bind_ip BETWEEN inet '127.0.0.17' AND inet '127.0.0.254'
    ORDER BY bind_ip
) AS device;
"""


def postgres_json(query):
    result = subprocess.run(
        ["docker", "exec", DB_CONTAINER, "psql", "-X", "-A", "-t",
         "-v", "ON_ERROR_STOP=1", "-U", "homesim", "-d", "homesim", "-c", query],
        capture_output=True, text=True, timeout=2,
    )
    if result.returncode:
        raise RuntimeError("Không đọc được dữ liệu thiết bị từ PostgreSQL.")
    return json.loads(result.stdout)


class Device:
    def __init__(self, device_id, name, kind, host, port, env, custom=False):
        self.id, self.name, self.kind = device_id, name, kind
        self.host, self.ip, self.port = host, f"127.0.0.{host}", port
        self.env = env
        self.custom = custom
        self.log = DATA / f"{device_id}.log"
        self.lock = threading.Lock()
        self.process = None
        self.sock = None
        self.reader = None
        self.authenticated = False
        self.token = None

    def online(self):
        return self.process is not None and self.process.poll() is None

    def describe(self):
        return {
            "id": self.id, "name": self.name, "kind": self.kind,
            "endpoint": f"{self.ip}:{self.port}", "online": self.online(),
            "connected": self.sock is not None, "authenticated": self.authenticated,
            "hasToken": self.token is not None,
        }

    def start(self):
        if self.online():
            return "Server đang chạy."
        self.log.parent.mkdir(parents=True, exist_ok=True)
        command = [str(ROOT / "build" / "device"), self.id, self.ip, str(self.port)]
        if self.custom:
            command.extend((self.kind, self.name))
        with self.log.open("wb") as log:
            self.process = subprocess.Popen(
                command,
                env=self.env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
            )
        deadline = time.monotonic() + 5
        while self.online() and time.monotonic() < deadline:
            if " listening on " in self.log.read_text(errors="replace"):
                return "Đã khởi động server."
            time.sleep(0.04)
        self.stop(crash=False)
        detail = self.log.read_text(errors="replace").strip()
        raise RuntimeError(detail or "Server chưa sẵn sàng sau 5 giây.")

    def stop(self, crash=True):
        if not self.online():
            return "Server đã dừng."
        if crash:
            self.process.kill()
        else:
            self.process.terminate()
        try:
            self.process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        return "Đã dừng server."

    def disconnect(self):
        if self.reader is not None:
            self.reader.close()
        if self.sock is not None:
            self.sock.close()
        self.reader = self.sock = None
        self.authenticated = False

    @staticmethod
    def send(sock, reader, request):
        sock.sendall(request.encode() + FRAMING)
        lines = []
        remaining = 65536
        while remaining:
            line = reader.readline(remaining)
            if not line:
                raise OSError("Server đã đóng kết nối.")
            lines.append(line)
            if line.endswith(FRAMING):
                reply = b"".join(lines)[:-2].decode("utf-8", errors="replace")
                if re.match(r"^[0-9]{3} ", reply):
                    return reply
                raise OSError("Phản hồi HomeSim không hợp lệ.")
            remaining -= len(line)
        raise OSError("Phản hồi vượt quá 64 KiB.")

    def discover(self):
        try:
            with socket.create_connection((self.ip, self.port), timeout=0.7) as sock:
                with sock.makefile("rb") as reader:
                    return self.send(sock, reader, "DISCOVER")
        except OSError:
            return None

    def exchange(self, request):
        fields = request.split()
        command = fields[0] if fields else ""
        displayed = request
        if command in {"CONNECT_PASS", "CONNECT_TOKEN", "CHANGE_PASSWORD"}:
            displayed = command + " [đã ẩn thông tin xác thực]"
        try:
            if self.sock is None:
                self.sock = socket.create_connection((self.ip, self.port), timeout=2)
                self.reader = self.sock.makefile("rb")
            reply = self.send(self.sock, self.reader, request)
        except OSError as exc:
            self.disconnect()
            return {"request": displayed, "transportError": str(exc)}

        code = int(reply[:3])
        if reply.startswith("200 TOKEN "):
            _, _, token, expiry = reply.split("\n", 1)[0].split()
            if len(fields) > 1 and fields[1].lower() == APP_ID:
                self.token = token
            self.authenticated = True
            reply = reply.replace(token, "<token>", 1)
        elif command == "CONNECT_TOKEN" and code == 200:
            self.authenticated = True
        elif code == 401:
            self.authenticated = False
            if command == "CONNECT_TOKEN":
                self.token = None
        elif command == "CHANGE_PASSWORD" and code == 200:
            self.authenticated = False
            self.token = None
        return {"request": displayed, "reply": reply, "code": code}

    def action(self, action, payload):
        if action == "disconnect":
            self.disconnect()
            return {"message": "Đã đóng kết nối TCP."}
        if action == "login":
            password = payload.get("password")
            if not isinstance(password, str) or not password or any(c.isspace() for c in password):
                raise ValueError("Nhập mật khẩu thiết bị, không chứa khoảng trắng.")
            request = f"CONNECT_PASS {APP_ID} {password}"
        elif action == "token":
            if self.token is None:
                raise ValueError("Chưa có token đã lưu. Hãy đăng nhập bằng mật khẩu.")
            request = f"CONNECT_TOKEN {APP_ID} {self.token}"
        elif action == "request":
            request = payload.get("command")
        else:
            raise ValueError("Thao tác không hợp lệ.")

        if (not isinstance(request, str) or any(c in request for c in "\r\n\0")
                or len(request.encode()) > 1024):
            raise ValueError("Nhập một request tối đa 1024 byte, không chứa ký tự xuống dòng hoặc NUL.")
        return self.exchange(request)


class Handler(BaseHTTPRequestHandler):
    def log_request(self, code="-", size="-"):
        if self.path not in {"/api/devices", "/api/monitor"} or code != 200:
            super().log_request(code, size)

    def local_host(self):
        port = self.server.server_port
        return self.headers.get("Host") in {
            f"127.0.0.1:{port}", f"localhost:{port}", "127.0.0.1", "localhost",
        }

    def respond(self, body, content_type, status=200):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def send_json(self, data, status=200):
        self.respond(json.dumps(data, ensure_ascii=False).encode(), "application/json", status)

    def do_GET(self):
        if not self.local_host():
            self.send_error(403)
        elif self.path == "/api/devices":
            self.send_json([device.describe() for device in list(self.server.devices.values())])
        elif self.path == "/api/monitor":
            self.monitor()
        elif self.path in STATIC:
            name, content_type = STATIC[self.path]
            self.respond((WEB / name).read_bytes(), content_type)
        else:
            self.send_error(404)

    def monitor(self):
        readings, error = {}, None
        try:
            readings = {row["device_id"]: row for row in postgres_json(TELEMETRY_QUERY)}
        except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired):
            error = "Không đọc được thông số từ PostgreSQL."
        self.send_json({
            "readAt": int(time.time() * 1000),
            "error": error,
            "devices": [{
                "id": device.id, "name": device.name, "kind": device.kind,
                "endpoint": f"{device.ip}:{device.port}", "online": device.online(),
                "reading": readings.get(device.id),
            } for device in list(self.server.devices.values())],
        })

    def add_device(self, payload):
        name, kind = payload.get("name"), payload.get("kind")
        if not isinstance(kind, str) or kind not in DEVICE_PREFIXES:
            raise ValueError("Chọn loại thiết bị.")
        if not isinstance(name, str) or not name.strip() or not name.isprintable() or len(name) > 60:
            raise ValueError("Nhập tên thiết bị từ 1 đến 60 ký tự in được.")
        with self.server.catalog_lock:
            devices = self.server.devices
            occupied = {device.host for device in devices.values()}
            host = next((number for number in range(17, 255) if number not in occupied), None)
            if host is None:
                raise ValueError("Đã dùng hết địa chỉ thiết bị dành cho bản web.")
            prefix = DEVICE_PREFIXES[kind]
            index = 1
            while (device_id := f"{prefix}-{index:02d}") in devices:
                index += 1
            device = Device(device_id, name.strip(), kind, host,
                            self.server.device_port, self.server.device_env, custom=True)
            device.start()
            devices[device_id] = device
            return device.describe()

    def do_POST(self):
        if not self.local_host() or self.headers.get("Origin") not in {
            None, f"http://{self.headers.get('Host')}",
        }:
            self.send_error(403)
            return
        if self.headers.get_content_type() != "application/json":
            self.send_error(415)
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 4096:
                raise ValueError("Request HTTP vượt giới hạn.")
            payload = json.loads(self.rfile.read(length))
            if not isinstance(payload, dict):
                raise ValueError("Request HTTP phải là một đối tượng JSON.")
            if self.path == "/api/monitor/devices":
                self.send_json({"device": self.add_device(payload)}, 201)
                return
            if self.path == "/api/scan":
                devices = list(self.server.devices.values())
                with ThreadPoolExecutor(max_workers=min(16, len(devices))) as executor:
                    replies = list(executor.map(Device.discover, devices))
                self.send_json([
                    {"id": device.id, "reply": reply}
                    for device, reply in zip(devices, replies)
                ])
                return
            if self.path not in {"/api/device", "/api/monitor/action"}:
                self.send_error(404)
                return
            device_id, action = payload.get("id"), payload.get("action")
            if not isinstance(device_id, str) or device_id not in self.server.devices:
                raise ValueError("Thiết bị không hợp lệ.")
            device = self.server.devices[device_id]
            with device.lock:
                if self.path == "/api/monitor/action":
                    if action == "start":
                        result = {"message": device.start()}
                    elif action == "stop":
                        result = {"message": device.stop()}
                    else:
                        raise ValueError("Thao tác mô phỏng không hợp lệ.")
                else:
                    result = device.action(action, payload)
                    result["device"] = device.describe()
            self.send_json(result)
        except ValueError as exc:
            self.send_json({"error": str(exc)}, 400)
        except (OSError, RuntimeError) as exc:
            self.send_json({"error": str(exc)}, 503)


def interrupt(_signal, _frame):
    raise KeyboardInterrupt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--device-port", type=int, default=45002)
    parser.add_argument("--db-port", type=int, default=55433)
    args = parser.parse_args()
    env = dict(os.environ, HOMESIM_DATABASE_URL=(
        f"postgresql://homesim:homesim@127.0.0.1:{args.db_port}/homesim"
    ))
    devices = {config[0]: Device(*config, args.device_port, env) for config in DEVICES}
    for row in postgres_json(CATALOG_QUERY):
        device_id = row["device_id"]
        if device_id not in devices:
            host = int(row["ip"].rsplit(".", 1)[1])
            devices[device_id] = Device(device_id, row["product_name"], row["device_type"],
                                        host, args.device_port, env, custom=True)
    signal.signal(signal.SIGTERM, interrupt)
    with ThreadingHTTPServer(("127.0.0.1", args.port), Handler) as http:
        http.devices = devices
        http.device_port = args.device_port
        http.device_env = env
        http.catalog_lock = threading.Lock()
        try:
            with ThreadPoolExecutor(max_workers=min(16, len(devices))) as executor:
                pending = {executor.submit(device.start): device for device in devices.values()}
                for future, device in pending.items():
                    try:
                        future.result()
                    except (OSError, RuntimeError) as exc:
                        print(f"{device.id}: {exc}", flush=True)
            print(f"HomeSim: http://127.0.0.1:{http.server_port}", flush=True)
            http.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            with http.catalog_lock:
                for device in devices.values():
                    with device.lock:
                        device.disconnect()
                        device.stop(crash=False)


if __name__ == "__main__":
    main()
