"""Local mock of the OpenAI Responses API for Codex spikes.

Codex is pointed at this server through a synthetic CODEX_HOME whose model
provider uses `wire_api = "responses"` and `env_key = "ACCESS_TOKEN"`. No real
provider or credential is involved.

Each request is recorded with its path, whether the Authorization header equals
the synthetic token (never any other value), the tool names offered, and the
full request text so tests can search it for canary words. Replies are
scripted: `script` is a list of steps consumed one per request:

  {"say": "text"}                         final assistant message
  {"shell": "command"}                    one shell tool call
  {"fn": name, "args": {...}}             any function call
  {"fn": name, "namespace": ns, ...}      a function inside a tool namespace (MCP tools)
  {"error": 500}                          HTTP error status instead of a stream

When the script is empty the server answers with a final message "done".
"""

from __future__ import annotations

import http.server
import json
import threading


class MockResponses:
    def __init__(self, synthetic_token: str):
        self.token = synthetic_token
        self.requests: list[dict] = []
        self.script: list[dict] = []
        self.lock = threading.Lock()
        mock = self

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def do_GET(self):
                mock._record(self, None)
                body = json.dumps({"object": "list", "data": [
                    {"id": "mock-model", "object": "model"}]}).encode()
                self.send_response(200)
                self.send_header("content-type", "application/json")
                self.send_header("content-length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_POST(self):
                n = int(self.headers.get("content-length") or 0)
                raw = self.rfile.read(n) if n else b""
                try:
                    body = json.loads(raw or b"{}")
                except json.JSONDecodeError:
                    body = {}
                mock._record(self, body, raw)
                with mock.lock:
                    nxt = mock.script[0] if mock.script else {}
                if "error" in nxt:
                    with mock.lock:
                        mock.script.pop(0)
                    err = json.dumps({"error": {"message": "licode mock error", "type": "server_error"}}).encode()
                    self.send_response(int(nxt["error"]))
                    self.send_header("content-type", "application/json")
                    self.send_header("content-length", str(len(err)))
                    self.end_headers()
                    self.wfile.write(err)
                    return
                events = mock._reply(body)
                self.send_response(200)
                self.send_header("content-type", "text/event-stream")
                self.send_header("cache-control", "no-cache")
                self.send_header("connection", "close")
                self.end_headers()
                for ev in events:
                    self.wfile.write(f"event: {ev['type']}\ndata: {json.dumps(ev)}\n\n".encode())
                    self.wfile.flush()
                self.close_connection = True

        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
        self.base_url = f"http://127.0.0.1:{self.srv.server_address[1]}/v1"
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def close(self):
        self.srv.shutdown()

    def _record(self, h, body, raw: bytes = b""):
        auth = h.headers.get("authorization") or ""
        tools = [t.get("name") or t.get("type") for t in (body or {}).get("tools", [])]
        with self.lock:
            self.requests.append({
                "method": h.command, "path": h.path.split("?")[0],
                "auth": "synthetic" if auth == f"Bearer {self.token}" else ("other" if auth else "none"),
                "tools": tools,
                "text": raw.decode(errors="replace"),
            })

    def _reply(self, body: dict) -> list[dict]:
        with self.lock:
            step = self.script.pop(0) if self.script else {"say": "done"}
        rid = f"resp_{len(self.requests)}"
        if "say" in step:
            item = {"type": "message", "role": "assistant", "id": f"msg_{rid}", "status": "completed",
                    "content": [{"type": "output_text", "text": step["say"], "annotations": []}]}
        else:
            name = step.get("fn", "exec_command")
            args = step.get("args") if "args" in step else {"cmd": step["shell"]}
            item = {"type": "function_call", "id": f"fc_{rid}", "call_id": f"call_{rid}",
                    "name": name, "arguments": json.dumps(args), "status": "completed"}
            if "namespace" in step:
                item["namespace"] = step["namespace"]
        usage = {"input_tokens": 10, "input_tokens_details": {"cached_tokens": 0},
                 "output_tokens": 5, "output_tokens_details": {"reasoning_tokens": 0},
                 "total_tokens": 15}
        return [
            {"type": "response.created", "response": {"id": rid, "status": "in_progress"}},
            {"type": "response.output_item.added", "output_index": 0, "item": item},
            {"type": "response.output_item.done", "output_index": 0, "item": item},
            {"type": "response.completed", "response": {"id": rid, "status": "completed",
                                                        "output": [item], "usage": usage}},
        ]


def codex_home(path, base_url: str, extra_toml: str = "") -> dict:
    """Write a synthetic CODEX_HOME. Returns env for app-server (without token)."""
    path.mkdir(parents=True, exist_ok=True)
    (path / "config.toml").write_text(f'''model = "mock-model"
model_provider = "licode_mock"

[model_providers.licode_mock]
name = "Licode mock"
base_url = "{base_url}"
env_key = "ACCESS_TOKEN"
wire_api = "responses"
request_max_retries = 0
stream_max_retries = 0
{extra_toml}''')
    return {"CODEX_HOME": str(path)}
