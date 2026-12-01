# Codex with a DGPP model

The DGPP [streamed Responses endpoint](openai-compatibility.md#streamed-responses)
accepts text requests over HTTP/SSE. Codex sends the conversation history
with each request and DGPP reuses the matching rendered prefix. The profile
enables remote compaction through the endpoint's `compaction_trigger`.

1. Enter the Nix dev shell with `nix develop`.
2. Serve Qwen3.8-Flash-Next at `127.0.0.1:18080`. Set the engine's
   `model_alias` to `qwen3.8-flash-next` so requests match the served model ID.
3. Build the catalog entry with the base instructions from the pinned Codex.

   ```bash
   nix build .#codex-catalog --out-link ~/.codex/dgpp-models.json
   ```

4. Copy [the example profile](../deploy/codex-dgpp.example.toml) to
   `~/.codex/dgpp.config.toml` and run `codex --profile dgpp`.

Set the profile's `model_context_window` to match the deployment's context
capacity. Hosted search and connectors are disabled in the example profile.
It uses the original single-Spark setup's unsandboxed execution settings.
