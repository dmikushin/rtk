//! Shared helpers.

pub fn strip_ansi(text: &str) -> String {
    text.replace("\u{1b}[0m", "")
}

pub fn truncate(text: &str, max: usize) -> String {
    if text.chars().count() <= max { text.to_string() } else { text.chars().take(max).collect() }
}
