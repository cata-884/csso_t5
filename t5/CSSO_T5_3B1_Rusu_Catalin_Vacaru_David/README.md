# Kit - Assignment 5 (Win32 LLM client)

Requires Python 3.10 or later (standard library only) and Windows 10/11. Administrator privileges are not required.

| File | Purpose |
|---|---|
| `mock_llm.py` | Local HTTP server compatible with a subset of Chat Completions (OpenAI); listens only on `127.0.0.1` |
| `prompts.txt` | Input for `t5 batch` (one scenario per line) |
| `check_t5.py` | Automated checker: compares client output with the server log |
| `experiment_rules.py` | T5 rules for the common experiment checker (`../check_experiments.py T5`) |
| `cjson/` | cJSON 1.7 (MIT licence), an optional JSON library |
| `../../Examples/M05A/` | Tested examples from Module 5A: `winhttp_get.c`, `winhttp_post_json.c`, `winhttp_stream.c` (streaming, retries; it also shows asynchronous cancellation, which the assignment does not require), `secrets.c`, `csso_net.h` |

`generate_t5_sandbox.py` and the server's agent and concurrency scenarios belong to optional extensions; the assignment does not use them.

## Starting

```text
python mock_llm.py
```

The server displays the API key (default: `csso-t5-local-key`) and log path (`C:\Faculty\CSSO\T5\server\journal.jsonl`). Options: `--port`, `--key`, `--base`, `--journal`.
To list scenarios and expected results: `GET http://127.0.0.1:8765/csso/t5/scenarios`, with authentication headers.

## Checking

After running the commands in the specification (`models`, `batch` and `report`):

```text
python check_t5.py
```

Each `[OK]`/`[FAIL]` line includes a test code (`T5.3b` belongs to marking-scheme item T5.3).
The checker does not automatically test an incorrect key, console output or resource cleanup.

To start again from scratch, stop the server, delete `C:\Faculty\CSSO\T5\server\`, `metrics.tsv`, `transcripts\` and the reports, then restart.

## Experiment (E1)

With the server running without options:

```text
t5 experiment ttft
cd ..
python check_experiments.py T5 --md <path to EXPERIMENTS.md>
```

The checker reads `C:\Faculty\CSSO\T5\experiments.tsv` and the server log (`X-CSSO-Experiment` header). It checks the repetitions of each read strategy, that TTFT does not exceed the total time, that every repetition reached the server on the `slow` scenario, and handle cleanup. Do not delete the log between running the experiment and checking it. The experiment takes approximately two minutes.

## Compiling examples

```text
cl /W4 /utf-8 winhttp_get.c winhttp.lib
cl /W4 /utf-8 /I..\cjson winhttp_stream.c ..\cjson\cJSON.c winhttp.lib bcrypt.lib
```

## Limitations

The server is not a language model: its responses are deterministic and intended solely for testing the client. Do not expose it to the network.
