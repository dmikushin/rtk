//! Shell command analysis behind `rtk rewrite`: the lexer, the rewrite rules and the registry that classifies a command against them.

pub mod fish_script;
pub mod lexer;
pub mod registry;
pub mod rules;
pub(crate) mod shell_wrapper;
