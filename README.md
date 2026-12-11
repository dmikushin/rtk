# rtk — Rust Token Killer (dario's fork, C++)

rtk shortens the output of shell commands before an LLM reads it: `git log`,
`cargo test`, `pytest`, `docker ps`, `kubectl get` and a hundred more come back
grouped, deduplicated and truncated, with the failures and the numbers kept.

This is a fork of [rtk-ai/rtk](https://github.com/rtk-ai/rtk), written in C++20.
Upstream ships agent hook installers, a compression engine with pipelines and
plugins, an LLM proxy and telemetry; none of that is here. What is here is the
part [dario](https://github.com/dmikushin/free-code) uses: `rtk rewrite` and the
filters it routes to.

The Rust tree was translated file for file — `cpp/PORTING.md` was the contract
and still records how — and the translation was accepted only where it matched
the Rust binary: identical answers on a 545-command `rtk rewrite` corpus, on 31
recorded filter scenarios, and 32/32 of `test/requirements/requirements.py`.

## Build

```bash
git submodule update --init --recursive   # third_party/: PCRE2, fmt, json, toml++, pugixml, FTXUI, utf8proc, googletest
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target rtk -j       # -> build/rtk
```

Dependencies are pinned submodules and build static; SQLite is the amalgamation
rusqlite's `bundled` feature compiles, so both implementations write the same
databases. `-DRTK_BUILD_TESTS=OFF` skips the test suite (dario's build uses it).

## Test

```bash
cmake --build build --target rtk_tests -j
./build/rtk_tests                     # from the repository root
```

The suite is the Rust one, translated: ~3,900 unit tests plus the integration
tests that spawn the built `rtk`. Run it from the repository root — a few tests
name paths relative to the tree, as they did under `cargo test`.

Parity is re-checkable without the Rust binary; the expectations are committed:

```bash
python3 test/differential/diffrun.py rewrite --rtk build/rtk \
    --expect test/differential/rewrite_expected.jsonl
python3 test/differential/diffrun.py compare --rtk build/rtk \
    --cases test/differential/cases --workdir test/differential/workdir
```

## How dario uses it

dario vendors this repository at `vendor/rtk`, builds it with CMake and installs
`rtk` beside `dario`. Before running a Bash command, dario's Bash provider asks
rtk for the filtered form of it:

```bash
rtk rewrite -- 'git status && cargo test'
# rtk git status && rtk cargo test        (exit 0)
```

| Exit | Stdout | Meaning |
|------|--------|---------|
| 0 | the rewritten command | run it instead of the original |
| 1 | nothing | run the original unchanged |

A command whose output goes somewhere other than the reader is never rewritten:
a command substitution (`$(...)`) or a redirect to a file (`ps aux > ps.txt`)
gets exit 1, so the file holds the command's own bytes. Pass `--` before the
command, so that a command which reads as an option (`--help`) is looked up
rather than parsed as one.

`test/requirements/requirements.py` states, as a black box, what dario needs
from rtk — files keep their bytes, the rewritten command still parses, long
output is shortened, one command's shortening does not eat another's output,
`cmd | head` is not reported as a failure, and the opt-out below is honoured.
Run it against any build, with that build on `PATH`:

```bash
PATH="$PWD/build:$PATH" python3 test/requirements/requirements.py build/rtk
```

## Filters

Each filter runs the real command and condenses its output; the exit code of the
command is passed through. `rtk --help` lists them all. The main families:

- **Git and forges**: `git`, `gh`, `glab`, `gt`, `diff`
- **Rust, Go, C/C++**: `cargo`, `go`, `golangci-lint`, `ctest`
- **JavaScript**: `npm`, `npx`, `pnpm`, `bun`, `bunx`, `deno`, `tsc`, `lint`, `prettier`, `vitest`, `jest`, `playwright`, `next`, `ng`, `prisma`
- **Python**: `pytest`, `ruff`, `mypy`, `pip`, `uv`, `sqlfluff`
- **Ruby, PHP, JVM, .NET**: `rake`, `rspec`, `rubocop`, `php`, `phpunit`, `phpstan`, `pest`, `paratest`, `ecs`, `pint`, `phpt`, `gradlew`, `mvn`, `mvnd`, `sbt`, `dotnet`
- **Containers and cloud**: `docker`, `kubectl`, `oc`, `aws`, `psql`, `curl`, `wget`, `nix`
- **Files and search**: `ls`, `tree`, `read` (what `cat`, `head` and `tail` become), `find`, `grep`, `rg`, `ast-grep`, `wc`, `json`, `env`, `log`, `deps`
- **Generic**: `err` and `test` (keep the errors / failures of any command), `summary`, `smart`, `format`

On top of these, `src/filters/*.toml` holds declarative filters for tools without
a C++ filter (`make`, `terraform plan`, `helm`, `systemctl status`, `ps`, `jq`,
…). The TOML DSL is described in [src/filters/README.md](src/filters/README.md).
[docs/guide/resources/what-rtk-covers.md](docs/guide/resources/what-rtk-covers.md)
lists what each command family changes; its examples are checked by a test.

## Configuration

`~/.config/rtk/config.toml` (`rtk config --create` writes the defaults):

```toml
[hooks]
exclude_commands = ["curl", "git rebase"]          # never rewrite these
transparent_prefixes = ["docker exec mycontainer"] # rewrite behind this wrapper
```

`RTK_DISABLED=1 <command>` leaves one command alone. Your own TOML filters go in
`.rtk/filters.toml` (project) or `~/.config/rtk/filters.toml` (user); they are
applied only after `rtk trust`, which records their SHA-256, and `rtk verify`
runs their inline tests.

## Output recovery

Long outputs are capped, and what a cap removed is kept in a content-addressed
store so the reader can ask for it back:

```bash
rtk recall <hash>            # the elided output
rtk recall <hash> --grep x   # only the lines matching x
rtk gain --recalls           # how often a filter's cap sent the reader back
```

## Savings

`rtk gain` reports how much bash output the filters removed, from a local SQLite
database rtk writes as it runs. The figures are `bytes / 4` estimates of output
bytes, not billed tokens.

## Licence

Apache-2.0. See [LICENSE](LICENSE) — the BUSL-1.1 `rtk-engine` and the
`rtk-proxy` daemon of upstream are not part of this fork.
