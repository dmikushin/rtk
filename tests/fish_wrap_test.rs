//! End-to-end coverage for the `rtk run --shell fish -c '<script>'` form:
//! `rtk rewrite` never produces it, its quoting round-trips under POSIX and
//! fish host layers, and `rtk run` executes the wrapped script.

mod common;

#[cfg(unix)]
mod unix {
    use std::process::{Command, Output};

    fn rtk() -> Command {
        crate::common::rtk_command()
    }

    /// An isolated home carrying the rule files the test names, each written at
    /// `(relative path, contents)`.
    ///
    /// The wrap is opt-in, so every home here turns it on: these tests are
    /// about what the wrap does once a user asks for it.
    /// `the_hook_does_not_wrap_unless_asked_to` covers the default.
    fn home_with(files: &[(&str, &str)]) -> tempfile::TempDir {
        home_with_wrap(files, Some(true))
    }

    /// [`home_with`], with `hooks.wrap_fish_scripts` set to `enabled` — or the
    /// config left absent entirely when it is `None`.
    fn home_with_wrap(files: &[(&str, &str)], enabled: Option<bool>) -> tempfile::TempDir {
        let home = tempfile::tempdir().expect("create isolated home");
        if let Some(enabled) = enabled {
            // dirs::config_dir() resolves differently per platform; cover both.
            for dir in [
                home.path().join("Library/Application Support/rtk"),
                home.path().join("rtk"),
            ] {
                std::fs::create_dir_all(&dir).expect("create config dir");
                std::fs::write(
                    dir.join("config.toml"),
                    format!("[hooks]\nwrap_fish_scripts = {enabled}\n"),
                )
                .expect("write config");
            }
        }
        for (path, contents) in files {
            let target = home.path().join(path);
            std::fs::create_dir_all(target.parent().expect("rule file has a parent"))
                .expect("create rule dir");
            std::fs::write(&target, contents).expect("write rule file");
        }
        home
    }

    fn wrapped(output: &Output) -> bool {
        String::from_utf8_lossy(&output.stdout).contains("rtk run --shell fish")
    }

    const FISH_CHAIN: &str = "test -d src; and git status";

    /// `rtk rewrite` never wraps: the delegates that shell out to it apply
    /// exit 3 without prompting, and OpenClaw matches its own exec checks
    /// against the returned string.
    #[test]
    fn rtk_rewrite_never_wraps() {
        let home = home_with(&[]);
        let output = rtk()
            .args(["rewrite", FISH_CHAIN])
            .current_dir(home.path())
            .env("HOME", home.path())
            .env("XDG_CONFIG_HOME", home.path())
            .output()
            .expect("run rtk rewrite");
        assert!(
            !wrapped(&output),
            "rtk rewrite must never wrap: {}",
            String::from_utf8_lossy(&output.stdout)
        );
    }

    /// Mirror of `fish_script::escape_single_quoted` — tests/ cannot reach
    /// crate internals, and duplicating one replace keeps this test honest
    /// about what the emitted command actually contains.
    fn escape_single_quoted(script: &str) -> String {
        script.replace('\'', "'\\''")
    }

    #[test]
    fn wrapped_quoting_round_trips_under_posix_and_fish_hosts() {
        // The `%s\n` carries a lone backslash inside single quotes: literal
        // under both POSIX and fish, so it must arrive byte-identical (unlike
        // `\\`/`\'`, which the wrapper vetoes upstream).
        let script = "if test -d src\n  printf '%s\\n' 'a b'\nelse\n  echo missing\nend";
        let probe = format!("printf '%s' '{}'", escape_single_quoted(script));

        for shell in ["sh", "zsh", "fish"] {
            let Ok(shell_path) = which::which(shell) else {
                continue;
            };
            // Through `native_command`: `fish -c` sources the user's
            // `config.fish`, and anything it prints would land on the stdout
            // compared here byte for byte.
            let output =
                crate::common::native_command(shell_path.to_str().expect("shell path is UTF-8"))
                    .args(["-c", &probe])
                    .output()
                    .unwrap_or_else(|e| panic!("run {shell}: {e}"));
            assert!(output.status.success(), "{shell} must parse the wrapping");
            assert_eq!(
                String::from_utf8_lossy(&output.stdout),
                script,
                "script must arrive byte-identical through a {shell} host layer"
            );
        }
    }

    /// Both branches assert: with `fish` the wrapped script executes and
    /// propagates its exit code, without it `rtk run --shell fish` reports
    /// exit 127 rather than appear to have run. This is the one case that runs
    /// a wrapped script instead of only emitting one, and CI installs `fish` on
    /// Linux and macOS.
    #[test]
    fn wrapped_multiline_fish_script_executes_and_propagates_exit_code() {
        let script = "if test -d /\n  echo yes\nelse\n  echo no\nend";
        let Ok(fish) = which::which("fish") else {
            let output = rtk()
                .args(["run", "--shell", "fish", "-c", script])
                .output()
                .expect("run rtk run");
            assert_eq!(
                output.status.code(),
                Some(127),
                "an unresolvable shell must report, not run"
            );
            assert!(output.stdout.is_empty());
            return;
        };

        let direct = crate::common::native_command(fish.to_str().expect("fish path is UTF-8"))
            .args(["-c", script])
            .output()
            .expect("run fish directly");
        let wrapped = rtk()
            .args(["run", "--shell", "fish", "-c", script])
            .output()
            .expect("run rtk run");

        assert!(wrapped.status.success());
        assert!(
            !direct.stdout.is_empty(),
            "the compared output must be real"
        );
        assert_eq!(
            wrapped.stdout, direct.stdout,
            "output must match direct fish"
        );

        let status = rtk()
            .args(["run", "--shell", "fish", "-c", "exit 2"])
            .status()
            .expect("run rtk run");
        assert_eq!(status.code(), Some(2), "child exit code must propagate");
    }
}
