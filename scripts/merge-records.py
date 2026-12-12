#!/usr/bin/env python3
"""Merge local conversations and events while preserving each run's sequence."""
import argparse
import heapq
import json
import pathlib
import sys


def main():
    parser = argparse.ArgumentParser(description="合并对话与行为日志，保持每次运行的严格顺序")
    parser.add_argument("paths", nargs="+", type=pathlib.Path, help="日志目录或 JSONL 文件，可传多次运行")
    parser.add_argument("--output", type=pathlib.Path, help="输出 JSONL，默认标准输出")
    args = parser.parse_args()
    runs = {}
    seen = set()
    for path in args.paths:
        files = [path / "events.jsonl", path / "conversations.jsonl"] if path.is_dir() else [path]
        for file in files:
            with file.open(encoding="utf-8") as stream:
                for number, line in enumerate(stream, 1):
                    try:
                        entry = json.loads(line)
                        stamp = entry["stamp"]
                        key = (stamp["run_id"], stamp["sequence"])
                        if key in seen:
                            continue
                        seen.add(key)
                        runs.setdefault(key[0], []).append(entry)
                    except (ValueError, KeyError, TypeError) as error:
                        raise ValueError(f"{file}:{number} 无效记录") from error
    heap = []
    for run, entries in runs.items():
        entries.sort(key=lambda entry: entry["stamp"]["sequence"])
        heapq.heappush(heap, (entries[0]["stamp"]["timestamp_us"], run, 0))
    output = args.output.open("w", encoding="utf-8") if args.output else sys.stdout
    try:
        while heap:
            _, run, index = heapq.heappop(heap)
            entry = runs[run][index]
            output.write(json.dumps(entry, ensure_ascii=False) + "\n")
            index += 1
            if index < len(runs[run]):
                heapq.heappush(heap, (runs[run][index]["stamp"]["timestamp_us"], run, index))
    finally:
        if args.output:
            output.close()


if __name__ == "__main__":
    main()
