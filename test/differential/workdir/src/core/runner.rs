//! Command execution skeleton.

use std::process::Command;

pub struct RunOptions {
    pub capture_stdout: bool,
}

impl Default for RunOptions {
    fn default() -> Self {
        Self { capture_stdout: true }
    }
}

pub fn run(mut cmd: Command, _opts: RunOptions) -> std::io::Result<i32> {
    let status = cmd.status()?;
    Ok(status.code().unwrap_or(1))
}
