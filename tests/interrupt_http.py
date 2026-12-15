"""Isolated loopback SSE fixtures; never contacts a real model or writes game data."""
import json
import pathlib
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = pathlib.Path(__file__).resolve().parents[1]
WORK = pathlib.Path(tempfile.mkdtemp(prefix="coctrpg-interrupt-"))
requests = []
errors = []


def call(ident, name):
    return {"id": ident, "type": "function", "function": {
        "name": name, "arguments": "{}"}}


def finish():
    return {"id": "finish", "type": "function", "function": {
        "name": "finish_response", "arguments": json.dumps({
            "wait_for": ["player"], "quiet_ms": 0, "max_wait_ms": 100})}}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def frame(self, payload):
        text = payload if isinstance(payload, str) else json.dumps(payload, ensure_ascii=False)
        self.wfile.write(("data: " + text + "\n\n").encode())
        self.wfile.flush()

    def delta(self, text):
        self.frame({"choices": [{"index": 0, "delta": {"content": text}}]})

    def end(self):
        self.frame({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
                    "usage": {"prompt_tokens": 100, "completion_tokens": 20}})
        self.frame("[DONE]")

    def model_headers(self, content_type="text/event-stream"):
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.end_headers()

    def response(self, text="", tools=None):
        self.model_headers("application/json")
        self.wfile.write(json.dumps({"choices": [{"message": {
            "role": "assistant", "content": text, "tool_calls": tools or []},
            "finish_reason": "tool_calls" if tools else "stop"}],
            "usage": {"prompt_tokens": 100, "completion_tokens": 20}},
            ensure_ascii=False).encode())

    def do_POST(self):
        try:
            self.handle_model()
        except (BrokenPipeError, ConnectionResetError):
            pass  # Expected when the request is interrupted.
        except Exception as exc:
            errors.append(repr(exc))
            self.send_error(500, str(exc))

    def handle_model(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append(body)
        mode = body["model"]
        attempt = sum(req["model"] == mode for req in requests)
        messages = body.get("messages", body.get("input", []))
        resumed = any("我打断并改变行动" in json.dumps(m, ensure_ascii=False)
                      for m in messages if m.get("role") == "user")
        results = {m["tool_call_id"]: json.loads(m["content"])
                   for m in messages if m.get("role") == "tool"}
        if resumed:
            for message in messages:
                if message.get("role") == "assistant":
                    assert "第二句" not in json.dumps(message, ensure_ascii=False), "unpublished context leaked"
            if mode in ("tool", "paused"):
                assert results["first"]["ok"] is True, "completed effect lost"
                assert results["second"]["interrupted"] is True, "pending tool not paired"
            if mode == "responses":
                self.model_headers()
                self.frame({"type": "response.output_item.added", "item": {
                    "id": "m2", "type": "message", "phase": "final_answer"}})
                self.frame({"type": "response.output_text.delta", "item_id": "m2",
                            "delta": "收到新行动。"})
                self.responses_end("收到新行动。", "m2")
            else:
                self.model_headers()
                self.delta("收到新行动。")
                self.end()
            return
        if mode == "truncated" and attempt == 1:
            self.model_headers("application/json")
            self.wfile.write(json.dumps({"choices": [{"message": {"content": "应丢弃的截断正文"},
                "finish_reason": "length"}]}).encode())
        elif mode == "empty":
            self.response(tools=[finish()])
        elif mode == "intermediate":
            self.response("第二句。", [finish()]) if results else self.response(
                "第一句。", [call("first", "first")])
        elif mode in ("batch_failure", "invalid_batch"):
            if not results:
                tools = [call("first", "first")]
                if mode == "invalid_batch":
                    tools.append(call("second", "second"))
                self.response("不得发布。", tools + [finish()])
            else:
                self.response("第一句。\n第二句。", [call("corrected", "first"), finish()]
                              if mode == "batch_failure" else [finish()])
        elif mode in ("pause_resume", "legacy_resume"):
            if not results:
                self.response("第一句。" if mode == "pause_resume" else "", [call("first", "first")])
            elif "second" not in results:
                self.response(tools=[call("second", "second")])
            else:
                self.response("第二句。", [finish()])
        elif mode in ("tool", "waiting"):
            self.response(tools=[call("first", "first"), call("second", "second")])
        elif mode == "paused":
            self.response(tools=[call("second", "second") if results else call("first", "first")])
        elif mode == "batch":
            self.response("第一句。\n第二句。", [call("first", "first"), finish()])
        elif mode == "nonstream":
            self.response("第一句。\n第二句。")
        elif mode == "late":
            time.sleep(1.5)
            self.response("过时回复。", [call("second", "second")])
        elif mode == "responses":
            self.model_headers()
            self.frame({"type": "response.output_item.added", "item": {
                "id": "c1", "type": "message", "phase": "commentary"}})
            self.frame({"type": "response.output_text.delta", "item_id": "c1", "delta": "私有分析。"})
            self.frame({"type": "response.output_item.added", "item": {
                "id": "m1", "type": "message", "phase": "final_answer"}})
            self.frame({"type": "response.output_text.delta", "item_id": "m1",
                        "delta": "第一句。\n第二句。"})
            time.sleep(0.4)
            self.responses_end("第一句。\n第二句。", "m1")
        else:
            self.model_headers()
            self.delta("第一句。\n第二句。")
            if mode == "partial_tool":
                self.frame({"choices": [{"index": 0, "delta": {"tool_calls": [{
                    "index": 0, "id": "partial", "function": {"name": "second", "arguments": "{"}}]}}]})
            time.sleep(0.4)
            if mode == "failure":
                return  # No final event: a real transport/protocol failure.
            self.end()

    def responses_end(self, text, ident):
        self.frame({"type": "response.completed", "response": {
            "id": "r1", "status": "completed", "output": [{
                "id": ident, "type": "message", "role": "assistant", "phase": "final_answer",
                "content": [{"type": "output_text", "text": text}]}],
            "usage": {"input_tokens": 100, "output_tokens": 20}}})


def console_test(cli, url):
    config = json.loads((ROOT / "config/example.json").read_text())
    config["model"] = {"backend": "ollama", "name": "console", "base_url": url}
    config["retrieval"] = {"backend": "keyword"}
    config["paths"]["resources"] = str(ROOT / "resources")
    config["paths"]["data"] = str(WORK / "console-data")
    config["response_schedule"] = {"quiet_ms": 0, "max_wait_ms": 100, "max_concurrent": 1}
    path = WORK / "console.json"
    path.write_text(json.dumps(config))
    process = subprocess.Popen([cli, "--config", str(path), "--command", "/reply"],
                               cwd=WORK, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, bufsize=1)
    output = []
    first = threading.Event()
    resumed = threading.Event()

    def read():
        for line in process.stdout:
            output.append(line)
            if line.strip() == "第一句。":
                first.set()
            if line.strip() == "收到新行动。":
                resumed.set()

    reader = threading.Thread(target=read, daemon=True)
    reader.start()
    try:
        assert first.wait(8), "CLI did not show a live sentence"
        process.stdin.write("/stop\n")
        process.stdin.flush()
        time.sleep(0.8)
        assert not any(line.strip() == "第二句。" for line in output), "CLI failed to stop"
        process.stdin.write("我打断并改变行动\n")
        process.stdin.flush()
        assert resumed.wait(8), "CLI did not resume from ordinary input"
        process.stdin.write("/quit\n")
        process.stdin.flush()
        assert process.wait(timeout=8) == 0
        reader.join(1)
        text = "".join(output)
        assert text.count("第一句。") == 1 and text.count("收到新行动。") == 1, "duplicate CLI body"
        assert "已打断" in text, "missing command feedback"
        print("PASS CLI live output, /stop, ordinary continuation, no duplicates", flush=True)
    finally:
        if process.poll() is None:
            process.kill()
        (WORK / "console.log").write_text("".join(output))


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
url = f"http://127.0.0.1:{server.server_port}/v1"
try:
    for mode in ("normal", "nonstream", "batch", "intermediate", "empty", "batch_failure",
                 "invalid_batch", "truncated", "pause_resume", "legacy_resume",
                 "stream", "openai", "responses", "partial_tool", "tool", "waiting",
                 "paused", "failure", "late", "scheduler", "explicit", "other_group"):
        result = subprocess.run([sys.argv[1], url, mode, str(WORK / mode)],
                                text=True, capture_output=True, timeout=15)
        print(result.stdout, end="", flush=True)
        assert result.returncode == 0, f"{mode}: {result.stderr}; server errors: {errors}"
    console_test(sys.argv[2], url)
    time.sleep(0.5)
    assert not errors, errors
    logs = [json.loads(line) for path in WORK.rglob("events.jsonl") for line in path.read_text().splitlines()]
    assert any(event["type"] == "http_completed" and event["data"]["status"] == "interrupted"
               for event in logs), "cancelled network request not logged"
    assert any(event["type"] == "turn_interrupted" and "第二句" in event["data"]["discarded_text"]
               for event in logs), "discarded narration not retained in audit log"
    assert all("sequence" in event["stamp"] and "run_id" in event["stamp"] and
               "timestamp_us" in event["stamp"] for event in logs)
    print("PASS interrupted HTTP, discarded narration, shared log ordering", flush=True)
finally:
    server.shutdown()
    print(f"Fixtures and logs: {WORK}", flush=True)
