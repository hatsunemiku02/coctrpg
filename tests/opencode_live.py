"""Optional real-fork integration: python opencode_live.py <C++ test> <bun> <opencode repo>.

Runs the actual OpenCode server against a local deterministic model, without model credentials.
"""
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import urllib.parse
import shutil
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

calls = []
auxiliary = []
actions = []


class Model(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        tools = [tool["function"]["name"] for tool in body.get("tools", [])]
        if not tools:
            auxiliary.append(body)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            frames = [{"choices": [{"index": 0, "delta": {"role": "assistant", "content": "Fixture Session"}}]},
                      {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}]
            for frame in frames:
                self.wfile.write(("data: " + json.dumps(frame) + "\n\n").encode())
            self.wfile.write(b'data: [DONE]\n\n')
            self.wfile.flush()
            return
        calls.append(body)
        index = len(calls)
        assert all(name.startswith("game_") for name in tools), tools
        messages = body["messages"]
        last_user = max(i for i, message in enumerate(messages) if message["role"] == "user")
        recent = messages[last_user + 1:]
        finished = any(call["function"]["name"] == "game_finish_response"
                       for message in recent for call in message.get("tool_calls", []))
        restored = "continue after loading" in messages[last_user]["content"]
        first = not recent
        text = "" if finished or not first else "读档继续。" if restored else "真实服务。"
        name = "game_effect" if first and not restored else "game_finish_response"
        args = {} if name == "game_effect" else {"wait_for": ["player"], "quiet_ms": 0, "max_wait_ms": 100}
        call = {"index": 0, "id": "call_live_" + str(index), "type": "function",
                "function": {"name": name, "arguments": json.dumps(args)}}
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        delta = {"role": "assistant", "content": text}
        if not finished:
            delta["tool_calls"] = [call]
            actions.append(name)
        frames = [{"choices": [{"index": 0, "delta": delta}]},
                  {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop" if finished else "tool_calls"}],
                   "usage": {"prompt_tokens": 100, "completion_tokens": 20}}]
        try:
            for frame in frames:
                self.wfile.write(("data: " + json.dumps(frame, ensure_ascii=False) + "\n\n").encode())
            self.wfile.write(b'data: [DONE]\n\n')
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError):
            pass


model = ThreadingHTTPServer(("127.0.0.1", 0), Model)
threading.Thread(target=model.serve_forever, daemon=True).start()
with tempfile.TemporaryDirectory(prefix="coctrpg-opencode-live-") as folder:
    root = pathlib.Path(folder)
    config = root / "config"
    config.mkdir()
    (config / "opencode.json").write_text(json.dumps({
        "share": "disabled", "update": "disable", "automations": False,
        "model": "fixture/test", "providers": {"fixture": {
            "package": "@opencode/ai/providers/openai-compatible",
            "settings": {"baseURL": "http://127.0.0.1:" + str(model.server_port) + "/v1", "apiKey": "fixture-only"},
            "models": {"test": {"name": "Local deterministic model", "limit": {"context": 32768, "output": 1024},
                                "capabilities": {"tools": True, "input": ["text"], "output": ["text"]}}}}}}))
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = {**os.environ, "OPENCODE_TEST_HOME": str(root / "home"), "OPENCODE_CONFIG_DIR": str(config),
           "XDG_DATA_HOME": str(root / "data"), "XDG_CONFIG_HOME": str(root / "xdg-config"),
           "XDG_CACHE_HOME": str(root / "cache"), "XDG_STATE_HOME": str(root / "state"),
           "OPENCODE_SERVER_PASSWORD": "coctrpg-live-test", "OPENCODE_PERSIST_EVENTS": "1",
           "PATH": str(pathlib.Path(sys.argv[2]).parent) + os.pathsep + os.environ["PATH"]}
    url = "http://127.0.0.1:" + str(port)
    auth = urllib.request.HTTPPasswordMgrWithDefaultRealm()
    auth.add_password(None, url, "opencode", env["OPENCODE_SERVER_PASSWORD"])
    opener = urllib.request.build_opener(urllib.request.HTTPBasicAuthHandler(auth))
    log = root / "server.log"
    with log.open("w") as output:
        server = subprocess.Popen([sys.argv[2], "run", "dev", "--", "serve", "--hostname", "127.0.0.1", "--port", str(port)],
                                  cwd=sys.argv[3], env=env, stdout=output, stderr=output)
        try:
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                try:
                    with opener.open(url + "/api/info", timeout=1) as response:
                        if response.status == 200:
                            break
                except Exception:
                    if server.poll() is not None:
                        raise RuntimeError(log.read_text())
                    time.sleep(0.1)
            else:
                raise RuntimeError("OpenCode did not start\n" + log.read_text())
            result = subprocess.run([sys.argv[1], url, str(root / "agents"), "live"], env=env,
                                    capture_output=True, text=True, timeout=90)
            print(result.stdout, end="")
            print(result.stderr, end="", file=sys.stderr)
            if result.returncode:
                diagnostics = root / "diagnostics"
                diagnostics.mkdir()
                (diagnostics / "model.json").write_text(json.dumps(calls + auxiliary, ensure_ascii=False, indent=2))
                try:
                    with opener.open(url + "/api/session", timeout=5) as response:
                        sessions = json.load(response)["data"]
                    for session in sessions:
                        sid = session["id"]
                        for name, path in {
                            "session": "/api/session/" + sid,
                            "export": "/api/experimental/session/" + sid + "/export",
                            "log": "/api/experimental/session/" + sid + "/log?follow=false",
                            "mcp": "/api/mcp?location%5Bdirectory%5D=" + urllib.parse.quote(session["location"]["directory"], safe=""),
                            "context": "/api/experimental/session/" + sid + "/context/usage?includeText=true",
                        }.items():
                            try:
                                with opener.open(url + path, timeout=5) as response:
                                    (diagnostics / (sid + "-" + name + ".txt")).write_bytes(response.read())
                            except Exception as error:
                                (diagnostics / (sid + "-" + name + ".txt")).write_text(str(error))
                except Exception as error:
                    print("diagnostic collection failed:", error, file=sys.stderr)
                shutil.copytree(root, "/tmp/coctrpg-opencode-live-diagnostics", dirs_exist_ok=True)
                print(log.read_text(), file=sys.stderr)
                print("model requests:", len(calls), file=sys.stderr)
                print("auxiliary:", json.dumps(auxiliary[:2], ensure_ascii=False)[:6000], file=sys.stderr)
                raise SystemExit(result.returncode)
            assert actions == ["game_effect", "game_finish_response", "game_finish_response"], actions
        finally:
            server.terminate()
            try:
                server.wait(timeout=10)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()
model.shutdown()
