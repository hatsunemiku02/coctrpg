"""Exercise the actual C++ backend against the pinned OpenCode HTTP/MCP contract."""
import concurrent.futures
import json
import pathlib
import queue
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class World:
    def __init__(self):
        self.lock = threading.RLock()
        self.sessions = {}
        self.bridges = {}
        self.subscribers = []
        self.prompts = []
        self.errors = []
        self.imports = 0
        self.retried_log = False
        self.stop = threading.Event()

    def event(self, session, kind, **data):
        with self.lock:
            s = self.sessions[session]
            event = {"id": "evt_" + str(s["next"]), "type": kind,
                     "data": {"sessionID": session, **data}}
            s["next"] += 1
            if kind != "session.text.delta" and kind != "session.reasoning.delta":
                event["durable"] = {"seq": len(s["log"]) + 1, "version": 1, "aggregateID": session}
                s["log"].append(event)
            for subscriber in self.subscribers:
                subscriber.put(event)
            return event

    def rpc(self, session, call_id, name, args, override=None):
        s = self.sessions[session]
        bridge = self.bridges[s["directory"]]
        body = {"jsonrpc": "2.0", "id": call_id, "method": "tools/call", "params": {
            "name": name, "arguments": args, "_meta": {
                "ai.opencode/sessionID": override or session, "ai.opencode/callID": call_id}}}
        request = urllib.request.Request(bridge["url"], data=json.dumps(body).encode(),
                                         headers={"Content-Type": "application/json", **bridge["headers"]})
        with urllib.request.urlopen(request, timeout=25) as response:
            return json.load(response)

    def run(self, session, body):
        try:
            s = self.sessions[session]
            prompt = body["text"]
            mode = prompt.rsplit("MODE:", 1)[-1].split()[0]
            if "程序通知：从游戏存档继续" in prompt:
                mode = "resume"
            with self.lock:
                generation = s["generation"]
            self.event(session, "session.execution.started")
            message = "msg_" + body["id"]
            data = {"assistantMessageID": message, "ordinal": 0}
            self.event(session, "session.text.started", **data)
            if mode == "normal":
                self.event(session, "session.reasoning.delta", delta="secret reasoning must never be public", **data)
                delta = self.event(session, "session.text.delta", delta="第一句。第二句。", **data)
                with self.lock:
                    for subscriber in self.subscribers:
                        subscriber.put(delta)  # duplicate event ID must be ignored
                self.event(session, "session.text.ended", text="第一句。第二句。", **data)
                args = {"actor": "forged", "group": 999, "turn": 999}
                with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
                    calls = [pool.submit(self.rpc, session, "dice1", "effect", args) for _ in range(2)]
                    results = [call.result() for call in calls]
                assert results[0]["result"] == results[1]["result"]
                self.rpc(session, "dice2", "effect", args)
                assert "error" in self.rpc(session, "dice1", "effect", {"changed": True})
                assert "error" in self.rpc(session, "outside", "effect", {}, "ses_other")
                bridge = self.bridges[s["directory"]]
                denied = urllib.request.Request(bridge["url"], data=b'{}', headers={"Content-Type": "application/json"})
                try:
                    urllib.request.urlopen(denied)
                    raise AssertionError("unauthenticated MCP request accepted")
                except urllib.error.HTTPError as error:
                    assert error.code == 401
            elif mode == "second":
                self.rpc(session, "dice1", "effect", {"actor": "forged", "group": 999, "turn": 999})
                # Lose the live stream in the middle of a text block; complete value is recovered from the log.
                self.event(session, "session.text.delta", delta="第三", **data)
                with self.lock:
                    for subscriber in self.subscribers:
                        subscriber.put(None)
                self.event(session, "session.text.ended", text="第三句。", **data)
            elif mode == "group":
                assert "first input" not in prompt and "second input" not in prompt
                self.event(session, "session.text.ended", text="另一个群。", **data)
            elif mode in ("pause", "interrupt"):
                text = "暂停前。" if mode == "pause" else "打断前。"
                self.event(session, "session.text.delta", delta=text + "未公开半句", **data)
                self.rpc(session, "pending-" + mode, "pending", {})
                with self.lock:
                    if generation != s["generation"]:
                        return
                self.event(session, "session.text.ended", text=text + "未公开半句", **data)
            elif mode == "resume":
                assert "暂停前。" in prompt and "ignored after restore" not in prompt
                self.rpc(session, "pending-resume", "pending", {})
                self.event(session, "session.text.ended", text="恢复后。", **data)
            elif mode == "after":
                assert "玩家打断了上一轮" in prompt and "after interruption" in prompt
                assert not s["interrupting"], "new prompt overtook previous interrupt"
                self.event(session, "session.text.ended", text="打断后继续。", **data)
            elif mode == "failure":
                with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                    pending = pool.submit(self.rpc, session, "pending-failure", "pending", {})
                    time.sleep(0.3)
                    self.event(session, "session.execution.failed", error={"message": "fixture failure"})
                    result = pending.result()
                assert json.loads(result["result"]["content"][0]["text"])["skipped"]
                assert "error" in self.rpc(session, "after-failure", "effect", {})
                return
            else:
                raise AssertionError("unexpected mode " + mode)
            self.rpc(session, "finish-" + body["id"], "finish_response",
                     {"wait_for": ["player"], "quiet_ms": 0, "max_wait_ms": 100})
            self.event(session, "session.execution.succeeded")
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception as error:
            with self.lock:
                self.errors.append(repr(error))


world = World()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_args):
        pass

    def reply(self, body=None, status=200):
        data = b"" if body is None else json.dumps({"data": body}, ensure_ascii=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def body(self):
        return json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))) or b'{}')

    def do_PUT(self):
        body = self.body()
        directory = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)["location[directory]"][0]
        assert body["config"]["codemode"] is False and body["config"]["oauth"] is False
        with world.lock:
            world.bridges[directory] = body["config"]
        self.reply(None, 204)

    def do_POST(self):
        body = self.body()
        path = urllib.parse.urlsplit(self.path).path
        if path in ("/api/session", "/api/experimental/session/import"):
            imported = path.endswith("import")
            info = body["info"] if imported else {"id": body["id"], "agent": body["agent"], "permissions": body["permissions"]}
            assert info["permissions"] == [{"action": "*", "resource": "*", "effect": "deny"},
                                           {"action": "game_*", "resource": "*", "effect": "allow"}]
            ident = info["id"]
            with world.lock:
                if ident not in world.sessions:
                    world.sessions[ident] = {"info": info, "directory": body["location"]["directory"],
                                             "messages": body.get("messages", []), "log": [], "next": 1,
                                             "prompts": set(), "generation": 0, "interrupting": False}
                    world.imports += int(imported)
                    world.event(ident, "session.created")
            profile = json.loads((pathlib.Path(body["location"]["directory"]) / "opencode.json").read_text())
            assert "keeper" in profile["agents"]["coctrpg"]["system"]
            self.reply(info)
            return
        ident = path.split("/")[3]
        s = world.sessions[ident]
        if path.endswith("/interrupt"):
            with world.lock:
                s["generation"] += 1
                s["interrupting"] = True
            time.sleep(0.1)
            with world.lock:
                s["interrupting"] = False
            self.reply({})
        elif path.endswith("/prompt"):
            assert body["delivery"] == "queue"
            with world.lock:
                new = body["id"] not in s["prompts"]
                s["prompts"].add(body["id"])
                if new:
                    world.prompts.append((ident, body))
                    s["messages"].append({"id": body["id"], "type": "user", "text": body["text"]})
            self.reply({"id": body["id"]})
            if new:
                threading.Thread(target=world.run, args=(ident, body), daemon=True).start()
        else:
            self.reply(None, 404)

    def do_GET(self):
        path = urllib.parse.urlsplit(self.path).path
        if path == "/api/mcp":
            self.reply([{"name": "game", "status": {"status": "connected"}}])
            return
        if path == "/api/event":
            subscriber = queue.Queue()
            with world.lock:
                world.subscribers.append(subscriber)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.flush()
            try:
                while not world.stop.is_set():
                    try:
                        event = subscriber.get(timeout=0.2)
                    except queue.Empty:
                        continue
                    if event is None:
                        return
                    self.wfile.write(("data: " + json.dumps(event, ensure_ascii=False) + "\r\n\r\n").encode())
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            finally:
                with world.lock:
                    world.subscribers.remove(subscriber)
            return
        ident = path.split("/")[4 if path.startswith("/api/experimental") else 3]
        with world.lock:
            s = world.sessions.get(ident)
            if s is None:
                self.reply(None, 404)
            elif path.endswith("/export"):
                self.reply({"info": s["info"], "messages": s["messages"]})
            elif path.endswith("/log"):
                after = int(urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query).get("after", [0])[0])
                if after and not world.retried_log:
                    world.retried_log = True
                    self.reply(None, 503)
                    return
                events = [event for event in s["log"] if event["durable"]["seq"] > after]
                # Same persisted frame twice is legal after reconnection and must be idempotent.
                frames = events + events[-1:] + [{"type": "log.synced", "aggregateID": ident, "seq": len(s["log"])}]
                data = "".join("data: " + json.dumps(event, ensure_ascii=False) + "\n\n" for event in frames).encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            else:
                self.reply(s["info"])


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    with tempfile.TemporaryDirectory(prefix="coctrpg-opencode-") as directory:
        result = subprocess.run([sys.argv[1], "http://127.0.0.1:" + str(server.server_port), directory],
                                capture_output=True, text=True, timeout=80)
        print(result.stdout, end="")
        print(result.stderr, end="", file=sys.stderr)
        assert result.returncode == 0, "C++ lifecycle failed"
        assert not world.errors, world.errors
        assert world.imports == 1, "restore must lazily import a new session exactly once"
        assert world.prompts[0][0] == world.prompts[1][0], "normal turns must reuse a session"
        assert world.prompts[2][0] != world.prompts[0][0], "groups must use different sessions"
        assert "first input" not in world.prompts[1][1]["text"], "only new chat messages are appended"
        assert world.retried_log, "test must exercise durable log reconnect"
finally:
    world.stop.set()
    server.shutdown()
    server.server_close()
