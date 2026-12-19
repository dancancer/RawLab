## Summary

- What changed and why:
- Issue(s): `Closes #...` / `Refs #...`

## Source & Base

- **Head SHA**: `<git rev-parse HEAD>`
- **Base branch**: `development` (or `main` / `release/*`)

## Verification Anchor

- **Command(s)**:
  ```sh
  ```
- **Assertion**:
- **Revert-to-red**:

## Platform Coverage

- **Local passed**:
- **Hosted CI (`ci.yml`)**: `contracts` / affected platforms
- **Pending physical device/GPU**:

## Checklist

- [ ] Minimal change; no unrelated refactoring.
- [ ] **High-risk paths & `R-GOV-1`**: If touching [high_risk_paths.py](../scripts/ci/high_risk_paths.py), `/interrogate` review and `test_contract_monotonicity.py` passed on current head/base SHAs.
- [ ] No algorithm or persistence codec duplication outside `lutools` / `Shared/`.
- [ ] Persistence/sync preserves unknown and orthogonal fields across reloads and concurrent saves.
