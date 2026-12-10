// Tests for cmds/system/local_llm.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/system/local_llm.rs. Inputs and assertions are the Rust ones.
#include <gtest/gtest.h>

#include <string>

#include "cmds/system/local_llm.hpp"
#include "compat/str.hpp"
#include "core/filter.hpp"

namespace {

using rtk::cmds::system::local_llm::detail::analyze_code;
using rtk::core::filter::Language;

TEST(local_llm, test_rust_analysis) {
  const std::string code = R"(
use anyhow::Result;
use std::fs;

pub struct Config {
    name: String,
}

pub fn load_config() -> Result<Config> {
    Ok(Config { name: "test".into() })
}

fn helper() {}
)";
  const auto summary = analyze_code(code, Language::Rust);
  EXPECT_TRUE(rtk::str::contains(summary.line1, "Rust"));
  EXPECT_TRUE(rtk::str::contains(summary.line1, "fn"));
}

TEST(local_llm, test_python_analysis) {
  const std::string code = R"(
import json
from pathlib import Path

class Config:
    def __init__(self, name):
        self.name = name

def load_config():
    return Config("test")
)";
  const auto summary = analyze_code(code, Language::Python);
  EXPECT_TRUE(rtk::str::contains(summary.line1, "Python"));
}

}  // namespace
