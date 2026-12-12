#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

cli_args=()
local_mode=false
load_directory=""
while [[ $# != 0 ]]; do
    case "$1" in
        --local) local_mode=true; shift ;;
        --load)
            [[ $# -ge 2 ]] || { printf '缺少存档目录。\n' >&2; exit 1; }
            load_directory="$2"; shift 2 ;;
        *) printf '用法：bash scripts/play-solo.sh [--local] [--load 存档目录]\n' >&2; exit 1 ;;
    esac
done
if [[ "$local_mode" == true ]]; then
    cli_args=(--local)
else
    if [[ ! -f config/local.json ]]; then
        printf '缺少 config/local.json，请先按 AI-CoC单人测试说明.md 配置。\n' >&2
        exit 1
    fi
    if [[ -z "${ARK_API_KEY:-}" ]]; then
        if [[ ! -t 0 ]]; then
            printf '请在自己的终端设置 ARK_API_KEY 后启动。\n' >&2
            exit 1
        fi
        read -r -s -p '粘贴火山方舟 API Key（输入不显示）：' ARK_API_KEY
        printf '\n'
        export ARK_API_KEY
    fi
    cli_args=(--config config/local.json)
fi

cmake -S . -B build -DCOCTRPG_ENABLE_FTS5=ON
cmake --build build -j 4
if [[ "$local_mode" == true ]]; then
    for rule_file in resources/rules/*.md; do
        cli_args+=(--command "/rules load \"$rule_file\"")
    done
fi
if [[ -n "$load_directory" ]]; then
    # 控制台接受双引号转义，目录只作为命令参数。
    escaped_directory="${load_directory//\\/\\\\}"
    escaped_directory="${escaped_directory//\"/\\\"}"
    cli_args+=(--command "/load \"$escaped_directory\"")
else
    cli_args+=(--command "/card load resources/characters/lin-zhou.json")
fi
exec ./build/coctrpg_cli "${cli_args[@]}"
