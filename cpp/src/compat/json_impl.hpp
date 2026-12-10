// The templates compat/json.hpp declares: the serde-style field readers.
//
// serde's rules, as the derived Deserialize implements them for a struct:
//   * a field is read from the object by its name; `#[serde(rename = "x")]`
//     is a different key, so the C++ `from_json` passes "x" to field().
//   * a missing field is an error, unless the Rust type is Option (None), has
//     #[serde(default)] (T::default()), or has #[serde(default = "f")] (f()).
//   * null is an error for every field type but Option<T> (None) and
//     serde_json::Value (Value::Null).
//   * a wrong type is an error, EXCEPT that a JSON integer is accepted for an
//     f64 field (not the other way round: 1.0 is not a u64), and an integer
//     that fits the target type is accepted for any integer field.
//   * unknown fields are ignored, unless #[serde(deny_unknown_fields)].
//   * a duplicate key is an error for a struct ("duplicate field"), while
//     from_str::<Value> keeps the last value at the first key's position.
#pragma once

#include "compat/json.hpp"

#include <limits>
#include <type_traits>

namespace rtk::json {
namespace detail {

inline Error type_error(const Value& v, const char* expected) {
  const char* actual = "null";
  switch (v.type()) {
    case Value::value_t::object: actual = "map"; break;
    case Value::value_t::array: actual = "sequence"; break;
    case Value::value_t::string: actual = "string"; break;
    case Value::value_t::boolean: actual = "boolean"; break;
    case Value::value_t::number_integer:
    case Value::value_t::number_unsigned:
    case Value::value_t::number_float: actual = "number"; break;
    case Value::value_t::binary: actual = "bytes"; break;
    case Value::value_t::discarded: actual = "discarded"; break;
    case Value::value_t::null: break;
  }
  return Error::msg(fmt::format("invalid type: {}, expected {}", actual, expected));
}

inline Error missing_field(std::string_view key) {
  return Error::msg(fmt::format("missing field `{}`", key));
}

/// The object a struct is deserialised from, or an error.
inline Result<const Value::object_t*> object_of(const Value& obj, std::string_view what) {
  const Value::object_t* o = as_object(obj);
  if (!o) return Err(Error::msg(fmt::format("invalid type: expected a map for {}", what)));
  return o;
}

/// One key of the object, or nullptr. Home of `#[serde(rename = "x")]`, which
/// is applied by the caller passing the renamed key.
inline const Value* lookup(const Value::object_t& o, std::string_view key) {
  auto it = o.find(std::string(key));
  if (it == o.end()) return nullptr;
  return &it->second;
}

// ---- convert<T>: one value to one field type, with serde's type rules ------

template <typename T, typename = void>
struct Converter;

template <>
struct Converter<std::string> {
  static Result<std::string> get(const Value& v) {
    std::optional<std::string_view> s = as_str(v);
    if (!s) return Err(type_error(v, "a string"));
    return std::string(*s);
  }
};

template <>
struct Converter<bool> {
  static Result<bool> get(const Value& v) {
    std::optional<bool> b = as_bool(v);
    if (!b) return Err(type_error(v, "a boolean"));
    return *b;
  }
};

template <>
struct Converter<double> {
  // An integer is accepted for an f64 (serde's deserialize_f64), never a
  // string or a boolean.
  static Result<double> get(const Value& v) {
    std::optional<double> d = as_f64(v);
    if (!d) return Err(type_error(v, "f64"));
    return *d;
  }
};

template <>
struct Converter<Value> {
  static Result<Value> get(const Value& v) { return v; }
};

// The unsigned integers. A JSON integer in range is accepted; a float never is,
// even 1.0, and a negative integer is an error ("invalid value").
template <typename T>
struct UIntConverter {
  static Result<T> get(const Value& v) {
    if (!v.is_number_integer() || v.is_number_float()) return Err(type_error(v, "an unsigned integer"));
    constexpr uint64_t max = static_cast<uint64_t>(std::numeric_limits<T>::max());
    if (v.is_number_unsigned()) {
      uint64_t u = v.get<uint64_t>();
      if (u > max)
        return Err(
            Error::msg(fmt::format("invalid value: integer `{}`, expected u{}", u, sizeof(T) * 8)));
      return static_cast<T>(u);
    }
    int64_t i = v.get<int64_t>();
    if (i < 0)
      return Err(Error::msg(fmt::format("invalid value: integer `{}`, expected u{}", i, sizeof(T) * 8)));
    if (static_cast<uint64_t>(i) > max)
      return Err(Error::msg(fmt::format("invalid value: integer `{}`, expected u{}", i, sizeof(T) * 8)));
    return static_cast<T>(i);
  }
};

template <typename T>
struct IntConverter {
  static Result<T> get(const Value& v) {
    if (!v.is_number_integer() || v.is_number_float()) return Err(type_error(v, "a signed integer"));
    constexpr int64_t min = static_cast<int64_t>(std::numeric_limits<T>::min());
    constexpr int64_t max = static_cast<int64_t>(std::numeric_limits<T>::max());
    if (v.is_number_unsigned()) {
      uint64_t u = v.get<uint64_t>();
      if (u > static_cast<uint64_t>(max))
        return Err(
            Error::msg(fmt::format("invalid value: integer `{}`, expected i{}", u, sizeof(T) * 8)));
      return static_cast<T>(u);
    }
    int64_t i = v.get<int64_t>();
    if (i < min || i > max)
      return Err(Error::msg(fmt::format("invalid value: integer `{}`, expected i{}", i, sizeof(T) * 8)));
    return static_cast<T>(i);
  }
};

template <>
struct Converter<uint64_t> : UIntConverter<uint64_t> {};
template <>
struct Converter<uint32_t> : UIntConverter<uint32_t> {};
template <>
struct Converter<uint16_t> : UIntConverter<uint16_t> {};
template <>
struct Converter<uint8_t> : UIntConverter<uint8_t> {};
template <>
struct Converter<int64_t> : IntConverter<int64_t> {};
template <>
struct Converter<int32_t> : IntConverter<int32_t> {};
template <>
struct Converter<int16_t> : IntConverter<int16_t> {};
template <>
struct Converter<int8_t> : IntConverter<int8_t> {};

template <typename T>
struct Converter<std::vector<T>> {
  static Result<std::vector<T>> get(const Value& v) {
    const Value::array_t* a = as_array(v);
    if (!a) return Err(type_error(v, "a sequence"));
    std::vector<T> out;
    out.reserve(a->size());
    for (const Value& e : *a) out.push_back(RTK_TRY(Converter<T>::get(e)));
    return out;
  }
};

template <typename T>
struct Converter<std::optional<T>> {
  static Result<std::optional<T>> get(const Value& v) {
    if (is_null(v)) return std::optional<T>{};
    return std::optional<T>(RTK_TRY(Converter<T>::get(v)));
  }
};

// A struct with `static Result<T> from_json(const Value&)`.
template <typename T>
struct Converter<T, std::void_t<decltype(T::from_json(std::declval<const Value&>()))>> {
  static Result<T> get(const Value& v) { return T::from_json(v); }
};

}  // namespace detail

template <typename T>
Result<T> convert(const Value& v) {
  return detail::Converter<T>::get(v);
}

template <typename T>
Result<T> field(const Value& obj, std::string_view key) {
  const Value::object_t* o = RTK_TRY(detail::object_of(obj, key));
  const Value* v = detail::lookup(*o, key);
  if (!v) return Err(detail::missing_field(key));
  return convert<T>(*v);
}

template <typename T>
Result<std::optional<T>> field_opt(const Value& obj, std::string_view key) {
  const Value::object_t* o = RTK_TRY(detail::object_of(obj, key));
  const Value* v = detail::lookup(*o, key);
  if (!v || is_null(*v)) return std::optional<T>{};
  return std::optional<T>(RTK_TRY(convert<T>(*v)));
}

template <typename T>
Result<T> field_or_default(const Value& obj, std::string_view key, T def) {
  const Value::object_t* o = RTK_TRY(detail::object_of(obj, key));
  const Value* v = detail::lookup(*o, key);
  if (!v) return def;
  // A null is an error for every defaulted type but Value, which has null.
  if (is_null(*v) && !std::is_same_v<T, Value>) return Err(detail::type_error(*v, "a value"));
  return convert<T>(*v);
}

}  // namespace rtk::json
