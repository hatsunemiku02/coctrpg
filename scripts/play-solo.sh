#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

cli_args=()
if [[ "${1:-}" == "--local" && $# == 1 ]]; then
    cli_args=(--local)
elif [[ $# != 0 ]]; then
    printf '用法：bash scripts/play-solo.sh [--local]\n' >&2
    exit 1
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
{
    printf '/card load resources/characters/lin-zhou.json\n'
    if [[ "${1:-}" == "--local" ]]; then
        for rule_file in resources/rules/*.md; do
            printf '/rules load "%s"\n' "$rule_file"
        done
    fi
    cat
} | ./build/coctrpg_cli "${cli_args[@]}"
