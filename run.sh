#!/bin/sh
# Usage: ./run.sh [ollama-model]   Needs: ollama (running), g++ 13+, curl.
# First run downloads the model; after that it works offline.
set -e
cd "$(dirname "$0")"
MODEL=${1:-qwen3.8:27b}
ollama pull "$MODEL"
printf 'FROM %s\nPARAMETER num_ctx 16384\n' "$MODEL" > Modelfile
ollama create essaybot -f Modelfile
g++ -std=c++23 -O2 main.cpp -o essaybot
ESSAYBOT_URL=http://127.0.0.1:11434/v1/chat/completions ESSAYBOT_MODEL=essaybot exec ./essaybot
