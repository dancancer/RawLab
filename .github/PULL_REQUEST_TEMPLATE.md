## Summary

- What changed and why:
- Related GitHub Issue(s): `Closes #...` / `Refs #...`

## Source SHA & Target Base

- **Source head SHA**: `<git rev-parse HEAD>`
- **Target base branch**: `development` (or `main` / `release/*`)

## Verification Anchor

> Anchor an observable test that passes with the fix and fails when reverted.

- **Test command(s)**:
  ```sh
  ```
- **Expected / observed assertion**:
- **Revert-to-red evidence**:

## Platform Coverage

- **Local executed & passed**:
- **Hosted CI (`ci.yml`)**: `contracts` / affected platform checks
- **Pending physical hardware / device verification**:

## Risk Checklist

- [ ] Minimal sufficient change; unrelated refactoring avoided.
- [ ] **CODEOWNERS check**: If this PR touches any path listed in [CODEOWNERS](CODEOWNERS), independent/carbon review is bound to the current head/base SHAs.
- [ ] No cross-language algorithm or persistence codec duplication outside `lutools` / `Shared/`.
- [ ] Persistence/sync changes preserve unknown & orthogonal fields across reloads and concurrent saves.
