# hooks

> See also [docs/contributing/TECHNICAL.md](../../docs/contributing/TECHNICAL.md) for the full architecture overview.

The name is upstream's: there it was the agent-hook layer. In this fork it holds
the three commands that sit between a caller and the filters.

- `rewrite_cmd.rs` — `rtk rewrite -- <cmd>`. Prints the RTK form of a command
  and exits 0, or prints nothing and exits 1. A command with a command
  substitution or a file-target redirect is never rewritten
  (`discover::lexer::contains_unattestable_construct`); everything else goes to
  `discover::registry::rewrite_command` with `[hooks] exclude_commands` and
  `transparent_prefixes` from `config.toml`. It also counts a read of a
  tee-mode recovery file (`tail`, `cat`, `grep`, … on a file in the tee
  directory) as a recall, for `rtk gain --recalls`.
- `trust.rs` — `rtk trust` / `rtk untrust`. A project `.rtk/filters.toml` or
  the user `~/.config/rtk/filters.toml` is applied only once its SHA-256 has
  been recorded; a changed file needs trusting again.
  `RTK_TRUST_PROJECT_FILTERS=1` overrides this for CI.
- `verify_cmd.rs` — `rtk verify`: runs the inline tests of the TOML filters.

The rewrite rules themselves live in `src/discover/` (lexer, registry, rules);
the filters they route to live in `src/cmds/` and `src/filters/`.
