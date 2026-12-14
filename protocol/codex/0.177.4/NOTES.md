# Codex app-server schema, 0.177.4

Generated 2026-12-14 by the installed binary (`/usr/bin/codex` → `/opt/openai-codex/bin/codex`, `codex-cli 0.177.4`):

```sh
env -i HOME="$HOME" USER="$USER" PATH=/usr/bin:/bin LANG=C.UTF-8 \
  codex app-server generate-json-schema --out protocol/codex/0.177.4/schema
```

Run from `/`, with no project directory and no inherited `CODEX*`/`OPENAI*` variables. `generate-json-schema` is marked `[experimental]` in this version. The output (333 files) holds no paths, account data or credentials. Treat it as valid for 0.177.4 only. Regenerate it into a new version folder for any other release rather than editing these files.

`codex_app_server_protocol.schemas.json` and `codex_app_server_protocol.v2.schemas.json` bundle the same definitions as the per-type files. `v2/` holds the thread/turn API used by the 0.2 adapter.

## Observations relevant to Phase 0

- **Server-to-client requests** (`ServerRequest.json`): `item/commandExecution/requestApproval`, `item/fileChange/requestApproval`, `item/permissions/requestApproval`, `item/tool/requestUserInput`, `mcpServer/elicitation/request`, `item/tool/call`, `account/chatgptAuthTokens/refresh`, `attestation/generate`, and the legacy `applyPatchApproval` and `execCommandApproval`. These are the approval and callback surfaces the adapter must answer.
- **Delegation (E08).** `item/tool/call` lets the host register tools that Codex calls back over the same connection. Registration (`thread/start.dynamicTools`) is experimental: it is absent from this stable schema and needs `initialize.capabilities.experimentalApi: true`. Regenerate with `--experimental` to see it. Verified in E08, see [capabilities](../../../docs/capabilities.md#e08--delegation).
- **Credentials (E06).** `LoginAccountParams` has a `chatgptAuthTokens` variant that passes an access token over JSON-RPC, and the matching `account/chatgptAuthTokens/refresh` server request. Its schema description says: "[UNSTABLE] FOR OPENAI INTERNAL USE ONLY - DO NOT USE." Licode must not use it. The documented open-source path remains the `ACCESS_TOKEN` environment variable with the `openai_chatgpt_plan` provider, which E06 must isolate.
- **Project-scoped surfaces.** `hooks/list`, `skills/list`, `config/read`, `mcpServerStatus/list` and `config/mcpServer/reload` can report or reload effective configuration. E01–E04 should use the read methods as observers.
