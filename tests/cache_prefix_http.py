"""Compare actual outgoing payloads across turns using isolated HTTP fixtures."""
import json
import pathlib
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

WORK = pathlib.Path(tempfile.mkdtemp(prefix="coctrpg-cache-"))
requests = {}
errors = []


def items(body):
    return body.get("messages", body.get("input"))


def call(ident, name):
    args = {"wait_for": ["player"], "quiet_ms": 0, "max_wait_ms": 100} if name == "finish_response" else {}
    return {"id": ident, "type": "function", "function": {
        "name": name, "arguments": json.dumps(args)}}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def reply(self, body):
        data = json.dumps(body, ensure_ascii=False).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        try:
            self.handle_model()
        except Exception as exc:
            errors.append(repr(exc))
            self.send_error(500, str(exc))

    def handle_model(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        name = body["model"]
        _, backend, mode = name.split("-")
        all_requests = requests.setdefault(name, [])
        all_requests.append({"path": self.path, "body": body})
        if self.path.endswith("/compact"):
            if backend == "ollama":
                payload = {"type": "ollama_compaction", "version": 1,
                           "summary": "Prior records summarized.", "retained": []}
                output = [{"type": "compaction", "encrypted_content": json.dumps(payload)}]
            else:
                output = [{"type": "compaction", "encrypted_content": "opaque-test-summary"}]
            self.reply({"output": output, "usage": {"input_tokens": 18000, "output_tokens": 20}})
            return
        attempt = sum(not r["path"].endswith("/compact") for r in all_requests)
        text, calls = "Done.", []
        if attempt == 1:
            text, calls = "First sentence." if mode == "compact_active" else "", [call("advance-1", "advance")]
        elif attempt == 2:
            if mode == "compact_active":
                text, calls = "Second sentence.", [call("advance-2", "advance")]
            elif mode in ("finish", "interrupt", "reject"):
                text, calls = "", [call("pending-2", "pending")]
            else:
                calls = [call("finish-2", "finish_response")]
        elif mode == "reject" and attempt == 3:
            text, calls = "", [call("forbidden", "advance")]
        elif mode == "compact_active" and attempt == 3:
            text, calls = "", [call("pending-3", "pending")]
        reasoning = "Reasoning from request " + str(attempt)
        prompt_tokens = len(json.dumps(items(body), ensure_ascii=False).encode()) + 1000
        if backend == "responses":
            output = [{"id": "reasoning-" + str(attempt), "type": "reasoning",
                       "encrypted_content": "encrypted-" + str(attempt), "summary": []}]
            if text:
                output.append({"id": "message-" + str(attempt), "type": "message", "role": "assistant",
                               "phase": "final_answer", "content": [{"type": "output_text", "text": text}]})
            for c in calls:
                output.append({"id": "item-" + c["id"], "type": "function_call", "call_id": c["id"],
                               "name": c["function"]["name"], "arguments": c["function"]["arguments"]})
            self.reply({"id": "response-" + str(attempt), "status": "completed", "output": output,
                        "usage": {"input_tokens": prompt_tokens, "output_tokens": 20,
                                  "output_tokens_details": {"reasoning_tokens": 10}}})
        else:
            self.reply({"choices": [{"message": {"role": "assistant", "content": text,
                        "tool_calls": calls, "reasoning" if backend == "ollama" else "reasoning_content": reasoning},
                        "finish_reason": "tool_calls" if calls else "stop"}],
                        "usage": {"prompt_tokens": prompt_tokens, "completion_tokens": 20,
                                  "completion_tokens_details": {"reasoning_tokens": 10}}})


def check(backend, mode):
    trace = requests[f"cache-{backend}-{mode}"]
    normal = [r["body"] for r in trace if not r["path"].endswith("/compact")]
    assert len(normal) == (6 if mode in ("sequence", "compact") else
                           3 if mode in ("interrupt", "reject") else 4)
    previous, compacted = None, False
    for entry in trace:
        if entry["path"].endswith("/compact"):
            compacted = True
            continue
        after = entry["body"]
        if previous:
            a, b = items(previous), items(after)
            assert b[:3] == a[:3], f"{backend}/{mode}: fixed prefix changed"
            if not compacted:
                assert b[:len(a)] == a, f"{backend}/{mode}: earlier serialized model history changed"
            assert after["tools"] == previous["tools"], f"{backend}/{mode}: tool schema changed"
        previous, compacted = after, False
    assert all("context_key" not in json.dumps(items(body)) for body in normal), "metadata leaked to provider"
    if mode == "compact_active":
        wire = json.dumps(items(normal[-1]))
        assert "Opening turn instruction" in wire and "Progress snapshot 0" in wire
        assert "retained-latest-result-2" in wire, "latest tool result must retain its original text"
        assert any(r["path"].endswith("/compact") for r in trace), "expected active turn compaction"
        assert normal[-1]["tool_choice"] == "none", "finish after compaction must disable tools"
    elif mode in ("sequence", "compact"):
        assert "Opening turn instruction" in json.dumps(items(normal[4]))
        assert "Save turn instruction" in json.dumps(items(normal[4]))
        assert "New member" in json.dumps(items(normal[-1]))
        assert "New member" not in json.dumps(items(normal[-2]))
        progress = [[m for m in items(body) if "Progress snapshot" in str(m.get("content", ""))] for body in normal]
        assert "Progress snapshot 0" in json.dumps(progress[1][-1]), "same-turn snapshot changed"
        assert "Progress snapshot 1" in json.dumps(progress[2][-1]), "next-turn snapshot stale"
        directory = [m for m in items(normal[4]) if "Scenario directory" in str(m.get("content", ""))]
        assert len(directory) == 2, "unchanged tool context duplicated each turn"
    else:
        wire = json.dumps(items(normal[-1]))
        assert "Original turn instruction" in wire
        assert "skipped" in wire, "pending tools must stay paired"
        if mode in ("finish", "reject"):
            assert normal[2]["tool_choice"] == "none", "final request must disable tools"
        if mode == "finish":
            assert normal[3]["tool_choice"] == "auto", "new turn must re-enable tools"
        if mode == "interrupt":
            assert "interrupted" in wire
    if backend == "responses":
        assert any(i.get("encrypted_content") == "encrypted-1" for i in items(normal[1])), "reasoning item lost"
    else:
        field = "reasoning" if backend == "ollama" else "reasoning_content"
        assert any(m.get(field) == "Reasoning from request 1" for m in items(normal[1])), "reasoning lost"
        assert normal[0]["thinking_budget"] == 100 and normal[1]["thinking_budget"] == 90
    if mode == "compact":
        assert any(r["path"].endswith("/compact") for r in trace), "expected compaction"
        if backend == "ollama":
            assert "Prior records summarized" in json.dumps(items(normal[0]))
        else:
            assert any(i.get("type") == "compaction" for i in items(normal[0]))
    (WORK / f"{backend}-{mode}.json").write_text(json.dumps(trace, ensure_ascii=False, indent=2))


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
url = f"http://127.0.0.1:{server.server_port}/v1"
try:
    for backend in ("ollama", "openai", "responses"):
        for mode in ("sequence", "finish", "interrupt", "reject", "compact", "compact_active"):
            if backend == "openai" and mode in ("compact", "compact_active"):
                continue  # This backend has no compact endpoint.
            result = subprocess.run([sys.argv[1], url, backend, mode], text=True, capture_output=True, timeout=15)
            print(result.stdout, end="", flush=True)
            (WORK / f"{backend}-{mode}.json").write_text(json.dumps(
                requests.get(f"cache-{backend}-{mode}", []), ensure_ascii=False, indent=2))
            assert result.returncode == 0, f"{backend}/{mode}: {result.stderr}; server errors: {errors}"
            check(backend, mode)
    assert not errors, errors
    print("PASS outgoing prefixes, schema, reasoning, save/restore, interrupt and compaction", flush=True)
finally:
    server.shutdown()
    print(f"Fixtures: {WORK}", flush=True)
