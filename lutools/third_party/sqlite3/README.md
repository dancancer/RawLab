# SQLite3 Amalgamation

SQLite3 amalgamation from version 3.54.1 (`sqlite-amalgamation-3540100`):
https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip

SHA-256: `0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9`
SHA3-256: `92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30`

Local repository hygiene adjustment (zero executable code changes):
- Comment-only documentation examples in `sqlite3.c` and `sqlite3.h` had literal
  example user-home path prefixes neutralized (replaced leading-slash user-home
  examples with `<home>/fred`, `<home>/user1`, `<Users>/me`, and `<home>/bill`)
  so `scripts/ci/test_repo_paths.py` passes without altering any C code or
  upstream Public Domain licensing.

The author's Public Domain dedication and blessing are retained in `NOTICE` and in the headers.
Only `sqlite3.c`, `sqlite3.h`, and `sqlite3ext.h` are vendored (`shell.c` is excluded).
The `rawlab_sqlite3` OBJECT library compiles this dependency into `sony2fuji_core` and `sony2fuji`.
