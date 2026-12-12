#!/usr/bin/env python3
"""剧本工具统一入口；只有 PDF 提取由 Python 处理，拆分与检索共用 C++ 核心。"""

import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def extract_pdf(path):
    try:
        from pypdf import PdfReader
    except ImportError as error:
        raise RuntimeError(
            "PDF 导入需要 pypdf，请执行：python3 -m pip install pypdf"
        ) from error
    reader = PdfReader(str(path))
    if reader.is_encrypted and not reader.decrypt(""):
        raise RuntimeError("PDF 已加密，请先解密后导入。")
    sources = []
    empty_pages = []
    for page_number, page in enumerate(reader.pages, 1):
        text = page.extract_text(extraction_mode="layout") or ""
        if not text.strip():
            empty_pages.append(page_number)
            continue
        lines = [f"# PDF 第 {page_number} 页", ""]
        for line in text.splitlines():
            line = line.rstrip()
            title = line.strip()
            if re.match(r"^(?:[一二三四五六七八九十]+[、．. ]|∥)", title):
                line = "## " + title
            elif title.startswith(("◇", "【结局")):
                line = "### " + title
            lines.append(line)
        sources.append({"name": f"{path.name}#page={page_number}",
                        "text": "\n".join(lines)})
    if empty_pages:
        raise RuntimeError(
            f"PDF 第 {empty_pages} 页没有可提取文字；请先完成 OCR 或转写后再导入，未生成不完整资料库。"
        )
    if not sources:
        raise RuntimeError("PDF 没有可提取正文。")
    return {"format": "coctrpg.scenario.sources", "sources": sources}


def main():
    root = Path(__file__).resolve().parent.parent
    binary = Path(os.environ.get("COCTRPG_SCENARIO_CLI", root / "build/coctrpg_scenario"))
    args = sys.argv[1:]
    if not args or args == ["--help"]:
        print("用法：python3 scripts/scenario-tool.py prepare 输入.pdf/md/txt/目录 输出.json")
        print("      python3 scripts/scenario-tool.py list/search/read 资料库.json ...")
        return 0
    if not binary.is_file():
        raise RuntimeError(
            "请先构建独立工具：cmake -S . -B build && "
            "cmake --build build --target coctrpg_scenario -j 4"
        )
    if args[0] == "prepare" and len(args) in (3, 4) and Path(args[1]).suffix.lower() == ".pdf":
        data = extract_pdf(Path(args[1]))
        with tempfile.TemporaryDirectory(prefix="coctrpg-scenario-") as directory:
            source = Path(directory) / "sources.json"
            source.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
            return subprocess.run([str(binary), "prepare", str(source), *args[2:]],
                                  check=False).returncode
    return subprocess.run([str(binary), *args], check=False).returncode


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (RuntimeError, OSError) as error:
        print(f"剧本工具失败：{error}", file=sys.stderr)
        sys.exit(1)
