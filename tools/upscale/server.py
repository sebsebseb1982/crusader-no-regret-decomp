"""The live dashboard: dashboard.html, a small JSON API over the Upscaler, and
the work directory's pictures."""

from __future__ import annotations

import json
import mimetypes
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlparse

HERE = Path(__file__).resolve().parent


def serve(upscaler, host: str, port: int) -> ThreadingHTTPServer:
    work = upscaler.work.resolve()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):  # quiet
            pass

        def send_json(self, obj, code: int = 200) -> None:
            body = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def send_file(self, path: Path, cache: bool) -> None:
            data = path.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", mimetypes.guess_type(path.name)[0] or "application/octet-stream")
            self.send_header("Cache-Control", "max-age=3600" if cache else "no-store")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self) -> None:
            url = urlparse(self.path)
            q = {k: v[0] for k, v in parse_qs(url.query).items()}
            try:
                if url.path in ("/", "/index.html"):
                    return self.send_file(HERE / "dashboard.html", cache=False)
                if url.path == "/api/summary":
                    return self.send_json(upscaler.summary())
                if url.path == "/api/jobs":
                    return self.send_json(upscaler.job_list(q.get("status") or None, q.get("q") or None,
                                                            int(q.get("offset", 0)), int(q.get("limit", 60))))
                if url.path.startswith("/api/job/"):
                    detail = upscaler.job_detail(unquote(url.path[len("/api/job/"):]))
                    return self.send_json(detail) if detail else self.send_json({"error": "no such job"}, 404)
                if url.path.startswith("/files/"):
                    path = (work / unquote(url.path[len("/files/"):])).resolve()
                    if work not in path.parents or not path.is_file():
                        return self.send_json({"error": "not found"}, 404)
                    # A job's pictures change when it is done again: the page adds ?v=.
                    return self.send_file(path, cache="v" in q)
                self.send_json({"error": "not found"}, 404)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def do_POST(self) -> None:
            url = urlparse(self.path)
            if url.path == "/api/pause":
                upscaler.paused.set()
                return self.send_json({"ok": True})
            if url.path == "/api/resume":
                upscaler.paused.clear()
                return self.send_json({"ok": True})
            if url.path.startswith("/api/retry/"):
                return self.send_json({"ok": upscaler.retry(unquote(url.path[len("/api/retry/"):]))})
            self.send_json({"error": "not found"}, 404)

    httpd = ThreadingHTTPServer((host, port), Handler)
    httpd.daemon_threads = True
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    return httpd
