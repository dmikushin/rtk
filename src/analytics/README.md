# Analytics

> See also [docs/contributing/TECHNICAL.md](../../docs/contributing/TECHNICAL.md) for the full architecture overview

## Scope

**Read-only dashboards** over the tracking database. Queries the recorded bash output reduction. Never modifies the tracking DB.

Owns: `rtk gain` (`gain.rs`, text and export views; `gain_tui.rs`, the `--watch` dashboard).

Does **not** own: recording token savings (that's `core/tracking` called by `cmds/`), or command filtering itself (that's `cmds/`).

Boundary rule: if a new module writes to the DB, it belongs in `core/` or `cmds/`, not here.

## Purpose
Bash output reduction analytics. The stored percentages measure output bytes; token counts are `bytes / 4` estimates, not billed tokens.

These modules read from the SQLite tracking database to produce reports and the live dashboard.

## Adding New Functionality
To add a new analytics view: (1) create a new `*_cmd.rs` file in this directory, (2) query `core/tracking` for the metrics you need using the existing `TrackingDb` API, (3) register the command in `lib.rs` under the `Commands` enum, and (4) add `#[cfg(test)]` unit tests with sample tracking data. Analytics modules should be read-only against the tracking database and never modify it.
