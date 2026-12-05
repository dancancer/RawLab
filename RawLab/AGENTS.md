# RawLab iOS

Run commands from the repository root.

- `xcodebuild ... build-for-testing` compiles targets without executing UI tests.
- `bash RawLab/tests/editor-ui.sh` requires `IOS_SIMULATOR_UDID` pointing to a fresh, dedicated simulator pre-seeded with its Photos fixture — never target a daily-use simulator.
- Report compilation, executed tests, skipped coverage, and missing fixtures separately.
