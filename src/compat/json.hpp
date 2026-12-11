// serde_json for rtk: Value is nlohmann::ordered_json (serde_json's
// `preserve_order` feature keeps object keys in insertion order).
//
//   Rust                                        C++
//   serde_json::Value                           rtk::json::Value
//   serde_json::from_str::<Value>(s)?           RTK_TRY(rtk::json::from_str(s))
//   serde_json::from_str::<MyStruct>(s)?        RTK_TRY(rtk::json::from_str(s).and_then(MyStruct::from_json))
//   serde_json::to_string(&v)                   rtk::json::to_string(v)
//   serde_json::to_string_pretty(&v)            rtk::json::to_string_pretty(v)
//   json!({"a": 1})                             rtk::json::Value{{"a", 1}}
//   v["k"] / v.get("k")                         v["k"] (const: null when absent) / rtk::json::get(v, "k") -> const Value*
//   v.as_str() / as_u64() / as_i64() / as_f64() / as_bool() / as_array() / as_object()
//                                               rtk::json::as_str(v) / as_u64 / as_i64 / as_f64 / as_bool / as_array / as_object  -> std::optional / pointer
//
// #[derive(Deserialize)] structs: write `static rtk::Result<T> from_json(const Value&)`
// using the field readers below, which reproduce serde's rules: a missing
// field is an error unless the Rust field is Option (→ nullopt) or has
// #[serde(default)] (→ the default); a wrong type is an error (an integer for
// an f64 is fine, a negative number for a u64 is not, a number for a String
// is not); unknown fields are ignored unless #[serde(deny_unknown_fields)];
// #[serde(rename = "x")] reads key "x". Error text need not match serde's.
// #[derive(Serialize)]: write `Value to_json() const` emitting fields in
// declaration order, honouring skip_serializing_if.
#pragma once

#include "compat/result.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::json {

using Value = nlohmann::ordered_json;

Result<Value> from_str(std::string_view s);
/// serde_json::to_string: compact, keys in insertion order, raw UTF-8.
std::string to_string(const Value& v);
/// serde_json::to_string_pretty: two-space indent, `"key": value`.
std::string to_string_pretty(const Value& v);

const Value* get(const Value& v, std::string_view key);   // object key, else nullptr
const Value* get(const Value& v, size_t index);           // array index, else nullptr
std::optional<std::string_view> as_str(const Value& v);
std::optional<uint64_t> as_u64(const Value& v);
std::optional<int64_t> as_i64(const Value& v);
std::optional<double> as_f64(const Value& v);
std::optional<bool> as_bool(const Value& v);
const Value::array_t* as_array(const Value& v);
const Value::object_t* as_object(const Value& v);
bool is_null(const Value& v);

// ---- serde-style field readers --------------------------------------------------
// T is one of: std::string, bool, int64_t, uint64_t, int32_t, uint32_t, size_t,
// double, Value, std::vector<U> of those, or a struct with static from_json.

/// Required field (`field: T`).
template <typename T>
Result<T> field(const Value& obj, std::string_view key);
/// `field: Option<T>` — absent or null → nullopt; wrong type → error.
template <typename T>
Result<std::optional<T>> field_opt(const Value& obj, std::string_view key);
/// `#[serde(default)] field: T` — absent → T{} (or `def`); null → error unless T is Value.
template <typename T>
Result<T> field_or_default(const Value& obj, std::string_view key, T def = T{});
/// Convert a value to T with serde's type rules.
template <typename T>
Result<T> convert(const Value& v);
/// `#[serde(deny_unknown_fields)]`: error when obj has a key not in `known`.
Result<Unit> deny_unknown_fields(const Value& obj, const std::vector<std::string_view>& known);
/// The value must be an object (a struct deserialised from anything else is an error).
Result<Unit> expect_object(const Value& v);

}  // namespace rtk::json

#include "compat/json_impl.hpp"
