"""Pair devices and serve candidate Korean wake-word models."""

import argparse
import asyncio
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import secrets
import sqlite3
import ssl
from threading import BoundedSemaphore
import time

from ko_wake_generator import generate, preview_audio, validate_name


SCHEMA = """
CREATE TABLE IF NOT EXISTS pairing (
    id INTEGER PRIMARY KEY CHECK (id = 1), code TEXT NOT NULL,
    expires INTEGER NOT NULL, remaining INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS devices (token TEXT PRIMARY KEY, created INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS jobs (
    id TEXT PRIMARY KEY, device TEXT NOT NULL, name TEXT NOT NULL, state TEXT NOT NULL,
    created INTEGER NOT NULL, phrase TEXT, model BLOB, report TEXT
);
"""
CLIENT_SOCKET_TIMEOUT = 15


def digest(value):
    return hashlib.sha256(value.encode()).hexdigest()


class Store:
    def __init__(self, directory):
        directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        self.path = directory / "wake.sqlite3"
        with closing(self.connect()) as db, db:
            db.executescript(SCHEMA)

    def connect(self):
        return sqlite3.connect(self.path, timeout=8)

    def issue_code(self):
        code = f"{secrets.randbelow(100_000_000):08d}"
        with closing(self.connect()) as db, db:
            db.execute("INSERT OR REPLACE INTO pairing VALUES (1, ?, ?, 8)",
                       (digest(code), int(time.time()) + 300))
        return code

    def pair(self, code):
        if len(code) != 8 or not code.isascii() or not code.isdigit():
            return None
        with closing(self.connect()) as db, db:
            db.execute("BEGIN IMMEDIATE")
            row = db.execute("SELECT code, expires, remaining FROM pairing WHERE id=1").fetchone()
            if row is None or row[1] < time.time() or row[2] <= 0:
                return None
            if not secrets.compare_digest(row[0], digest(code)):
                db.execute("UPDATE pairing SET remaining=remaining-1 WHERE id=1")
                return None
            token = secrets.token_urlsafe(32)
            db.execute("INSERT INTO devices VALUES (?, ?)", (digest(token), int(time.time())))
            db.execute("DELETE FROM pairing WHERE id=1")
            return token

    def authorized(self, value):
        if not value.startswith("Bearer ") or len(value) > 80:
            return None
        token = digest(value.removeprefix("Bearer "))
        with closing(self.connect()) as db:
            return token if db.execute("SELECT 1 FROM devices WHERE token=?", (token,)).fetchone() else None

    def create_job(self, device, name):
        now = int(time.time())
        with closing(self.connect()) as db, db:
            db.execute("BEGIN IMMEDIATE")
            existing = db.execute(
                "SELECT id, state FROM jobs WHERE device=? AND name=? AND state IN ('running', 'ready') "
                "ORDER BY created DESC LIMIT 1", (device, name),
            ).fetchone()
            if existing:
                return existing[0], existing[1], False
            active = db.execute("SELECT 1 FROM jobs WHERE state='running'").fetchone()
            if active:
                return None
            job = secrets.token_hex(16)
            db.execute("INSERT INTO jobs (id, device, name, state, created) VALUES (?, ?, ?, 'running', ?)",
                       (job, device, name, now))
            return job, "running", True

    def run_job(self, job, name):
        try:
            phrase, model, metrics = asyncio.run(generate(name))
            state, report = "ready", json.dumps(metrics)
        except Exception as error:
            print(f"Wake model job {job} failed: {str(error)[:280]}", flush=True)
            state, phrase, model, report = "failed", None, None, None
        with closing(self.connect()) as db, db:
            db.execute("UPDATE jobs SET state=?, phrase=?, model=?, report=? WHERE id=?",
                       (state, phrase, model, report, job))

    def get_job(self, device, job):
        with closing(self.connect()) as db:
            return db.execute("SELECT state, phrase, model FROM jobs WHERE id=? AND device=?",
                              (job, device)).fetchone()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, _format, *args):
        pass

    def respond(self, status, value, content_type="application/json"):
        data = value if isinstance(value, bytes) else json.dumps(value, ensure_ascii=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def read_object(self):
        length = int(self.headers.get("Content-Length", 0))
        if not 0 < length <= 1024:
            raise ValueError("invalid request length")
        value = json.loads(self.rfile.read(length))
        if not isinstance(value, dict):
            raise ValueError("expected an object")
        return value

    def require_device(self):
        device = self.server.store.authorized(self.headers.get("Authorization", ""))
        if device is None:
            self.respond(401, {"error": "pairing_required"})
        return device

    def do_POST(self):
        try:
            if self.path == "/v1/pair":
                code = self.read_object().get("code")
                token = self.server.store.pair(code) if isinstance(code, str) else None
                self.respond(200 if token else 401, {"token": token} if token else {"error": "invalid_pairing_code"})
                return
            if self.path != "/v1/jobs":
                self.respond(404, {"error": "not_found"})
                return
            device = self.require_device()
            if device is None:
                return
            name = self.read_object().get("name")
            if not isinstance(name, str):
                raise ValueError("expected a name")
            name = validate_name(name)
            job = self.server.store.create_job(device, name)
            if job is None:
                self.respond(429, {"error": "trainer_busy"})
                return
            job_id, state, new = job
            if new:
                self.server.worker.submit(self.server.store.run_job, job_id, name)
            print(f"Wake model submit accepted: {state}; {'new job' if new else 'existing job'}", flush=True)
            self.respond(202 if state == "running" else 200, {"id": job_id, "state": state})
        except (TypeError, ValueError) as error:
            self.respond(400, {"error": str(error)})

    def do_GET(self):
        if self.path == "/health":
            self.respond(200, {"service": "xiaozhi-ko-wake", "format": "KWT2"})
            return
        parts = self.path.split("/")
        if parts[:3] != ["", "v1", "jobs"] or len(parts) not in (4, 5):
            self.respond(404, {"error": "not_found"})
            return
        if len(parts) == 5 and parts[4] not in ("model", "preview"):
            self.respond(404, {"error": "not_found"})
            return
        device = self.require_device()
        if device is None:
            return
        job = self.server.store.get_job(device, parts[3])
        if not job:
            self.respond(404, {"error": "not_found"})
            return
        state, phrase, model = job
        if len(parts) == 5 and parts[4] == "preview":
            if state != "ready":
                self.respond(409, {"error": "model_unavailable"})
                return
            try:
                audio = asyncio.run(preview_audio(phrase))
                if len(audio) > 32768:
                    raise ValueError("Preview audio is too large")
            except (OSError, ValueError):
                self.respond(503, {"error": "preview_unavailable"})
                return
            self.respond(200, audio, "audio/mpeg")
            return
        if len(parts) == 5:
            if state == "ready":
                self.respond(200, model, "application/octet-stream")
            else:
                self.respond(409, {"error": "model_unavailable"})
            return
        self.respond(200, {"state": state, "phrase": phrase})


class WakeModelServer(ThreadingHTTPServer):
    def __init__(self, *args, **kwargs):
        self.connections = BoundedSemaphore(12)
        super().__init__(*args, **kwargs)

    def get_request(self):
        connection, address = super().get_request()
        connection.settimeout(CLIENT_SOCKET_TIMEOUT)
        return connection, address

    def process_request(self, request, client_address):
        if not self.connections.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except Exception:
            self.connections.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            if isinstance(request, ssl.SSLSocket):
                try:
                    request.do_handshake()
                except (ssl.SSLError, TimeoutError, ConnectionError) as error:
                    print(f"Wake API TLS handshake failed: {getattr(error, 'reason', None) or type(error).__name__}",
                          flush=True)
                    self.shutdown_request(request)
                    return
            super().process_request_thread(request, client_address)
        finally:
            self.connections.release()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--state-dir", type=Path, required=True)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("pair-code")
    serve = commands.add_parser("serve")
    serve.add_argument("--bind", default="127.0.0.1")
    serve.add_argument("--port", type=int, default=18765)
    serve.add_argument("--cert")
    serve.add_argument("--key")
    args = parser.parse_args()
    os.umask(0o077)
    store = Store(args.state_dir)
    if args.command == "pair-code":
        print(store.issue_code(), flush=True)
        return
    if bool(args.cert) != bool(args.key) or (args.bind != "127.0.0.1" and not args.cert):
        parser.error("A public bind requires a TLS certificate and key.")
    with closing(store.connect()) as db, db:
        db.execute("UPDATE jobs SET state='failed' WHERE state='running'")
    with WakeModelServer((args.bind, args.port), Handler) as server, ThreadPoolExecutor(max_workers=1) as worker:
        server.store, server.worker = store, worker
        if args.cert:
            tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            tls.load_cert_chain(args.cert, args.key)
            server.socket = tls.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
        server.serve_forever()


if __name__ == "__main__":
    main()
