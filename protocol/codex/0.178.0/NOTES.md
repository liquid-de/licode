# Codex app-server schema, 0.178.0

Generated 2026-12-18 by the installed binary (`codex-cli 0.178.0`), run from `/` with the same clean environment as 0.177.4:

```sh
env -i HOME="$HOME" USER="$USER" PATH=/usr/bin:/bin LANG=C.UTF-8 \
  codex app-server generate-json-schema --out protocol/codex/0.178.0/schema
```

The output holds no paths, account data or credentials. Treat it as valid for 0.178.0 only; regenerate into a new folder for any other release.

## Differences from 0.177.4 that matter to Licode

`tests/test_codex.cpp` (`schemaConformance`) checks every method and parameter field the adapter sends or reads (`licode-core/codex/codexprotocol.h`, `parameterUses()`) against both pinned schemas, so a drop in a newer schema fails the build's tests rather than a live session.

- Every method and field the adapter uses is present and unchanged.
- `CodexErrorInfo` gains spend-limit, policy and capacity values (`sessionBudgetExceeded`, `apiKeySpendLimitExceeded`, `projectSpendLimitExceeded`, `organizationSpendLimitExceeded`, `gatewaySpendLimitExceeded`, `flexUnavailable`, `policyCapacityUnavailable`, `cyberPolicy`, `bioPolicy`, `misalignmentPolicyViolation`, `tooManyDenials`, the object `inferenceHookDenied`). The adapter maps them as provider errors (exit `8`); `unauthorized` stays exit `4`.

## Fixtures

`fixtures/*.jsonl` were recorded with `spikes/codex/workflow.py` against the local mock model (no provider contacted), sanitized as for 0.177.4. `tests/fakecodex.cpp` replays them; see `tests/test_codex.cpp`.

## Evidence

`spikes/evidence/codex/0.178.0/` holds the E01/E04/E06, workflow, E08 and user-home (`spikes/codex/user_home.py`) runs. Results are in [capabilities.md](../../../docs/capabilities.md#codex-0178).
