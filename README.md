# EssayBot (C++23)
Needs Linux, macOS or WSL, GCC 13+ (or a recent Clang), and `curl` for API mode.

    g++ -std=c++23 -O2 main.cpp -o essaybot
    ./essaybot                 # chat (offline coach)
    ./essaybot --serve 8080    # local HTTP API
    curl -d 'braided outline' http://127.0.0.1:8080/chat

## LLM mode (OpenAI-style chat completions endpoint)
Local model, stays offline (e.g. Ollama, with a model you have already pulled):

    export ESSAYBOT_URL=http://127.0.0.1:11434/v1/chat/completions
    export ESSAYBOT_MODEL=<your-model-name>

Hosted API: set ESSAYBOT_URL, ESSAYBOT_MODEL and ESSAYBOT_KEY from your provider.
If a request fails, the built-in coach answers instead.

Limits: the built-in coach is keyword-based, not a language model. The HTTP API
listens on localhost only, handles one request at a time and keeps no history.

## Prompts
`prompts/` holds a base coach prompt and one per essay style. Paste base.txt, then a style file. Only system.txt is loaded automatically.

## One-command setup (pretrained model via Ollama)
    ./run.sh                    # qwen3.8:27b, about 32 GB memory
    ./run.sh gpt-oss:20b        # about 16 GB
    ./run.sh deepseek-r1:70b    # about 64 GB
`prompts/system.txt` is the coach prompt, loaded automatically (override with ESSAYBOT_PROMPT;
run from this folder). No training or fine-tuning is done here. The coaching rules are
instructions to the model and can be broken, so check replies before student use.
The built-in offline coach does not review drafts.

## Legal scholar mode
    ESSAYBOT_PROMPT=prompts/legal-scholar.txt ./run.sh
Not legal advice. The model can invent citations, so verify every authority.
