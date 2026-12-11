// rtk::json against serde_json 1.0.154 with `preserve_order`.
//
// The expected values in Json.SerdeJsonCases come from a Rust program, not
// from nlohmann: every input was run through serde_json::from_str::<Value>,
// to_string and to_string_pretty, and the errors are serde_json's own Messages.
// The fixture is test/fixtures/json_serde_cases.inc; its strings are JSON
// string literals, so the rows initialise as C++ string literals unchanged
// (JSON's \u001b is not a C++ escape, and a C++ \x would swallow the next
// character).
//
// The float layout has a second, much larger check: Json.FloatLayoutMatchesSerde
// spot-checks the boundary values where serde_json's fixed/exponent window and
// its ".0" suffix matter (1e15, 1e16, 1e-5, 1e21, -0.0, ...), each expected
// string taken verbatim from serde_json.
#include "compat/json.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using rtk::json::Value;

struct Case {
  std::string input;
  std::string compact;
  std::string pretty;
  std::string error;
};

using namespace std::string_literals;  // NOLINT(google-build-using-namespace)

const Case kCases[] = {
#include "fixtures/json_serde_cases.inc"
};

Value num(double v) { return Value(v); }
Value num_i64(int64_t v) { return Value(v); }
Value num_u64(uint64_t v) { return Value(v); }

std::string compact(const Value& v) { return rtk::json::to_string(v); }
std::string pretty(const Value& v) { return rtk::json::to_string_pretty(v); }

}  // namespace

TEST(Json, SerdeJsonCases) {
  ASSERT_GT(sizeof(kCases) / sizeof(kCases[0]), 100u);
  for (const Case& c : kCases) {
    auto r = rtk::json::from_str(c.input);
    std::string where = "input: " + c.input + " error: [" + c.error + "]";
    if (c.error[0] != '\0') {
      ASSERT_TRUE(r.is_err()) << where;
      EXPECT_EQ(r.error().to_string(), c.error) << where;
      continue;
    }
    ASSERT_TRUE(r.is_ok()) << where << " -> " << r.error().to_string();
    EXPECT_EQ(compact(r.value()), c.compact) << where;
    EXPECT_EQ(pretty(r.value()), c.pretty) << where;
  }
}

// The float cases serde_json's (zmij) formatter decides: the digits come from
// the shortest round-trip representation and the layout from zmij's rule that
// -5 <= exponent <= 15 uses the fixed form with a trailing ".0" when the value
// has no fractional part. Every expectation below is serde_json's output.
TEST(Json, FloatLayoutMatchesSerde) {
  EXPECT_EQ(compact(num(1.0)), "1.0");
  EXPECT_EQ(compact(num(-1.0)), "-1.0");
  EXPECT_EQ(compact(num(0.0)), "0.0");
  EXPECT_EQ(compact(num(-0.0)), "-0.0");
  EXPECT_EQ(compact(num(0.1)), "0.1");
  EXPECT_EQ(compact(num(1.5)), "1.5");
  EXPECT_EQ(compact(num(100.0)), "100.0");
  EXPECT_EQ(compact(num(3.141592653589793)), "3.141592653589793");
  // 1e15 is still fixed; 1e16 is not.
  EXPECT_EQ(compact(num(1e15)), "1000000000000000.0");
  EXPECT_EQ(compact(num(1e16)), "1e+16");
  EXPECT_EQ(compact(num(1e17)), "1e+17");
  EXPECT_EQ(compact(num(1e20)), "1e+20");
  EXPECT_EQ(compact(num(1e21)), "1e+21");
  // 1e-5 is fixed, 1e-6 is not; 1e-7 and 1e-6 both print with an exponent.
  EXPECT_EQ(compact(num(1e-4)), "0.0001");
  EXPECT_EQ(compact(num(1e-5)), "0.00001");
  EXPECT_EQ(compact(num(1e-6)), "1e-6");
  EXPECT_EQ(compact(num(1e-7)), "1e-7");
  EXPECT_EQ(compact(num(12345678.9)), "12345678.9");
  EXPECT_EQ(compact(num(1234567890123456.7)), "1234567890123456.8");
  EXPECT_EQ(compact(num(9007199254740993.0)), "9007199254740992.0");
  EXPECT_EQ(compact(num(1.7976931348623157e308)), "1.7976931348623157e+308");
  EXPECT_EQ(compact(num(5e-324)), "5e-324");
  EXPECT_EQ(compact(num(2.2250738585072014e-308)), "2.2250738585072014e-308");
  EXPECT_EQ(compact(num(1e100)), "1e+100");
  EXPECT_EQ(compact(num(-1.5e-10)), "-1.5e-10");
  // Large and small integers keep their type; only a float prints as one.
  EXPECT_EQ(compact(num_u64(18446744073709551615ULL)), "18446744073709551615");
  EXPECT_EQ(compact(num_i64(-9223372036854775807LL - 1)), "-9223372036854775808");
  EXPECT_EQ(compact(num_i64(9223372036854775807LL)), "9223372036854775807");
  EXPECT_EQ(compact(num_i64(-1)), "-1");
  EXPECT_EQ(compact(num_i64(0)), "0");
}

TEST(Json, StringEscapingMatchesSerde) {
  // serde_json escapes the C0 controls (with \b \f \n \r \t named), '"' and
  // '\', and nothing else: 0x7f, '/' and every non-ASCII byte go out raw.
  std::string all;
  for (int c = 0; c < 0x20; ++c) all.push_back(static_cast<char>(c));
  EXPECT_EQ(compact(Value(all)),
            "\"\\u0000\\u0001\\u0002\\u0003\\u0004\\u0005\\u0006\\u0007\\b\\t\\n\\u000b\\f\\r\\u000e\\u000f"
            "\\u0010\\u0011\\u0012\\u0013\\u0014\\u0015\\u0016\\u0017\\u0018\\u0019\\u001a\\u001b\\u001c"
            "\\u001d\\u001e\\u001f\"");
  EXPECT_EQ(compact(Value("\x7f")), "\"\x7f\"");
  EXPECT_EQ(compact(Value("/")), "\"/\"");
  EXPECT_EQ(compact(Value("\"\\")), "\"\\\"\\\\\"");
  EXPECT_EQ(compact(Value("\xe6\x97\xa5")), "\"\xe6\x97\xa5\"");
  EXPECT_EQ(compact(Value("\xe2\x80\xa8")), "\"\xe2\x80\xa8\"");
  EXPECT_EQ(compact(Value("")), "\"\"");
  EXPECT_EQ(pretty(Value("a\nb")), "\"a\\nb\"");
}

TEST(Json, PrettyPrinterMatchesSerde) {
  // Two spaces per level, ": " after a key, and an empty container on one line.
  EXPECT_EQ(pretty(Value::array()), "[]");
  EXPECT_EQ(pretty(Value::object()), "{}");
  EXPECT_EQ(pretty(Value::array({1, 2})), "[\n  1,\n  2\n]");
  Value obj = Value::object();
  obj["a"] = Value::array();
  obj["b"] = Value::object();
  EXPECT_EQ(pretty(obj), "{\n  \"a\": [],\n  \"b\": {}\n}");
  Value nested = Value::parse(R"({"a":{"b":{"c":1}},"z":[1,[2,[3]]]})");
  EXPECT_EQ(pretty(nested),
            "{\n  \"a\": {\n    \"b\": {\n      \"c\": 1\n    }\n  },\n  \"z\": [\n    1,\n    [\n      2,\n"
            "      [\n        3\n      ]\n    ]\n  ]\n}");
}

TEST(Json, PrettyDoesNotEscapeWhereSerdeDoesNot) {
  // Non-ASCII, "/" and 0x7f stay raw in pretty output exactly as in compact.
  Value v = Value::object();
  v["k"] = "a/b\xc3\xa9\x7f";
  EXPECT_EQ(pretty(v), "{\n  \"k\": \"a/b\xc3\xa9\x7f\"\n}");
}

TEST(Json, ObjectKeysKeepInsertionOrder) {
  Value v = Value::object();
  v["z"] = 1;
  v["a"] = 2;
  v["m"] = 3;
  EXPECT_EQ(compact(v), "{\"z\":1,\"a\":2,\"m\":3}");

  auto parsed = rtk::json::from_str(R"({"z":1,"a":2,"m":3})");
  ASSERT_TRUE(parsed.is_ok());
  EXPECT_EQ(compact(parsed.value()), "{\"z\":1,\"a\":2,\"m\":3}");
  // Keys themselves are listed in insertion order, not sorted.
  ASSERT_TRUE(parsed.value().is_object());
  std::string keys;
  for (auto it = parsed.value().begin(); it != parsed.value().end(); ++it) keys += it.key();
  EXPECT_EQ(keys, "zam");
}

TEST(Json, DuplicateKeysKeepTheLastValueAtTheFirstPosition) {
  // serde_json's preserve_order Map::insert overwrites in place.
  auto r = rtk::json::from_str(R"({"a":1,"b":2,"a":3})");
  ASSERT_TRUE(r.is_ok());
  EXPECT_EQ(compact(r.value()), "{\"a\":3,\"b\":2}");
  auto r2 = rtk::json::from_str(R"({"a":1,"b":2,"a":3,"c":4,"b":5})");
  ASSERT_TRUE(r2.is_ok());
  EXPECT_EQ(compact(r2.value()), "{\"a\":3,\"b\":5,\"c\":4}");
}

TEST(Json, AccessorsFollowSerdeJsonValue) {
  auto v = rtk::json::from_str(R"({"s":"x","u":7,"i":-7,"f":1.5,"b":true,"n":null,"a":[1],"o":{}})");
  ASSERT_TRUE(v.is_ok());
  const Value& j = v.value();

  ASSERT_NE(rtk::json::get(j, "s"), nullptr);
  EXPECT_EQ(*rtk::json::as_str(*rtk::json::get(j, "s")), "x");
  EXPECT_EQ(rtk::json::as_str(*rtk::json::get(j, "u")), std::nullopt);

  EXPECT_EQ(rtk::json::as_u64(*rtk::json::get(j, "u")), 7u);
  // A negative integer is an i64, not a u64.
  EXPECT_EQ(rtk::json::as_u64(*rtk::json::get(j, "i")), std::nullopt);
  EXPECT_EQ(rtk::json::as_i64(*rtk::json::get(j, "i")), -7);
  // A non-negative integer is both a u64 and an i64 (Number::N::PosInt).
  EXPECT_EQ(rtk::json::as_i64(*rtk::json::get(j, "u")), 7);
  // as_f64 accepts either integer type and floats.
  EXPECT_EQ(rtk::json::as_f64(*rtk::json::get(j, "u")), 7.0);
  EXPECT_EQ(rtk::json::as_f64(*rtk::json::get(j, "f")), 1.5);
  EXPECT_EQ(rtk::json::as_bool(*rtk::json::get(j, "b")), true);
  EXPECT_EQ(rtk::json::as_bool(*rtk::json::get(j, "u")), std::nullopt);

  EXPECT_TRUE(rtk::json::is_null(*rtk::json::get(j, "n")));
  ASSERT_NE(rtk::json::as_array(*rtk::json::get(j, "a")), nullptr);
  EXPECT_EQ(rtk::json::as_array(*rtk::json::get(j, "a"))->size(), 1u);
  ASSERT_NE(rtk::json::as_object(*rtk::json::get(j, "o")), nullptr);
  EXPECT_TRUE(rtk::json::as_object(*rtk::json::get(j, "o"))->empty());

  // An absent key is nullptr.
  EXPECT_EQ(rtk::json::get(j, "missing"), nullptr);
}

TEST(Json, GetOnAnArrayUsesTheIndex) {
  Value a = Value::array({10, 20});
  ASSERT_NE(rtk::json::get(a, size_t{0}), nullptr);
  ASSERT_NE(rtk::json::get(a, size_t{1}), nullptr);
  EXPECT_EQ(rtk::json::as_u64(*rtk::json::get(a, size_t{1})), 20u);
  EXPECT_EQ(rtk::json::get(a, size_t{2}), nullptr);
  // The keyed overload does not apply to arrays.
  EXPECT_EQ(rtk::json::get(a, "0"), nullptr);
}

TEST(Json, NumberTypesSurviveARoundTrip) {
  // Integers stay integers, floats stay floats: the distinction is visible.
  for (const char* in : {"0", "1", "-1", "18446744073709551615", "-9223372036854775808"}) {
    auto r = rtk::json::from_str(in);
    ASSERT_TRUE(r.is_ok()) << in;
    EXPECT_TRUE(r.value().is_number_integer()) << in;
    EXPECT_EQ(compact(r.value()), in);
  }
  for (const char* in : {"1.0", "1e2", "-0", "0.5"}) {
    auto r = rtk::json::from_str(in);
    ASSERT_TRUE(r.is_ok()) << in;
    EXPECT_TRUE(r.value().is_number_float()) << in;
  }
  // Beyond u64/i64 the number becomes a float, as serde_json parses it.
  auto big = rtk::json::from_str("18446744073709551616");
  ASSERT_TRUE(big.is_ok());
  EXPECT_TRUE(big.value().is_number_float());
  EXPECT_EQ(compact(big.value()), "1.8446744073709552e+19");
  auto small = rtk::json::from_str("-9223372036854775809");
  ASSERT_TRUE(small.is_ok());
  EXPECT_EQ(compact(small.value()), "-9.223372036854776e+18");
}

TEST(Json, RecursionLimitIsSerdeJss) {
  // serde_json counts 128 levels of arrays and objects.
  std::string ok;
  for (int i = 0; i < 127; ++i) ok += '[';
  for (int i = 0; i < 127; ++i) ok += ']';
  EXPECT_TRUE(rtk::json::from_str(ok).is_ok());

  std::string too_deep;
  for (int i = 0; i < 128; ++i) too_deep += '[';
  for (int i = 0; i < 128; ++i) too_deep += ']';
  auto r = rtk::json::from_str(too_deep);
  ASSERT_TRUE(r.is_err());
  EXPECT_EQ(r.error().to_string(), "recursion limit exceeded at line 1 column 128");
}

TEST(Json, InvalidUtf8InAStringIsRejected) {
  // The bytes are only checked once the string's content is taken out.
  for (const char* bad : {"\"\xff\"", "\"\xc3\"", "\"\xc0\xaf\"", "\"\xed\xa0\x80\"", "\"\xf4\x90\x80\x80\""}) {
    auto r = rtk::json::from_str(bad);
    ASSERT_TRUE(r.is_err()) << bad;
    EXPECT_EQ(r.error().to_string(), "invalid unicode code point at line 1 column 2") << bad;
  }
  // A valid 4-byte character above U+FFFF is fine.
  auto ok = rtk::json::from_str("\"\xf4\x8f\xbf\xbf\"");
  EXPECT_TRUE(ok.is_ok());
}

#ifdef RTK_TEST
// The pieces the field readers are built on.
TEST(Json, ConvertAppliesSerdesTypeRules) {
  auto seven = rtk::json::from_str("7");
  ASSERT_TRUE(seven.is_ok());
  EXPECT_EQ(rtk::json::convert<uint64_t>(seven.value()).value(), 7u);
  EXPECT_EQ(rtk::json::convert<int64_t>(seven.value()).value(), 7LL);
  EXPECT_EQ(rtk::json::convert<double>(seven.value()).value(), 7.0);  // an integer is fine for an f64

  auto one_point_oh = rtk::json::from_str("1.0");
  ASSERT_TRUE(one_point_oh.is_ok());
  EXPECT_TRUE(rtk::json::convert<uint64_t>(one_point_oh.value()).is_err());
  EXPECT_TRUE(rtk::json::convert<int64_t>(one_point_oh.value()).is_err());

  auto minus_one = rtk::json::from_str("-1");
  ASSERT_TRUE(minus_one.is_ok());
  EXPECT_TRUE(rtk::json::convert<uint64_t>(minus_one.value()).is_err());

  auto str = rtk::json::from_str("\"1\"");
  ASSERT_TRUE(str.is_ok());
  EXPECT_TRUE(rtk::json::convert<double>(str.value()).is_err());  // a string is never a number
  EXPECT_EQ(rtk::json::convert<std::string>(str.value()).value(), "1");

  // Unsigned integers narrow with a range check, as serde's u32 does.
  auto big = rtk::json::from_str("4294967296");
  ASSERT_TRUE(big.is_ok());
  EXPECT_TRUE(rtk::json::convert<uint32_t>(big.value()).is_err());
  auto max32 = rtk::json::from_str("4294967295");
  ASSERT_TRUE(max32.is_ok());
  EXPECT_EQ(rtk::json::convert<uint32_t>(max32.value()).value(), 4294967295u);

  auto arr = rtk::json::from_str("[1,2,3]");
  ASSERT_TRUE(arr.is_ok());
  EXPECT_EQ(rtk::json::convert<std::vector<uint64_t>>(arr.value()).value(),
            (std::vector<uint64_t>{1, 2, 3}));
  auto mixed = rtk::json::from_str("[1,\"x\"]");
  ASSERT_TRUE(mixed.is_ok());
  EXPECT_TRUE(rtk::json::convert<std::vector<uint64_t>>(mixed.value()).is_err());
}

TEST(Json, FieldReadersApplySerdesFieldRules) {
  auto obj = rtk::json::from_str(R"({"u":1,"opt":null,"d":5,"v":{"k":[1]}})");
  ASSERT_TRUE(obj.is_ok());
  const Value& o = obj.value();

  EXPECT_EQ(rtk::json::field<uint64_t>(o, "u").value(), 1u);
  auto missing = rtk::json::field<uint64_t>(o, "nope");
  ASSERT_TRUE(missing.is_err());
  EXPECT_EQ(missing.error().to_string(), "missing field `nope`");

  // Option: absent or null is None, a wrong type is still an error.
  EXPECT_EQ(rtk::json::field_opt<uint64_t>(o, "opt").value(), std::nullopt);
  EXPECT_EQ(rtk::json::field_opt<uint64_t>(o, "nope").value(), std::nullopt);
  ASSERT_TRUE(rtk::json::field_opt<uint64_t>(o, "u").is_ok());
  EXPECT_EQ(rtk::json::field_opt<uint64_t>(o, "u").value(), 1u);
  auto wrong = rtk::json::from_str(R"({"a":"x"})");
  ASSERT_TRUE(wrong.is_ok());
  EXPECT_TRUE(rtk::json::field_opt<uint64_t>(wrong.value(), "a").is_err());

  // #[serde(default)]: absent is the default; null is an error unless Value.
  EXPECT_EQ(rtk::json::field_or_default<uint64_t>(o, "nope").value(), 0u);
  EXPECT_EQ(rtk::json::field_or_default<uint64_t>(o, "d").value(), 5u);
  EXPECT_EQ(rtk::json::field_or_default<uint64_t>(o, "nope", 42).value(), 42u);
  auto nulled = rtk::json::from_str(R"({"d":null})");
  ASSERT_TRUE(nulled.is_ok());
  EXPECT_TRUE(rtk::json::field_or_default<uint64_t>(nulled.value(), "d").is_err());
  // Value has a null, so a null is a value here.
  EXPECT_TRUE(rtk::json::field_or_default<Value>(nulled.value(), "d").value().is_null());

  // A defaulted field is converted, not just present: a wrong type still errs.
  auto bad_default = rtk::json::from_str(R"({"d":"5"})");
  ASSERT_TRUE(bad_default.is_ok());
  EXPECT_TRUE(rtk::json::field_or_default<uint64_t>(bad_default.value(), "d").is_err());
  EXPECT_EQ(rtk::json::field_or_default<uint64_t>(bad_default.value(), "other", 9).value(), 9u);

  // A whole Value field.
  ASSERT_TRUE(rtk::json::field<Value>(o, "v").is_ok());
  EXPECT_EQ(compact(rtk::json::field<Value>(o, "v").value()), "{\"k\":[1]}");
}

TEST(Json, StructHelpersCheckTheMapAndUnknownFields) {
  auto obj = rtk::json::from_str(R"({"a":1,"b":2})");
  ASSERT_TRUE(obj.is_ok());
  EXPECT_TRUE(rtk::json::expect_object(obj.value()).is_ok());
  auto arr = rtk::json::from_str("[1]");
  ASSERT_TRUE(arr.is_ok());
  EXPECT_TRUE(rtk::json::expect_object(arr.value()).is_err());

  std::vector<std::string_view> known = {"a", "b"};
  EXPECT_TRUE(rtk::json::deny_unknown_fields(obj.value(), known).is_ok());
  std::vector<std::string_view> only_a = {"a"};
  auto r = rtk::json::deny_unknown_fields(obj.value(), only_a);
  ASSERT_TRUE(r.is_err());
  EXPECT_EQ(r.error().to_string(), "unknown field `b`");
}

TEST(Json, ConvertDispatchesToAStructsFromJson) {
  struct Point {
    int64_t x = 0;
    int64_t y = 0;
    static rtk::Result<Point> from_json(const Value& v) {
      RTK_TRY_VOID(rtk::json::expect_object(v));
      Point p;
      p.x = RTK_TRY(rtk::json::field<int64_t>(v, "x"));
      p.y = RTK_TRY(rtk::json::field<int64_t>(v, "y"));
      return p;
    }
  };
  auto v = rtk::json::from_str(R"({"x":1,"y":-2})");
  ASSERT_TRUE(v.is_ok());
  Point p = rtk::json::convert<Point>(v.value()).unwrap();
  EXPECT_EQ(p.x, 1);
  EXPECT_EQ(p.y, -2);
  // Arrays of structs come through the same path.
  auto list = rtk::json::from_str(R"([{"x":1,"y":1},{"x":2,"y":2}])");
  ASSERT_TRUE(list.is_ok());
  auto pts = rtk::json::convert<std::vector<Point>>(list.value());
  ASSERT_TRUE(pts.is_ok());
  EXPECT_EQ(pts.value().size(), 2u);
  EXPECT_EQ(pts.value()[1].y, 2);
}
#endif  // RTK_TEST
