//! A stand-in crate the differential corpus runs its commands against.

pub mod core;
pub mod cmds;

pub fn entry() -> i32 {
    0
}

#[cfg(test)]
mod tests {
    #[test]
    fn entry_returns_zero() {
        assert_eq!(super::entry(), 0);
    }
}
