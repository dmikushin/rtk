//! A caller that hands a command to `rtk rewrite` must end the option list
//! with `--` first. Without it, a command that reads as an option of
//! `rtk rewrite` itself (`--help`, `-h`) is parsed by clap, which prints usage
//! text and exits 0, the "rewritten" answer, so the caller runs the usage text
//! as the command (#5127).
mod common;

/// The contract callers rely on: after `--`, an option-shaped command
/// is a command to look up, not a flag of `rtk rewrite`, so it gets no
/// rewrite and no usage text.
#[test]
fn rewrite_after_double_dash_treats_an_option_as_the_command() {
    for command in ["--help", "-h"] {
        let output = common::rtk_command()
            .args(["rewrite", "--", command])
            .output()
            .expect("run rtk rewrite");
        assert_ne!(output.status.code(), Some(0), "{command}: {output:?}");
        assert!(output.stdout.is_empty(), "{command}: {output:?}");
    }
}
