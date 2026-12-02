# Codex with a DGPP model

On a DGX Spark with the `nvidia/Qwen3.8-Flash-Next-FP4-Local` checkpoint
in the local Hugging Face cache, start the single-Spark server with:

```bash
nix run .#serve-fp4-local
```

The app serves in the foreground at `127.0.0.1:18080` with the model alias
used by the profile below. It uses `nixglhost` when available on `PATH` to
load the host NVIDIA driver. Additional `dgpp-serve` flags can follow `--`.

The DGPP [streamed Responses endpoint](openai-compatibility.md#streamed-responses)
accepts text requests over HTTP/SSE. Codex sends the conversation history
with each request and DGPP reuses the matching rendered prefix. The profile
enables remote compaction through the endpoint's `compaction_trigger`.

On the machine where Codex runs, install the profile and model catalog once:

```bash
nix run .#install-codex-profile
```

The installer works on x86-64 and aarch64 Linux and preserves existing
files. It writes `dgpp.config.toml` and `dgpp-models.json` into `CODEX_HOME`
(default `~/.codex`). With the Spark serving locally or forwarded to the
client's loopback port 18080 over SSH, run `codex --profile dgpp`.

Set the profile's `model_context_window` to match the deployment's context
capacity. Hosted search and connectors are disabled in the example profile.
It uses the original single-Spark setup's unsandboxed execution settings.
