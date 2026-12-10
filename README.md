# rtk — Rust Token Killer (dario's fork)

rtk shortens the output of shell commands before an LLM reads it: `git log`,
`cargo test`, `pytest`, `docker ps`, `kubectl get` and a hundred more come back
grouped, deduplicated and truncated, with the failures and the numbers kept.

This is a fork of [rtk-ai/rtk](https://github.com/rtk-ai/rtk) cut down to the
part dario uses: `rtk rewrite` and the filters it routes to. Upstream also ships
agent hook installers, a compression engine with pipelines and plugins, an LLM
proxy and telemetry; none of that is here. Filter improvements from upstream are
taken over by cherry-picking the commits that touch `src/cmds/` and
`src/filters/`.

## How dario uses it

dario vendors this repository at `vendor/rtk`, builds it with its own build and
installs `rtk` beside `dario`. Before running a Bash command, dario's Bash
provider asks rtk for the filtered form of it:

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

`tests/requirements/requirements.py` states, as a black box, what dario needs
from rtk — files keep their bytes, the rewritten command still parses, long
output is shortened, one command's shortening does not eat another's output,
`cmd | head` is not reported as a failure, and the opt-out below is honoured.
Run it against any build:

```bash
python3 tests/requirements/requirements.py target/release/rtk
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
a Rust filter (`make`, `terraform plan`, `helm`, `systemctl status`, `ps`, `jq`,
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
runs their inline tests. The full reference is
[docs/guide/getting-started/configuration.md](docs/guide/getting-started/configuration.md).

## When output was cut

A filter that drops output stores the full text and says how to get it back:

```
[full output: rtk recall <hash>]
```

`rtk recall <hash>` prints it. The store is a SQLite database
(`~/.local/share/rtk/recall.db`), capped in size and age.

## Measuring

Every filtered command is recorded in `~/.local/share/rtk/history.db`.
`rtk gain` reports what was saved — overall, `--daily`, `--weekly`,
`--monthly`, `--history`, `--graph`, `--failures`, `--recalls`, `--watch`
(live), `--format json|csv`. Token counts are estimated as `bytes / 4`; see
[docs/guide/resources/savings-explained.md](docs/guide/resources/savings-explained.md)
for what the percentages do and do not mean, and
[docs/guide/analytics/gain.md](docs/guide/analytics/gain.md) for every view.

Other utilities: `rtk bypass <cmd>` runs a command unfiltered but tracked,
`rtk pipe` filters stdin, `rtk run` executes argv or a script through an
explicit shell.

## Building and testing

```bash
cargo build --release
cargo fmt --all && cargo clippy --all-targets && cargo test --all
python3 tests/requirements/requirements.py target/release/rtk
bash scripts/test-all.sh        # smoke tests against an installed rtk
```

Architecture: [docs/contributing/ARCHITECTURE.md](docs/contributing/ARCHITECTURE.md),
[docs/contributing/TECHNICAL.md](docs/contributing/TECHNICAL.md).

## License

Apache-2.0 — see [LICENSE](LICENSE).
