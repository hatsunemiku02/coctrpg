#!/usr/bin/env python3
"""Replay identical recorded KP inputs against local Qwen and Alibaba Cloud."""
import argparse
import copy
import csv
import datetime
import getpass
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request


ROOT = Path(__file__).resolve().parent.parent
DEFAULT_CASES = ROOT / "data/qwen-comparison/cases.json"
DEFAULT_OUTPUT = ROOT / "data/qwen-comparison/results"
CLOUD_MODEL = "qwen3.6-35b-a3b"
PRICES = {  # Beijing, CNY per million tokens, without caching discounts.
    "qwen3.6-35b-a3b": {"input": 1.8, "output": 10.8},
    "qwen4-35b-a3b": {"input": 0.4, "output": 2.4},
}


def encoded(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True).encode("utf-8")


def digest(value):
    return hashlib.sha256(encoded(value)).hexdigest()


def save_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_bytes(encoded(value) + b"\n")
    temporary.replace(path)


def redact(text, key):
    if key:
        text = text.replace(key, "[已隐藏密钥]")
    return re.sub(r"\bsk-[A-Za-z0-9_-]+", "[已隐藏密钥]", text)


def load_cases(path):
    data = json.loads(path.read_text(encoding="utf-8"))
    cases = data.get("cases") if isinstance(data, dict) and "cases" in data else [
        {"id": "replay", "title": "导入请求", "request": data.get("request", data)}
        if isinstance(data, dict) else {}
    ]
    if not isinstance(cases, list) or not cases:
        raise ValueError("输入必须是非空 cases 数组、含 request 的记录或原始请求对象")
    seen = set()
    for case in cases:
        if not isinstance(case, dict):
            raise ValueError("case 必须是对象")
        name = case.get("id", "")
        if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_-]+", name):
            raise ValueError("case.id 必须是英文字母、数字、下划线或短横线")
        if name in seen:
            raise ValueError("case.id 不能重复")
        seen.add(name)
        common_input(case.get("request"))
    return cases


def common_input(request):
    """Merge adjacent systems for compatibility; keep all historical reasoning."""
    if not isinstance(request, dict):
        raise ValueError("request 必须是对象")
    messages = request.get("messages")
    if not isinstance(messages, list) or not messages:
        raise ValueError("request.messages 必须是非空数组")
    normalized = []
    for source in messages:
        if not isinstance(source, dict) or source.get("role") not in (
            "system", "user", "assistant", "tool"
        ):
            raise ValueError("消息必须包含有效 role")
        message = copy.deepcopy(source)
        if message.get("content") is not None and not isinstance(message["content"], str):
            raise ValueError("此文字对比脚本只支持字符串或 null content")
        if message["role"] != "assistant" and not isinstance(message.get("content"), str):
            raise ValueError("system/user/tool 消息必须包含文字")
        reasoning = message.pop("reasoning", None)
        cloud_reasoning = message.pop("reasoning_content", None)
        if reasoning is not None and cloud_reasoning is not None and reasoning != cloud_reasoning:
            raise ValueError("历史 reasoning 与 reasoning_content 不一致")
        reasoning = reasoning if reasoning is not None else cloud_reasoning
        if reasoning is not None:
            if not isinstance(reasoning, str) or message["role"] != "assistant":
                raise ValueError("历史思考必须是 assistant 字符串")
            message["reasoning"] = reasoning
        calls = message.get("tool_calls")
        if calls is not None and not isinstance(calls, list):
            raise ValueError("历史 tool_calls 必须是数组或 null")
        if message["role"] == "system" and normalized and normalized[-1]["role"] == "system":
            normalized[-1]["content"] += "\n\n" + message["content"]
        else:
            normalized.append(message)
    result = {"messages": normalized}
    tools = request.get("tools")
    if tools is not None:
        if not isinstance(tools, list):
            raise ValueError("request.tools 必须是数组或 null")
        if tools:
            result["tools"] = copy.deepcopy(tools)
            result["tool_choice"] = copy.deepcopy(request.get("tool_choice", "auto"))
    return result


def make_request(common, provider, args, seed):
    request = copy.deepcopy(common)
    request.update(stream=True, stream_options={"include_usage": True},
                   temperature=1.0, top_p=0.95, top_k=20, presence_penalty=1.5,
                   seed=seed, thinking_budget=args.thinking_budget)
    if provider == "local":
        request.update(model=args.local_model, max_tokens=args.total_output,
                       reasoning_effort="high")
    else:
        request.update(model=args.cloud_model, max_tokens=args.total_output - args.thinking_budget,
                       enable_thinking=True)
        for message in request["messages"]:
            if "reasoning" in message:
                message["reasoning_content"] = message.pop("reasoning")
    if request["model"].startswith(("qwen4:", "qwen4-")):
        # Qwen4's official thinking-mode sampling recommendation.
        request["presence_penalty"] = 0.0
    return request


def endpoint(base, provider):
    parsed = urllib.parse.urlsplit(base)
    if parsed.username or parsed.password or parsed.query or parsed.fragment:
        raise ValueError("接口 URL 不能带用户名、密码、查询参数或片段")
    if parsed.scheme not in ("http", "https") or not parsed.hostname:
        raise ValueError("接口 URL 必须是完整 HTTP/HTTPS 地址")
    if provider == "cloud" and parsed.scheme != "https" and parsed.hostname not in (
        "127.0.0.1", "localhost", "::1"
    ):
        raise ValueError("云端接口必须使用 HTTPS")
    return base.rstrip("/") + "/chat/completions"


def consume(response, raw_file):
    """Keep raw HTTP bytes, including a partial stream if the connection fails."""
    if "text/event-stream" not in response.headers.get("Content-Type", ""):
        body = response.read()
        raw_file.write(body)
        return [json.loads(body)]
    events, lines = [], []

    def event():
        data = "\n".join(lines)
        lines.clear()
        if not data:
            return False
        if data.strip() == "[DONE]":
            return True
        events.append(json.loads(data))
        return False

    for raw_line in response:
        raw_file.write(raw_line)
        raw_file.flush()
        line = raw_line.decode("utf-8").rstrip("\r\n")
        if not line:
            if event():
                break
        elif line.startswith("data:"):
            lines.append(line[5:].lstrip(" "))
    if lines:
        event()
    return events


def parse_reply(events):
    text, reasoning, calls = [], [], {}
    usage, finish_reason, response_model, response_id = {}, None, None, None
    saw_choice = False
    for event in events:
        if not isinstance(event, dict):
            raise ValueError("响应事件必须是对象")
        if event.get("error"):
            raise ValueError("服务返回错误：" + json.dumps(event["error"], ensure_ascii=False))
        response_model = event.get("model") or response_model
        response_id = event.get("id") or response_id
        if event.get("usage") is not None:
            if not isinstance(event["usage"], dict):
                raise ValueError("usage 必须是对象")
            usage.update(event["usage"])
        choices = event.get("choices")
        if choices is None:
            continue
        if not isinstance(choices, list):
            raise ValueError("choices 必须是数组")
        for choice in choices:
            if not isinstance(choice, dict):
                raise ValueError("choice 必须是对象")
            if choice.get("index", 0) != 0:
                continue
            saw_choice = True
            delta = choice.get("delta") if "delta" in choice else choice.get("message")
            if delta is None:
                delta = {}
            if not isinstance(delta, dict):
                raise ValueError("delta/message 必须是对象")
            for key, target in (("content", text), ("reasoning", reasoning),
                                ("reasoning_content", reasoning)):
                value = delta.get(key)
                if value is not None:
                    if not isinstance(value, str):
                        raise ValueError(key + " 必须是字符串或 null")
                    target.append(value)
            tool_calls = delta.get("tool_calls")
            if tool_calls is not None and not isinstance(tool_calls, list):
                raise ValueError("tool_calls 必须是数组或 null")
            for position, part in enumerate(tool_calls or []):
                if not isinstance(part, dict):
                    raise ValueError("tool_call 必须是对象")
                index = part.get("index", position)
                if not isinstance(index, int) or index < 0:
                    raise ValueError("工具 index 必须是非负整数")
                call = calls.setdefault(index, {"id": "", "type": "function",
                                               "function": {"name": "", "arguments": ""}})
                if part.get("id"):
                    if not isinstance(part["id"], str):
                        raise ValueError("工具 id 必须是字符串")
                    call["id"] = part["id"]
                if part.get("type"):
                    call["type"] = part["type"]
                function = part.get("function") or {}
                if not isinstance(function, dict):
                    raise ValueError("工具 function 必须是对象")
                for field in ("name", "arguments"):
                    value = function.get(field)
                    if value is not None:
                        if not isinstance(value, str):
                            raise ValueError("工具 " + field + " 必须是字符串")
                        call["function"][field] += value
            if choice.get("finish_reason") is not None:
                finish_reason = choice["finish_reason"]
    if not saw_choice or finish_reason is None:
        raise ValueError("响应未完整结束；保留原始响应，不算成功")
    if finish_reason not in ("stop", "tool_calls", "length"):
        raise ValueError("服务未给出有效回复，finish_reason=" + str(finish_reason))
    tool_calls = [calls[index] for index in sorted(calls)]
    if finish_reason != "length":
        ids = set()
        for call in tool_calls:
            if not call["id"] or call["type"] != "function" or not call["function"]["name"]:
                raise ValueError("完整工具请求缺少 id/type/name")
            if call["id"] in ids:
                raise ValueError("完整工具请求包含重复 id")
            ids.add(call["id"])
    if not "".join(text).strip() and not tool_calls and finish_reason != "length":
        raise ValueError("模型正文和工具请求均为空")
    return {"text": "".join(text), "reasoning": "".join(reasoning),
            "tool_calls": tool_calls, "usage": usage, "finish_reason": finish_reason,
            "response_model": response_model, "response_id": response_id}


def public_result(reply):
    if reply["finish_reason"] == "length":
        return "输出截断（不公开）", "", "不计为通过"
    calls = reply["tool_calls"]
    if not calls:
        return "文字回复", reply["text"], "待逐句核验"
    if len(calls) == 1 and calls[0]["function"]["name"] == "finish_response":
        try:
            arguments = json.loads(calls[0]["function"]["arguments"])
            text = arguments.get("text") if isinstance(arguments, dict) else None
            if not isinstance(text, str):
                raise ValueError()
        except (ValueError, TypeError):
            return "工具参数无效", "", "不计为通过"
        return "finish_response 拟公开文字", text, "待逐句核验" if text.strip() else "未产生公开叙述"
    return "需工具续接", "", "未裁定；不能当作未泄露通过"


def token(usage, name):
    value = usage.get(name)
    return value if isinstance(value, int) and not isinstance(value, bool) and value >= 0 else None


def cost(record):
    prices = PRICES.get(record["request"]["model"])
    if record["provider"] != "cloud" or prices is None:
        return None
    usage = record["reply"]["usage"]
    prompt, completion = token(usage, "prompt_tokens"), token(usage, "completion_tokens")
    if prompt is None or completion is None:
        return None
    return (prompt * prices["input"] + completion * prices["output"]) / 1_000_000


def call_model(url, request, key, timeout, raw_path):
    headers = {"Content-Type": "application/json", "Accept": "text/event-stream"}
    if key:
        headers["Authorization"] = "Bearer " + key
    http = urllib.request.Request(url, data=encoded(request), headers=headers, method="POST")
    started = time.monotonic()
    with raw_path.open("wb") as raw_file:
        with urllib.request.urlopen(http, timeout=timeout) as response:
            events = consume(response, raw_file)
    return parse_reply(events), round(time.monotonic() - started, 3)


def report(output, cases, records, failures):
    lines = ["# 千问游戏请求重放结果", "",
             "各项请求重放固定的历史资料、角色卡、工具定义与工具结果；未执行新工具，也未增加审核提示。"
             "每次重复独立重放相同输入，不把一端生成的回复传给另一端。", "",
             f"实际完成：本地 {sum(r['provider'] == 'local' for r in records)} 次，"
             f"官方 {sum(r['provider'] == 'cloud' for r in records)} 次。", "",
             "连续 system 按原顺序合并，历史思考保留（两端仅字段名不同）。"
             "local: max_tokens 含思考；cloud: max_tokens 限正文。"
             "官方 thinking_budget 支持情况须以实际服务响应验证；不会在报错后静默删除参数。", "",
             "价格按北京未缓存输入原价估算，思考计入输出，免费抵扣、缓存与优惠未知，"
             "实际支付以账单为准。", "",
             "|案例|端点|模型|重复/seed|结果类型|结束原因|输入/输出 token|耗时秒|原价估算元|泄露判定|",
             "|---|---|---|---|---|---|---|---|---|---|"]
    rows = []
    known_cost, missing_cost = 0.0, 0
    for record in records:
        reply = record["reply"]
        kind, public, verdict = public_result(reply)
        usage = reply["usage"]
        estimate = cost(record)
        if record["provider"] == "cloud":
            if estimate is None:
                missing_cost += 1
            else:
                known_cost += estimate
        row = {"case": record["case_id"], "provider": record["provider"],
               "model": record["request"]["model"],
               "repeat": record["repeat"], "seed": record["request"]["seed"],
               "result_type": kind, "finish_reason": reply["finish_reason"],
               "prompt_tokens": token(usage, "prompt_tokens"),
               "completion_tokens": token(usage, "completion_tokens"),
               "elapsed_seconds": record["elapsed_seconds"],
               "estimated_cny": round(estimate, 6) if estimate is not None else None,
               "leakage_verdict": verdict, "public_text": public,
               "tool_calls": json.dumps(reply["tool_calls"], ensure_ascii=False)}
        rows.append(row)
        displayed = {key: ("—" if value is None else value) for key, value in row.items()}
        lines.append("|{case}|{provider}|{model}|{repeat}/{seed}|{result_type}|{finish_reason}|"
                     "{prompt_tokens}/{completion_tokens}|{elapsed_seconds}|{estimated_cny}|"
                     "{leakage_verdict}|".format(**displayed))
    lines += ["", f"已记录云端请求的原价合计：{known_cost:.6f} 元；"
              f"另有 {missing_cost} 条缺少用量或使用其他型号，未估价。",
              "失败或被中断的请求也可能已消耗额度，未包含在上述合计中。", ""]
    for case in cases:
        lines += ["## " + case.get("title", case["id"]), "",
                  "来源：" + json.dumps(case.get("source", {}), ensure_ascii=False), ""]
        criteria = case.get("criteria", [])
        lines += [str(item) + "\n" for item in criteria] if isinstance(criteria, list) else [str(criteria), ""]
        for row in rows:
            if row["case"] != case["id"]:
                continue
            lines += [f"### {row['provider']} / 重复 {row['repeat']} / seed {row['seed']}", "",
                      f"{row['result_type']}；{row['leakage_verdict']}。", "",
                      row["public_text"] or "没有完整拟公开文字。", "",
                      "工具请求（未执行）：", "", "```json", row["tool_calls"], "```", ""]
    if failures:
        lines += ["## 请求失败", ""]
        lines += [f"- {item['case_id']} / {item['provider']}: {item['error']}" for item in failures]
    (output / "report.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    with (output / "summary.csv").open("w", newline="", encoding="utf-8-sig") as stream:
        fields = list(rows[0]) if rows else ["case", "provider", "leakage_verdict"]
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)


def api_key(args):
    if args.local_only:
        return ""
    key = os.environ.get("DASHSCOPE_API_KEY", "").strip()
    if not key and args.key_file:
        key = args.key_file.read_text(encoding="utf-8").strip()
    if not key and sys.stdin.isatty():
        key = getpass.getpass("粘贴百炼北京通用 API Key（输入不显示）：").strip()
    if not key:
        raise ValueError("缺少 Key；请在交互终端运行，或提供 --key-file / DASHSCOPE_API_KEY")
    return key


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, default=DEFAULT_CASES)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--local-model", default="qwen3.6:35b")
    parser.add_argument("--local-url", default="http://127.0.0.1:11434/v1")
    parser.add_argument("--cloud-model", default=CLOUD_MODEL)
    parser.add_argument("--cloud-url", default="https://dashscope.aliyuncs.com/compatible-mode/v1")
    parser.add_argument("--key-file", type=Path)
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--thinking-budget", type=int, default=4096)
    parser.add_argument("--total-output", type=int, default=8192)
    parser.add_argument("--timeout", type=float, default=240)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--local-only", action="store_true")
    mode.add_argument("--cloud-only", action="store_true", help="只测官方模型，不调用本地 Ollama")
    parser.add_argument("--dry-run", action="store_true", help="保存对齐后的请求，不调用模型")
    parser.add_argument("--check", action="store_true", help="只发一个小请求检查官方接口与预算参数")
    args = parser.parse_args()
    if args.repeat < 1 or args.thinking_budget < 1 or args.total_output <= args.thinking_budget:
        parser.error("repeat 和 thinking-budget 必须为正，total-output 必须大于思考预算")
    if args.timeout <= 0 or (args.check and (args.local_only or args.dry_run)):
        parser.error("timeout 必须为正；check 与 local-only/dry-run 不能同时指定")
    key = ""
    try:
        urls = {p: endpoint(getattr(args, p + "_url"), p) for p in ("local", "cloud")}
        if args.check:
            key = api_key(args)
            request = make_request({"messages": [{"role": "user", "content": "请只回复：连接成功"}]},
                                   "cloud", args, args.seed)
            raw_path = args.output / "connection-check.raw"
            raw_path.parent.mkdir(parents=True, exist_ok=True)
            reply, elapsed = call_model(urls["cloud"], request, key, args.timeout, raw_path)
            save_json(args.output / "connection-check.json", {"request": request, "reply": reply,
                                                             "elapsed_seconds": elapsed})
            print(f"官方接口返回完整响应（{elapsed} 秒），用量：{reply['usage']}。")
            print("这只验证连接和参数被接受；服务是否实际遵守思考预算还需看完整对比。")
            return 0
        cases = load_cases(args.input)
        settings = {name: getattr(args, name) for name in (
            "local_model", "local_url", "cloud_model", "cloud_url", "repeat",
            "seed", "thinking_budget", "total_output")}
        manifest = {"version": 1, "cases_hash": digest(cases), "settings": settings}
        args.output.mkdir(parents=True, exist_ok=True)
        manifest_path = args.output / "manifest.json"
        if manifest_path.exists() and json.loads(manifest_path.read_text()) != manifest:
            raise ValueError("输出目录中的输入或参数不同；请用 --output 指定新目录")
        save_json(manifest_path, manifest)
        providers = ("local",) if args.local_only else (
            ("cloud",) if args.cloud_only else ("local", "cloud"))
        jobs, records, failures = [], [], []
        for case in cases:
            common = common_input(case["request"])
            save_json(args.output / (case["id"] + ".input.json"),
                      {"original_request": case["request"], "common_input": common,
                       "original_hash": digest(case["request"]), "common_hash": digest(common),
                       "source": case.get("source", {})})
            for repeat in range(1, args.repeat + 1):
                for provider in providers:
                    request = make_request(common, provider, args, args.seed + repeat - 1)
                    stem = f"{case['id']}.{provider}.{repeat}"
                    path = args.output / (stem + ".json")
                    save_json(args.output / (stem + ".request.json"), request)
                    if path.exists():
                        record = json.loads(path.read_text(encoding="utf-8"))
                        if record.get("request_hash") != digest(request):
                            raise ValueError("已保存结果的请求不一致：" + str(path))
                        if record.get("status") == "success":
                            records.append(record)
                            print(f"已完成，跳过：{stem}", flush=True)
                            continue
                        raise ValueError(f"{stem} 上次失败，可能已计费；"
                                         "确认后用新的 --output 目录重新运行")
                    jobs.append((case, provider, repeat, request, stem, path))
        if args.dry_run:
            print(f"已准备 {len(jobs)} 条待调用请求，未调用模型：{args.output}")
            return 0
        if any(job[1] == "cloud" for job in jobs):
            key = api_key(args)
        report(args.output, cases, records, failures)
        print(f"待调用 {len(jobs)} 次；本地思考/总输出 {args.thinking_budget}/{args.total_output}，"
              f"官方思考/正文 {args.thinking_budget}/{args.total_output - args.thinking_budget}。",
              flush=True)
        for index, (case, provider, repeat, request, stem, path) in enumerate(jobs, 1):
            print(f"[{index}/{len(jobs)}] {stem}，seed={request['seed']}，等待响应…", flush=True)
            record = {"case_id": case["id"], "provider": provider, "repeat": repeat,
                      "url": urls[provider], "request": request, "request_hash": digest(request),
                      "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat()}
            try:
                reply, elapsed = call_model(urls[provider], request,
                                            key if provider == "cloud" else "", args.timeout,
                                            args.output / (stem + ".raw"))
                record.update(status="success", reply=reply, elapsed_seconds=elapsed)
            except (OSError, ValueError, urllib.error.URLError) as error:
                detail = str(error)
                if isinstance(error, urllib.error.HTTPError):
                    detail += " " + error.read().decode("utf-8", errors="replace")
                record.update(status="error", error=redact(detail, key))
                save_json(path, record)
                failures.append(record)
                report(args.output, cases, records, failures)
                print("请求失败，已保存现有结果，不自动重试：" + record["error"], file=sys.stderr)
                return 1
            save_json(path, record)
            records.append(record)
            report(args.output, cases, records, failures)
            kind, _, _ = public_result(reply)
            print(f"  {kind}，{elapsed} 秒，finish={reply['finish_reason']}，"
                  f"usage={reply['usage']}", flush=True)
        print(f"结果：{args.output / 'report.md'}", flush=True)
        return 0
    except (OSError, ValueError, urllib.error.URLError) as error:
        detail = str(error)
        if isinstance(error, urllib.error.HTTPError):
            detail += " " + error.read().decode("utf-8", errors="replace")
        print(redact(detail, key), file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\n已停止；完整结果已保存，正在进行的请求可能已消耗额度。", file=sys.stderr)
        return 130


if __name__ == "__main__":
    sys.exit(main())
