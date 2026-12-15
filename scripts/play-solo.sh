#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

cli_args=()
local_mode=false
load_directory=""
config_path="config/qwen4.json"
config_explicit=false
debug_mode=false
while [[ $# != 0 ]]; do
    case "$1" in
        --local) local_mode=true; shift ;;
        --debug) debug_mode=true; shift ;;
        --config)
            [[ $# -ge 2 ]] || { printf '缺少模型配置文件。\n' >&2; exit 1; }
            config_path="$2"; config_explicit=true; shift 2 ;;
        --load)
            [[ $# -ge 2 ]] || { printf '缺少存档目录。\n' >&2; exit 1; }
            load_directory="$2"; shift 2 ;;
        *) printf '用法：bash scripts/play-solo.sh [--local | --config 配置文件] [--load 存档目录] [--debug]\n' >&2; exit 1 ;;
    esac
done
if [[ "$local_mode" == true ]]; then
    [[ "$config_explicit" == false ]] || { printf '%s\n' '--local 与 --config 不能同时使用。' >&2; exit 1; }
    cli_args=(--local)
else
    if [[ ! -f "$config_path" ]]; then
        printf '缺少模型配置：%s\n' "$config_path" >&2
        exit 1
    fi
    model_api_key=""
    key_env="$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1])).get("model", {}).get("api_key_env", ""))' "$config_path")"
    if [[ -n "$key_env" ]]; then
        [[ "$key_env" =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]] || { printf 'api_key_env 格式无效。\n' >&2; exit 1; }
        model_api_key="${!key_env-}"
    fi
    if [[ -n "$key_env" && -z "$model_api_key" ]]; then
        if [[ ! -t 0 ]]; then
            printf '请在自己的终端设置 %s 后启动。\n' "$key_env" >&2
            exit 1
        fi
        read -r -s -p "粘贴模型 API Key（${key_env}，输入不显示）：" model_api_key
        printf '\n'
        export "$key_env=$model_api_key"
    fi
    cli_args=(--config "$config_path")
fi
if [[ "$debug_mode" == true ]]; then
    cli_args+=(--debug)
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
