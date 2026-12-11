// std::time and the parts of chrono rtk uses.
//
//   Rust                                      C++
//   Duration::from_secs(n) / from_millis(n)   rtk::Duration::from_secs(n) / from_millis(n)
//   d.as_secs() / as_millis() / as_secs_f64() same
//   Instant::now() / i.elapsed()              rtk::Instant::now() / i.elapsed()
//   SystemTime::now() / UNIX_EPOCH            rtk::SystemTime::now() / rtk::SystemTime::unix_epoch()
//   t.duration_since(UNIX_EPOCH)              t.duration_since(rtk::SystemTime::unix_epoch())  -> Result<Duration>
//   chrono::Utc::now()                        rtk::chrono::DateTime::now_utc()
//   chrono::Local::now()                      rtk::chrono::DateTime::now_local()
//   dt.to_rfc3339()                           dt.to_rfc3339()   (chrono's AutoSi: 0, 3, 6 or 9 fraction digits)
//   dt.format("%Y-%m-%d %H:%M")               dt.format("%Y-%m-%d %H:%M")  (chrono's strftime subset)
//   DateTime::parse_from_rfc3339(s)           rtk::chrono::DateTime::parse_from_rfc3339(s)  -> std::optional
//   NaiveDateTime::parse_from_str(s, f)       rtk::chrono::DateTime::parse_naive_utc(s, f)  -> std::optional
//   dt - other / dt.signed_duration_since(o)  dt.signed_seconds_since(o)  (num_seconds) / signed_millis_since
//   dt + chrono::Duration::days(n)            dt.plus_seconds(n * 86400)
//   dt.timestamp() / timestamp_millis()       same
//   dt.date_naive() / .weekday()              dt.date_string() ("%Y-%m-%d") / dt.weekday_from_monday()
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace rtk {

class Duration {
 public:
  constexpr Duration() = default;
  static constexpr Duration from_nanos(uint64_t n) { Duration d; d.ns_ = n; return d; }
  static constexpr Duration from_micros(uint64_t n) { return from_nanos(n * 1000); }
  static constexpr Duration from_millis(uint64_t n) { return from_nanos(n * 1000000); }
  static constexpr Duration from_secs(uint64_t n) { return from_nanos(n * 1000000000ull); }
  static Duration from_secs_f64(double s);
  constexpr uint64_t as_nanos() const { return ns_; }
  constexpr uint64_t as_micros() const { return ns_ / 1000; }
  constexpr uint64_t as_millis() const { return ns_ / 1000000; }
  constexpr uint64_t as_secs() const { return ns_ / 1000000000ull; }
  constexpr uint32_t subsec_millis() const { return static_cast<uint32_t>((ns_ / 1000000) % 1000); }
  constexpr uint32_t subsec_nanos() const { return static_cast<uint32_t>(ns_ % 1000000000ull); }
  double as_secs_f64() const { return static_cast<double>(ns_) / 1e9; }
  constexpr bool is_zero() const { return ns_ == 0; }
  constexpr auto operator<=>(const Duration&) const = default;
  constexpr Duration operator+(Duration o) const { return from_nanos(ns_ + o.ns_); }
  /// saturating_sub
  constexpr Duration saturating_sub(Duration o) const { return from_nanos(ns_ > o.ns_ ? ns_ - o.ns_ : 0); }
  /// Debug format as Rust prints `{:?}` of a Duration ("1.5s", "250ms", "3µs", "0ns").
  std::string debug() const;

 private:
  uint64_t ns_ = 0;
};

class Instant {
 public:
  static Instant now();
  Duration elapsed() const;
  Duration duration_since(Instant earlier) const;  // saturating
  Instant operator+(Duration d) const { Instant i; i.ns_ = ns_ + d.as_nanos(); return i; }
  auto operator<=>(const Instant&) const = default;

 private:
  uint64_t ns_ = 0;  // CLOCK_MONOTONIC
};

class SystemTime {
 public:
  static SystemTime now();
  static SystemTime unix_epoch() { return SystemTime(); }
  static SystemTime from_unix_nanos(int64_t ns) { SystemTime t; t.ns_ = ns; return t; }
  int64_t unix_nanos() const { return ns_; }
  /// Err when `earlier` is later (Rust's SystemTimeError).
  Result<Duration> duration_since(SystemTime earlier) const;
  Result<Duration> elapsed() const { return now().duration_since(*this); }
  /// `t + d` / `t - d` (Rust panics on overflow; int64 nanoseconds covers ±292 years)
  SystemTime operator+(Duration d) const { return from_unix_nanos(ns_ + static_cast<int64_t>(d.as_nanos())); }
  SystemTime operator-(Duration d) const { return from_unix_nanos(ns_ - static_cast<int64_t>(d.as_nanos())); }
  /// `t.checked_add(d)` / `checked_sub(d)`
  std::optional<SystemTime> checked_add(Duration d) const;
  std::optional<SystemTime> checked_sub(Duration d) const;
  auto operator<=>(const SystemTime&) const = default;

 private:
  int64_t ns_ = 0;  // since the Unix epoch
};

namespace chrono {

/// A point in time with a fixed UTC offset (DateTime<Utc>, DateTime<Local>,
/// DateTime<FixedOffset>). `offset_seconds` is 0 for UTC.
class DateTime {
 public:
  static DateTime now_utc();
  static DateTime now_local();
  static DateTime from_timestamp(int64_t secs, uint32_t nanos = 0);  // UTC
  static std::optional<DateTime> parse_from_rfc3339(std::string_view s);
  /// NaiveDateTime::parse_from_str(s, fmt) interpreted as UTC (`.and_utc()`).
  static std::optional<DateTime> parse_naive_utc(std::string_view s, std::string_view fmt);

  int64_t timestamp() const;
  int64_t timestamp_millis() const;
  uint32_t nanosecond() const { return nanos_; }
  int32_t offset_seconds() const { return offset_; }
  DateTime with_offset(int32_t offset_seconds) const;  // with_timezone
  DateTime to_utc() const { return with_offset(0); }
  DateTime to_local() const;
  std::string to_rfc3339() const;
  /// chrono's strftime: %Y %m %d %H %M %S %y %b %B %a %A %j %e %F %T %R %z %:z %Z %s %f %.3f %.6f %.9f %u %w %V %G %%
  std::string format(std::string_view fmt) const;
  std::string date_string() const { return format("%Y-%m-%d"); }
  uint32_t weekday_from_monday() const;  // Mon = 0
  int64_t signed_seconds_since(const DateTime& o) const;
  int64_t signed_millis_since(const DateTime& o) const;
  DateTime plus_seconds(int64_t s) const;
  auto operator<=>(const DateTime& o) const { return key() <=> o.key(); }
  bool operator==(const DateTime& o) const { return key() == o.key(); }

 private:
  std::pair<int64_t, uint32_t> key() const { return {secs_, nanos_}; }
  int64_t secs_ = 0;     // UTC seconds since the epoch
  uint32_t nanos_ = 0;
  int32_t offset_ = 0;   // display offset
};

}  // namespace chrono
}  // namespace rtk
