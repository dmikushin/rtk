# CLAUDE.md

Guidance for Claude Code when working in this repository.

## Project Overview

**rtk (Rust Token Killer)** is a command proxy that minimizes what an LLM reads:
it runs a command, condenses its output — grouping, deduplication, truncation —
and keeps the failures and the numbers. All percentages in this repo measure
bash output, not your bill; there is no tokenizer, `core/tracking.cpp` estimates
tokens as `bytes / 4`.

This is dario's fork, written in C++20: `rtk rewrite` and the filters it routes
to, and nothing else. Upstream's agent hook installers, compression engine,
pipelines, plugins, LLM proxy and telemetry are not here. dario calls
`rtk rewrite -- <cmd>` (exit 0 and a rewritten command, or exit 1) and runs the
result; `test/requirements/requirements.py` is the black-box statement of what
it needs.

The tree is a translation of upstream's Rust, file for file. `PORTING.md` is the
contract: same names, same literals, same order, no redesign. Filter work from
upstream is taken over by cherry-picking, then translated the same way.

## Build and test

```bash
git submodule update --init --recursive   # third_party/
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target rtk -j        # -> build/rtk
cmake --build build --target rtk_tests -j
./build/rtk_tests                          # from the repository root
```

`-DRTK_BUILD_TESTS=OFF` skips the suite (dario's build uses it). A restricted
build compiles only what one change needs, and can reuse prebuilt dependencies:

```bash
cmake -S . -B /tmp/rtk-one -DRTK_PREBUILT_DEPS=/path/to/prebuilt \
      -DRTK_ONLY='src/core/router.cpp' -DRTK_ONLY_TESTS='test/core/router_test.cpp'
```

## Mandatory before any commit

```bash
cargo_does_not_apply=1                     # there is no cargo here
cmake --build build --target rtk_tests -j && ./build/rtk_tests
python3 test/requirements/requirements.py build/rtk   # with build/ on PATH
python3 test/differential/diffrun.py rewrite --rtk build/rtk \
    --expect test/differential/rewrite_expected.jsonl
```

Zero compiler warnings: the build uses `-Wall -Wextra`. A change to a filter is
measured, not asserted — the differential corpus is how.

## Layout

```
src/
├── main.cpp                 ← entry: records argv, resets SIGPIPE, calls rtk::entry
├── cli.cpp                  ← the command line: parsing (clap's behaviour, by hand)
├── cli_dispatch.cpp         ← run_cli / run_run / run_bypass / run_fallback
├── compat/                  ← Rust's std and the crates rtk used, with their semantics
├── core/                    ← config, tracking, tracking DB, recall store, tee,
│                              stream, runner, TOML filter engine, arg_tokenizer,
│                              shell, utils, test_isolation (RTK_TEST only)
├── cmds/<ecosystem>/        ← the filters, one file per tool
├── discover/                ← lexer, rules, registry: what `rtk rewrite` decides
├── hooks/                   ← rtk rewrite, trust/untrust, rtk verify
├── analytics/               ← rtk gain (and its FTXUI dashboard)
├── parser/                  ← shared result shapes for test/lint output
├── filters/*.toml           ← declarative filters, embedded at build time
└── text/                    ← string primitives shared by everything
```

`test/` mirrors `src/`; `test/integration/` holds the tests that spawn the built
binary (they skip when there is no binary, as in a restricted build).
`test/support/` has the shared helpers: `fixture.hpp` for `include_str!` files,
`integration.hpp` for `tests/common/mod.rs`.

## Rules

- **No `unwrap`-style panics in production code.** `rtk::panic` exists for the
  paths Rust panics on; everywhere else return `rtk::Result`.
- **Errors carry context**, as `anyhow` did: `.context("…")` on the way out,
  `RTK_TRY(…)` for `?`.
- **No async**, single-threaded except where Rust used threads (`core::stream`,
  the TUI).
- **A filter never blocks the user**: if filtering fails, pass the raw output
  through (`runner::emit_guarded` and the fallback pattern).
- **Exit codes are the command's**, propagated, never swallowed.
- **Regexes are compiled once**: a function-local `static const rtk::Regex`, the
  `LazyLock` the Rust had.
- Windows is not supported; the code that existed for it was dropped rather than
  translated.

## Useful commands

```bash
rtk --help                       # every subcommand
rtk gain                         # what the filters saved, from the local DB
rtk gain --recalls               # how often a cap sent a reader back
rtk trust                        # enable your own TOML filters
rtk rewrite -- 'git status'      # what a caller gets
```
