// Tests for src/cmds/system/json_cmd.rs.
#include "cmds/system/json_cmd.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/utils.hpp"
#include "support/fixture.hpp"

namespace {

using rtk::cmds::system::json_cmd::detail::compact_json;
using rtk::cmds::system::json_cmd::detail::extract_schema;
using rtk::cmds::system::json_cmd::detail::render_json;
using rtk::cmds::system::json_cmd::detail::validate_json_extension;
using rtk::cmds::system::json_cmd::filter_json_compact;
using rtk::cmds::system::json_cmd::filter_json_string;
using rtk::json::Value;

Value parse(std::string_view s) { return rtk::json::from_str(s).unwrap(); }

void assert_value_truncated(const std::string& payload) {
  const std::string json = fmt::format(R"({{"key": "{}"}})", payload);
  const std::string output = filter_json_compact(json, 5).expect(
      "filter_json_compact must not error on valid JSON");

  EXPECT_TRUE(rtk::str::contains(output, "key"));
  EXPECT_TRUE(rtk::str::contains(output, "...")) << "long string should be truncated, got: " << output;

  const std::vector<std::string_view> parts = rtk::str::split(output, '"');
  ASSERT_GE(parts.size(), 2u) << "output should contain a quoted string value";
  const std::string_view value = parts[1];
  EXPECT_LE(value.size(), 80u) << "truncated value is " << value.size() << " bytes: " << value;
}

}  // namespace

// --- #347: validate_json_extension ---

TEST(json_cmd, test_toml_file_rejected) {
  const rtk::Result<rtk::Unit> result = validate_json_extension(rtk::Path("config.toml"));
  ASSERT_TRUE(result.is_err());
  EXPECT_TRUE(rtk::str::contains(result.error().to_string(), "not a JSON file"));
  EXPECT_TRUE(rtk::str::contains(result.error().to_string(), "TOML"));
}

TEST(json_cmd, test_cargo_toml_suggests_deps) {
  const rtk::Result<rtk::Unit> result = validate_json_extension(rtk::Path("Cargo.toml"));
  ASSERT_TRUE(result.is_err());
  EXPECT_TRUE(rtk::str::contains(result.error().to_string(), "rtk deps"));
}

TEST(json_cmd, test_yaml_file_rejected) {
  const rtk::Result<rtk::Unit> result = validate_json_extension(rtk::Path("config.yaml"));
  ASSERT_TRUE(result.is_err());
  EXPECT_TRUE(rtk::str::contains(result.error().to_string(), "YAML"));
}

TEST(json_cmd, test_json_file_accepted) {
  EXPECT_TRUE(validate_json_extension(rtk::Path("data.json")).is_ok());
}

TEST(json_cmd, test_unknown_extension_accepted) {
  EXPECT_TRUE(validate_json_extension(rtk::Path("data.xyz")).is_ok());
}

TEST(json_cmd, test_no_extension_accepted) {
  EXPECT_TRUE(validate_json_extension(rtk::Path("Makefile")).is_ok());
}

TEST(json_cmd, test_extract_schema_simple) {
  const Value json = parse(R"({"name": "test", "count": 42})");
  const std::string schema = extract_schema(json, 0, 5);
  EXPECT_TRUE(rtk::str::contains(schema, "name"));
  EXPECT_TRUE(rtk::str::contains(schema, "string"));
  EXPECT_TRUE(rtk::str::contains(schema, "int"));
}

TEST(json_cmd, test_extract_schema_array) {
  const Value json = parse(R"({"items": [1, 2, 3]})");
  const std::string schema = extract_schema(json, 0, 5);
  EXPECT_TRUE(rtk::str::contains(schema, "items"));
  EXPECT_TRUE(rtk::str::contains(schema, "(3)"));
}

TEST(json_cmd, test_compact_parses_bom_prefixed_json) {
  const std::string json = "\xEF\xBB\xBF{\"name\": \"test\", \"count\": 42}";
  const std::string output = filter_json_compact(json, 5).expect("BOM-prefixed JSON must parse");
  EXPECT_TRUE(rtk::str::contains(output, "name"));
  EXPECT_TRUE(rtk::str::contains(output, "42"));
  // Same input without BOM produces identical output.
  EXPECT_EQ(output, filter_json_compact(rtk::str::slice(json, 3), 5).unwrap());
}

TEST(json_cmd, test_schema_parses_bom_prefixed_json) {
  const std::string json = "\xEF\xBB\xBF{\"name\": \"test\", \"count\": 42}";
  const std::string output = filter_json_string(json, 5).expect("BOM-prefixed JSON must parse");
  EXPECT_TRUE(rtk::str::contains(output, "string"));
  EXPECT_TRUE(rtk::str::contains(output, "int"));
  EXPECT_EQ(output, filter_json_string(rtk::str::slice(json, 3), 5).unwrap());
}

TEST(json_cmd, test_render_json_fallback_strips_bom_when_filtered_is_larger) {
  // A minified BOM-prefixed package.json: compact_json pretty-prints
  // with indentation, so `filtered` ends up larger than the minified
  // raw and never_worse falls back to raw. If that comparison (and the
  // returned string) still carries the BOM, `rtk json foo.json | jq .`
  // fails to parse — the exact bug this fix closes.
  const std::string raw = "\xEF\xBB\xBF{\"a\":1,\"b\":2,\"c\":3,\"d\":4,\"e\":5}";
  const std::string_view stripped = rtk::core::utils::strip_leading_bom(raw);

  const auto rendered = render_json(raw, 5, false).expect("must render");

  // Sanity: this exercises the raw-fallback path (a zero-copy borrow
  // of the stripped content), not the filtered/owned one.
  EXPECT_TRUE(rendered.borrowed) << "raw fallback should borrow, not allocate: " << rendered.text;
  EXPECT_EQ(rendered.text, stripped) << "expected the raw (BOM-stripped) fallback";
  EXPECT_FALSE(rtk::str::starts_with(rendered.text, "\xEF\xBB\xBF"))
      << "fallback output must not carry a BOM into piped output";
  EXPECT_TRUE(rtk::json::from_str(rendered.text).is_ok()) << "fallback output must parse as JSON";
}

TEST(json_cmd, test_compact_truncates_pure_multibyte_string) {
  assert_value_truncated(rtk::str::repeat("日本語テスト", 85));
}

TEST(json_cmd, test_compact_truncates_mixed_ascii_multibyte_string) {
  assert_value_truncated(rtk::str::repeat("a", 76) + rtk::str::repeat("日本語", 5));
}

TEST(json_cmd, test_keys_only_never_prints_values) {
  // `--keys-only` promises to strip values, but never_worse used to hand
  // the raw JSON back whenever the schema was longer — printing the very
  // values the flag exists to hide. Short values make that the common
  // case, so a small config or credential file leaked while a large one
  // did not. Assert on quotes: these keys print bare, so a `"` anywhere
  // in the output can only have come from a raw value.
  std::vector<std::string> parts;
  for (size_t i = 0; i < 11; ++i) parts.push_back(fmt::format("\"k{}\":\"v{}\"", i, i));
  const std::string short_values = fmt::format("{{{}}}", rtk::str::join(parts, ","));

  for (const std::string& raw : {std::string(R"({"a":1,"b":"secretvalue","c":3})"), short_values}) {
    const auto shown = render_json(raw, 5, true).expect("must render");
    EXPECT_FALSE(rtk::str::contains(shown.text, '"'))
        << "keys-only output quoted a value: " << shown.text;
    EXPECT_TRUE(rtk::str::contains(shown.text, "string")) << "expected a schema, got: " << shown.text;
  }
}

TEST(json_cmd, test_keys_only_schema_is_no_longer_than_input) {
  for (const std::string& raw :
       {std::string(R"({"a":1,"b":"secretvalue","c":3})"),
        std::string(R"({"a":{"b":{"c":{"d":"deep"}}}})")}) {
    const auto shown = render_json(raw, 5, true).expect("must render");
    EXPECT_LE(shown.text.size(), raw.size())
        << "schema is " << shown.text.size() << " B for a " << raw.size() << " B input: " << shown.text;
    EXPECT_FALSE(rtk::str::contains(shown.text, '"'))
        << "keys-only output quoted a value: " << shown.text;
  }
}

TEST(json_cmd, test_keys_only_prints_schema_where_never_worse_would_pick_raw) {
  // Short values make the schema the longer output; never_worse would
  // print these inputs verbatim, values included.
  const std::vector<std::pair<std::string, std::string>> cases = {
      {R"({"cc":"FR","n":"3","ok":"Y"})", "{cc:string,n:string,ok:string}"},
      {"[1,2]", "[int] (2)"},
  };
  for (const auto& [raw, expected] : cases) {
    EXPECT_EQ(rtk::core::guard::never_worse(raw, expected), raw) << "guard premise for " << raw;
    const auto shown = render_json(raw, 5, true).expect("must render");
    EXPECT_EQ(shown.text, expected) << "for " << raw;
  }
}

TEST(json_cmd, test_keys_only_schema_beats_real_captures) {
  for (const std::string& raw : {rtk::test::fixture("tests/fixtures/glab_mr_list_raw.json"),
                                 rtk::test::fixture("tests/fixtures/ast_grep_lazylock_raw.json")}) {
    const auto shown = render_json(raw, 5, true).expect("must render");
    EXPECT_LT(shown.text.size() * 2, raw.size())
        << "schema is " << shown.text.size() << " B for a " << raw.size() << " B capture";
    EXPECT_FALSE(rtk::str::contains(shown.text, '"'))
        << "keys-only output quoted a value: " << shown.text;
  }
}

TEST(json_cmd, test_keys_only_key_cap_never_reports_zero) {
  auto make = [](size_t n) {
    std::vector<std::string> parts;
    for (size_t i = 0; i < n; ++i) parts.push_back(fmt::format("\"k{:02}\":1", i));
    return fmt::format("{{{}}}", rtk::str::join(parts, ","));
  };

  const std::string sixteen = filter_json_string(make(16), 5).expect("16-key object must parse");
  EXPECT_EQ(rtk::str::matches_count(sixteen, ":int"), 16u) << sixteen;
  EXPECT_FALSE(rtk::str::contains(sixteen, "+0")) << "16-key object reported an empty cap: " << sixteen;

  const std::string seventeen = filter_json_string(make(17), 5).expect("17-key object must parse");
  EXPECT_EQ(rtk::str::matches_count(seventeen, ":int"), 16u) << seventeen;
  EXPECT_TRUE(rtk::str::contains(seventeen, "...+1"))
      << "17-key object should show 16 keys plus +1: " << seventeen;
}

TEST(json_cmd, test_keys_only_quotes_keys_that_read_as_syntax) {
  // Rust's raw strings are `r#"..."#`; `)"` appears in several, so the C++ raw strings take
  // `re` as their delimiter throughout.
  const std::vector<std::pair<std::string, std::string>> cases = {
      {R"re({"user_id":1,"a.b":2})re", "{a.b:int,user_id:int}"},
      {R"re({"a":{"b":1,"c":1}})re", "{a:{b:int,c:int}}"},
      {R"re({"a":{"b:int,c":1}})re", R"re({a:{"b:int,c":int}})re"},
      {R"re({"a,b":1})re", R"re({"a,b":int})re"},
      // A key that reads as syntax is quoted and keeps its own bytes.
      {R"re({" }":1})re", R"re({" }":int})re"},
      {R"re({"}" :1})re", R"re({"}":int})re"},
      {R"re({"[x]":1})re", R"re({"[x]":int})re"},
      {R"re({"a\nb":1})re", R"re({"a\nb":int})re"},
      {R"re({"a b":1})re", R"re({"a b":int})re"},
      {R"re({"a\u0001b":1})re", R"re({"a\u0001b":int})re"},
      {R"re({"a\"b":1})re", R"re({"a\"b":int})re"},
      {R"re({"a\\b":1})re", R"re({"a\\b":int})re"},
      {R"re({"":1})re", R"re({"":int})re"},
      {R"re({"...+3":1})re", R"re({"...+3":int})re"},
      {R"re({"say \"hi\"":1})re", R"re({"say \"hi\"":int})re"},
      {R"re({"https://x.io:443":1})re", R"re({"https://x.io:443":int})re"},
  };
  for (const auto& [raw, expected] : cases) {
    const std::string shown = filter_json_string(raw, 5).expect("must parse");
    EXPECT_EQ(shown, expected) << "for " << raw;
  }
}
