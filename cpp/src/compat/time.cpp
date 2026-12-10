#include "compat/time.hpp"

#include <fmt/format.h>
#include <time.h>

#include <cstdint>
#include <string>
#include <vector>

namespace rtk {

// ---- Duration -----------------------------------------------------------------

namespace {

// Rust's `Duration::Debug`, which is core::time's `fmt_decimal` called with no
// width and no precision: the integer part, then a '.' and the fractional
// digits up to the last non-zero one. No trailing zeros, no rounding.
std::string fmt_decimal(uint64_t integer_part, uint32_t fractional_part, uint32_t divisor,
                        const char* postfix) {
  char buf[9];
  size_t pos = 0;
  while (fractional_part > 0 && pos < 9) {
    buf[pos] = static_cast<char>('0' + fractional_part / divisor);
    fractional_part %= divisor;
    divisor /= 10;
    ++pos;
  }
  std::string out = std::to_string(integer_part);
  if (pos > 0) {
    out += '.';
    out.append(buf, pos);
  }
  out += postfix;
  return out;
}

}  // namespace

std::string Duration::debug() const {
  constexpr uint64_t NANOS_PER_MICRO = 1000;
  constexpr uint64_t NANOS_PER_MILLI = 1000000;
  constexpr uint64_t NANOS_PER_SEC = 1000000000ull;
  if (as_secs() > 0) {
    return fmt_decimal(as_secs(), static_cast<uint32_t>(ns_ % NANOS_PER_SEC),
                       static_cast<uint32_t>(NANOS_PER_SEC / 10), "s");
  } else if (ns_ >= NANOS_PER_MILLI) {
    return fmt_decimal(ns_ / NANOS_PER_MILLI, static_cast<uint32_t>(ns_ % NANOS_PER_MILLI),
                       static_cast<uint32_t>(NANOS_PER_MILLI / 10), "ms");
  } else if (ns_ >= NANOS_PER_MICRO) {
    return fmt_decimal(ns_ / NANOS_PER_MICRO, static_cast<uint32_t>(ns_ % NANOS_PER_MICRO),
                       static_cast<uint32_t>(NANOS_PER_MICRO / 10), "µs");
  }
  return fmt_decimal(ns_, 0, 1, "ns");
}

Duration Duration::from_secs_f64(double s) {
  // core::time's try_from_secs! with mantissa_bits = 52, exponent_bits = 11,
  // offset = 44: decompose the float, convert secs and nanos, round the
  // nanoseconds to nearest with ties to even, and panic on a negative,
  // non-finite or overflowing value, as Rust's from_secs_f64 does.
  if (s < 0.0) rtk::panic("can not convert float seconds to Duration: value is negative");
  constexpr int64_t MIN_EXP = 1 - (1 << 10);
  constexpr uint64_t MANT_MASK = (1ull << 52) - 1;
  constexpr uint64_t EXP_MASK = (1ull << 11) - 1;
  uint64_t bits;
  static_assert(sizeof(bits) == sizeof(s));
  __builtin_memcpy(&bits, &s, sizeof(bits));
  uint64_t mant = (bits & MANT_MASK) | (MANT_MASK + 1);
  int64_t exp = static_cast<int64_t>((bits >> 52) & EXP_MASK) + MIN_EXP;
  uint64_t secs = 0;
  uint64_t nanos = 0;
  if (exp < -31) {
    // less than 1ns, cannot be rounded to it
    secs = 0;
    nanos = 0;
  } else if (exp < 0) {
    unsigned __int128 t = static_cast<unsigned __int128>(mant) << (44 + exp);
    unsigned __int128 nanos_tmp = static_cast<unsigned __int128>(1000000000ull) * t;
    unsigned __int128 nanos_ = nanos_tmp >> (52 + 44);
    unsigned __int128 rem = nanos_tmp & (((static_cast<unsigned __int128>(1) << (52 + 44)) - 1));
    unsigned __int128 rem_msb_mask = static_cast<unsigned __int128>(1) << (52 + 44 - 1);
    bool is_tie = rem == rem_msb_mask;
    bool is_even = (nanos_ & 1) == 0;
    bool rem_msb = (nanos_tmp & rem_msb_mask) == 0;
    bool add_ns = !(rem_msb || (is_even && is_tie));
    nanos_ += add_ns ? 1 : 0;
    if (nanos_ != 1000000000ull) {
      secs = 0;
      nanos = static_cast<uint64_t>(nanos_);
    } else {
      secs = 1;
      nanos = 0;
    }
  } else if (exp < 52) {
    secs = mant >> (52 - exp);
    // `mant << exp` overflows a u64 for large exponents; widening first keeps the
    // low 52 bits the mask keeps, which is all Rust's wrapping shift feeds it.
    unsigned __int128 t = (static_cast<unsigned __int128>(mant) << exp) & MANT_MASK;
    unsigned __int128 nanos_tmp = static_cast<unsigned __int128>(1000000000ull) * t;
    unsigned __int128 nanos_ = nanos_tmp >> 52;
    unsigned __int128 rem = nanos_tmp & ((static_cast<unsigned __int128>(1) << 52) - 1);
    unsigned __int128 rem_msb_mask = static_cast<unsigned __int128>(1) << 51;
    bool is_tie = rem == rem_msb_mask;
    bool is_even = (nanos_ & 1) == 0;
    bool rem_msb = (nanos_tmp & rem_msb_mask) == 0;
    bool add_ns = !(rem_msb || (is_even && is_tie));
    nanos_ += add_ns ? 1 : 0;
    if (nanos_ != 1000000000ull) {
      nanos = static_cast<uint64_t>(nanos_);
    } else {
      secs += 1;
      nanos = 0;
    }
  } else if (exp < 64) {
    secs = mant << (exp - 52);
    nanos = 0;
  } else {
    rtk::panic("can not convert float seconds to Duration: value is either too big or NaN");
  }
  // The header stores a Duration as a single uint64_t of nanoseconds (about 584
  // years), so anything longer than that cannot be represented here even though
  // Rust's Duration would hold it.
  if (secs > (UINT64_MAX - nanos) / 1000000000ull) {
    rtk::panic("can not convert float seconds to Duration: value is too large for rtk::Duration");
  }
  return from_nanos(secs * 1000000000ull + nanos);
}

// ---- Instant ------------------------------------------------------------------

namespace {

uint64_t monotonic_nanos() {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

}  // namespace

Instant Instant::now() {
  Instant i;
  i.ns_ = monotonic_nanos();
  return i;
}

Duration Instant::elapsed() const {
  // Rust's Instant::elapsed is `Instant::now() - self`.
  return Instant::now().duration_since(*this);
}

Duration Instant::duration_since(Instant earlier) const {
  return Duration::from_nanos(ns_ > earlier.ns_ ? ns_ - earlier.ns_ : 0);
}

// ---- SystemTime ---------------------------------------------------------------

SystemTime SystemTime::now() {
  struct timespec ts {};
  clock_gettime(CLOCK_REALTIME, &ts);
  SystemTime t;
  t.ns_ = static_cast<int64_t>(ts.tv_sec) * 1000000000ll + static_cast<int64_t>(ts.tv_nsec);
  return t;
}

Result<Duration> SystemTime::duration_since(SystemTime earlier) const {
  if (ns_ < earlier.ns_) {
    // std::time::SystemTimeError's Display.
    return Err(Error::msg("second time provided was later than self"));
  }
  return Duration::from_nanos(static_cast<uint64_t>(ns_ - earlier.ns_));
}

namespace chrono {

// ---- calendar arithmetic ------------------------------------------------------
//
// chrono stores a NaiveDate as a day count from 0000-01-01 and a NaiveTime as
// seconds from midnight plus a nanosecond count that reaches 1_000_000_000 on a
// leap second.

namespace {

constexpr int64_t UNIX_EPOCH_DAY = 719163;  // days_from_civil(1970, 1, 1) + 1

// Days from 1970-01-01 to the proleptic Gregorian date (Howard Hinnant's
// days_from_civil), the same mapping chrono's num_days_from_ce uses.
int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d) {
  y -= m <= 2 ? 1 : 0;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const uint32_t yoe = static_cast<uint32_t>(y - era * 400);            // [0, 399]
  const uint32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;  // [0, 365]
  const uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;           // [0, 146096]
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void civil_from_days(int64_t z, int64_t& y, uint32_t& m, uint32_t& d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const uint32_t doe = static_cast<uint32_t>(z - era * 146097);               // [0, 146096]
  const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;  // [0, 399]
  y = static_cast<int64_t>(yoe) + era * 400;
  const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);               // [0, 365]
  const uint32_t mp = (5 * doy + 2) / 153;                                    // [0, 11]
  d = doy - (153 * mp + 2) / 5 + 1;                                           // [1, 31]
  m = mp + (mp < 10 ? 3 : -9);                                                // [1, 12]
  y += m <= 2 ? 1 : 0;
}

bool is_leap_year(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

uint32_t days_in_month(int64_t y, uint32_t m) {
  static constexpr uint32_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return m == 2 && is_leap_year(y) ? 29 : kDays[m - 1];
}

uint32_t ordinal_of(int64_t y, uint32_t m, uint32_t d) {
  static constexpr uint32_t kCum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  return kCum[m - 1] + d + (m > 2 && is_leap_year(y) ? 1 : 0);
}

// chrono's Weekday::number_from_monday: 1 (Mon) .. 7 (Sun).
uint32_t iso_weekday_num(int64_t days) {
  // 1970-01-01 was a Thursday (4).
  int64_t w = (days + 3) % 7;  // 0 = Monday
  if (w < 0) w += 7;
  return static_cast<uint32_t>(w) + 1;
}

// chrono's NaiveDate::weeks_from: (ordinal - days_since(start) + 6) / 7, where
// `weekday` and `start` are chrono's Weekday indices (Monday = 0) and
// days_since(start) is how many days back the week's first day is.
uint32_t weeks_from(uint32_t ordinal, uint32_t weekday, uint32_t start) {
  uint32_t days_since = (weekday + 7 - start) % 7;
  return (ordinal + 6 - days_since) / 7;
}

// ISO 8601 week date year and week number, from the day count.
void iso_week_date(int64_t days, int64_t& iso_year, uint32_t& iso_week) {
  uint32_t weekday = iso_weekday_num(days);  // 1..7
  int64_t thursday = days + (4 - static_cast<int64_t>(weekday));
  int64_t thursday_year = 0;
  uint32_t tm = 0;
  uint32_t td = 0;
  civil_from_days(thursday, thursday_year, tm, td);
  int64_t jan1 = days_from_civil(thursday_year, 1, 1);
  iso_week = static_cast<uint32_t>((thursday - jan1) / 7 + 1);
  iso_year = thursday_year;
}

// The broken-down UTC fields of an instant: the NaiveDateTime chrono holds.
struct Naive {
  int64_t year = 1970;
  uint32_t month = 1;
  uint32_t day = 1;
  uint32_t hour = 0;
  uint32_t minute = 0;
  uint32_t second = 0;
  uint32_t nano = 0;  // `nanosecond()`, which reaches 1_000_000_000 on a leap second
};

Naive naive_from_secs_nanos(int64_t secs, uint32_t nanos) {
  int64_t days = secs / 86400;
  int64_t rem = secs % 86400;
  if (rem < 0) {
    rem += 86400;
    --days;
  }
  Naive n;
  civil_from_days(days, n.year, n.month, n.day);
  n.hour = static_cast<uint32_t>(rem / 3600);
  n.minute = static_cast<uint32_t>((rem % 3600) / 60);
  n.second = static_cast<uint32_t>(rem % 60);
  n.nano = nanos;
  return n;
}

int64_t day_count(const Naive& n) { return days_from_civil(n.year, n.month, n.day); }


const char* const kShortMonths[12] = {"Jan", "Feb", "Mar",     "Apr",     "May", "Jun",
                                      "Jul", "Aug", "Sep",     "Oct",     "Nov", "Dec"};
const char* const kLongMonths[12] = {"January", "February", "March",    "April",
                                     "May",     "June",     "July",     "August",
                                     "September", "October", "November", "December"};
// Indexed by num_days_from_sunday, as chrono indexes them.
const char* const kShortWeekdays[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* const kLongWeekdays[7] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                      "Thursday", "Friday", "Saturday"};

// chrono's write_two, which takes a u8: the tens and ones are produced by adding
// to '0' in a u8, so a value of 100 or more (which %C and %y can reach for a
// negative year, exactly as in chrono) wraps the way chrono's does.
std::string write_two(uint8_t v, bool space_pad) {
  if (v < 10 && space_pad) return std::string(1, ' ') + static_cast<char>('0' + v);
  return std::string(1, static_cast<char>('0' + static_cast<uint8_t>(v / 10))) +
         static_cast<char>('0' + static_cast<uint8_t>(v % 10));
}

std::string write_hundreds(uint32_t n) {
  return std::string(1, static_cast<char>('0' + n / 10)) + static_cast<char>('0' + n % 10);
}

// chrono's write_year with Pad::Zero: four digits in 1000..=9999, and an explicit
// sign outside 0..=9999 as ISO 8601 requires.
std::string write_year(int64_t year) {
  if (year >= 1000 && year <= 9999) {
    return write_hundreds(static_cast<uint32_t>(year / 100)) +
           write_hundreds(static_cast<uint32_t>(year % 100));
  }
  if (year >= 0 && year < 10000) return fmt::format("{:04}", year);
  return fmt::format("{:+05}", year);
}

// chrono's OffsetFormat with Pad::Zero: the minutes are rounded from the seconds
// offset ((off + 30) / 60), and the hours come from the same rounded total.
std::string format_offset(int32_t offset, bool colon) {
  int64_t off = offset;
  char sign = '+';
  if (off < 0) {
    sign = '-';
    off = -off;
  }
  int64_t total_minutes = (off + 30) / 60;
  uint32_t mins = static_cast<uint32_t>(total_minutes % 60);
  uint32_t hours = static_cast<uint32_t>(total_minutes / 60);
  std::string out;
  out += sign;
  out += write_hundreds(hours);
  if (colon) out += ':';
  out += write_hundreds(mins);
  return out;
}

// FixedOffset's Display, which is what %Z prints: "UTC" for the Utc zone, and the
// offset itself for a fixed one, with seconds when it has them.
std::string offset_display(int32_t offset, bool is_utc) {
  if (is_utc) return "UTC";
  int64_t off = offset;
  char sign = '+';
  if (off < 0) {
    sign = '-';
    off = -off;
  }
  int64_t sec = off % 60;
  int64_t mins = off / 60;
  int64_t min = mins % 60;
  int64_t hour = mins / 60;
  if (sec == 0) return fmt::format("{}{:02}:{:02}", sign, hour, min);
  return fmt::format("{}{:02}:{:02}:{:02}", sign, hour, min, sec);
}

// chrono's Fixed::Nanosecond, i.e. %.f: nothing at all when nano == 0, otherwise
// the shortest of 3, 6 or 9 digits that is exact.
std::string fraction_auto(uint32_t nano) {
  if (nano == 0) return "";
  if (nano % 1000000 == 0) return fmt::format(".{:03}", nano / 1000000);
  if (nano % 1000 == 0) return fmt::format(".{:06}", nano / 1000);
  return fmt::format(".{:09}", nano);
}

}  // namespace

DateTime DateTime::now_utc() {
  struct timespec ts {};
  clock_gettime(CLOCK_REALTIME, &ts);
  DateTime dt;
  dt.secs_ = static_cast<int64_t>(ts.tv_sec);
  dt.nanos_ = static_cast<uint32_t>(ts.tv_nsec);
  dt.offset_ = 0;
  return dt;
}

DateTime DateTime::now_local() {
  // Local::now() is Utc::now().with_timezone(&Local).
  return now_utc().to_local();
}

DateTime DateTime::from_timestamp(int64_t secs, uint32_t nanos) {
  DateTime dt;
  dt.secs_ = secs;
  dt.nanos_ = nanos;
  dt.offset_ = 0;
  return dt;
}

int64_t DateTime::timestamp() const { return secs_; }

int64_t DateTime::timestamp_millis() const {
  // chrono: timestamp() * 1000 + timestamp_subsec_millis().
  return secs_ * 1000 + static_cast<int64_t>(nanos_ / 1000000);
}

DateTime DateTime::with_offset(int32_t offset_seconds) const {
  DateTime dt = *this;
  dt.offset_ = offset_seconds;
  return dt;
}

DateTime DateTime::to_local() const {
  // Local is a FixedOffset found for this instant, through localtime_r.
  struct tm tmv {};
  time_t t = static_cast<time_t>(secs_);
  int32_t offset = 0;
  if (localtime_r(&t, &tmv) != nullptr) offset = static_cast<int32_t>(tmv.tm_gmtoff);
  DateTime dt = *this;
  dt.offset_ = offset;
  return dt;
}

std::string DateTime::to_rfc3339() const {
  // chrono's write_rfc3339 with SecondsFormat::AutoSi and use_z = false.
  Naive n = naive_from_secs_nanos(secs_ + offset_, nanos_);
  std::string out;
  const int64_t year = n.year;
  if (year >= 0 && year <= 9999) {
    out += write_hundreds(static_cast<uint32_t>(year / 100));
    out += write_hundreds(static_cast<uint32_t>(year % 100));
  } else {
    out += fmt::format("{:+05}", year);
  }
  out += '-';
  out += write_hundreds(n.month);
  out += '-';
  out += write_hundreds(n.day);
  out += 'T';
  uint32_t sec = n.second;
  uint32_t nano = n.nano;
  if (nano >= 1000000000) {
    sec += 1;
    nano -= 1000000000;
  }
  out += write_hundreds(n.hour);
  out += ':';
  out += write_hundreds(n.minute);
  out += ':';
  out += write_hundreds(sec);
  out += fraction_auto(nano);
  out += format_offset(offset_, true);
  return out;
}

std::string DateTime::format(std::string_view f) const {
  Naive n = naive_from_secs_nanos(secs_ + offset_, nanos_);
  const int64_t days = day_count(n);
  const uint32_t wfm = iso_weekday_num(days);  // 1..7
  std::string out;
  size_t i = 0;
  while (i < f.size()) {
    if (f[i] != '%') {
      out += f[i];
      ++i;
      continue;
    }
    ++i;
    if (i >= f.size()) rtk::panic("bad or unsupported format string");
    char spec = f[i++];
    switch (spec) {
      case 'Y':
        out += write_year(n.year);
        break;
      case 'C': {
        // div_euclid(100) as u8
        int64_t q = n.year / 100;
        if (n.year % 100 < 0) q -= 1;
        out += write_two(static_cast<uint8_t>(q), false);
        break;
      }
      case 'y': {
        // rem_euclid(100) as u8
        int64_t r = n.year % 100;
        if (r < 0) r += 100;
        out += write_two(static_cast<uint8_t>(r), false);
        break;
      }
      case 'm':
        out += write_two(n.month, false);
        break;
      case 'b':
      case 'h':
        out += kShortMonths[n.month - 1];
        break;
      case 'B':
        out += kLongMonths[n.month - 1];
        break;
      case 'd':
        out += write_two(n.day, false);
        break;
      case 'e':
        out += write_two(n.day, true);
        break;
      case 'a':
        out += kShortWeekdays[wfm % 7];
        break;
      case 'A':
        out += kLongWeekdays[wfm % 7];
        break;
      case 'w':
        out += static_cast<char>('0' + wfm % 7);
        break;
      case 'u':
        out += static_cast<char>('0' + wfm);
        break;
      case 'j':
        out += fmt::format("{:03}", ordinal_of(n.year, n.month, n.day));
        break;
      case 'U':
        // Week 1 starts with the first Sunday of the year; chrono's index is
        // Monday = 0, so Sunday is 6.
        out += write_two(weeks_from(ordinal_of(n.year, n.month, n.day), wfm - 1, 6), false);
        break;
      case 'W':
        out += write_two(weeks_from(ordinal_of(n.year, n.month, n.day), wfm - 1, 0), false);
        break;
      case 'V':
      case 'G': {
        int64_t iso_year = 0;
        uint32_t iso_week = 0;
        iso_week_date(days, iso_year, iso_week);
        if (spec == 'V') {
          out += write_two(iso_week, false);
        } else {
          out += write_year(iso_year);
        }
        break;
      }
      case 'F':
        out += write_year(n.year);
        out += '-';
        out += write_two(n.month, false);
        out += '-';
        out += write_two(n.day, false);
        break;
      case 'T':
      case 'X':
        // %T queues %H:%M:%S, so its seconds are %S's, leap second included.
        out += write_two(n.hour, false);
        out += ':';
        out += write_two(n.minute, false);
        out += ':';
        out += write_two(n.second + n.nano / 1000000000, false);
        break;
      case 'R':
        out += write_two(n.hour, false);
        out += ':';
        out += write_two(n.minute, false);
        break;
      case 'H':
        out += write_two(n.hour, false);
        break;
      case 'M':
        out += write_two(n.minute, false);
        break;
      case 'S':
        out += write_two(n.second + n.nano / 1000000000, false);
        break;
      case 'f':
        out += fmt::format("{:09}", n.nano % 1000000000);
        break;
      case 's':
        // chrono's Numeric::Timestamp on a DateTime: the local fields read back
        // as UTC, minus the offset, which is the instant itself.
        out += std::to_string(secs_);
        break;
      case 'z':
        out += format_offset(offset_, false);
        break;
      case 'Z':
        out += offset_display(offset_, offset_ == 0);
        break;
      case '%':
        out += '%';
        break;
      case ':':
        // chrono tests "::z" before ":z" after the colon; the colons are part of
        // what is matched, so an exact-length comparison is what decides.
        if (f.substr(i).rfind("::z", 0) == 0) {
          i += 3;
          out += format_offset(offset_, true);
        } else if (f.substr(i).rfind(":z", 0) == 0) {
          i += 2;
          out += format_offset(offset_, true);
        } else if (f.substr(i).rfind("z", 0) == 0) {
          i += 1;
          out += format_offset(offset_, true);
        } else {
          rtk::panic("bad or unsupported format string");
        }
        break;
      case '.': {
        if (i < f.size() && f[i] == 'f') {
          ++i;
          out += fraction_auto(n.nano);
        } else if (i + 1 < f.size() && (f[i] == '3' || f[i] == '6' || f[i] == '9') &&
                   f[i + 1] == 'f') {
          char digits = f[i];
          i += 2;
          if (digits == '3') {
            out += fmt::format(".{:03}", n.nano / 1000000 % 1000);
          } else if (digits == '6') {
            out += fmt::format(".{:06}", n.nano / 1000 % 1000000);
          } else {
            out += fmt::format(".{:09}", n.nano % 1000000000);
          }
        } else {
          rtk::panic("bad or unsupported format string");
        }
        break;
      }
      case '3':
      case '6':
      case '9': {
        // %3f, %6f, %9f: fixed fractional digits with no leading dot.
        if (i >= f.size() || f[i] != 'f') rtk::panic("bad or unsupported format string");
        ++i;
        if (spec == '3') {
          out += fmt::format("{:03}", n.nano / 1000000 % 1000);
        } else if (spec == '6') {
          out += fmt::format("{:06}", n.nano / 1000 % 1000000);
        } else {
          out += fmt::format("{:09}", n.nano % 1000000000);
        }
        break;
      }
      default:
        rtk::panic("bad or unsupported format string");
    }
  }
  return out;
}

uint32_t DateTime::weekday_from_monday() const {
  // chrono's Weekday::number_from_monday is 1..7; this accessor is Mon = 0.
  Naive n = naive_from_secs_nanos(secs_ + offset_, nanos_);
  return iso_weekday_num(day_count(n)) - 1;
}

namespace {

// The exact difference in nanoseconds, following chrono's
// NaiveDateTime::signed_duration_since. A leap second is stored as the second it
// labels (59) plus a nanosecond count of 1_000_000_000, and chrono corrects the
// seconds by one for it: `if self.secs > rhs.secs && rhs.frac >= 1e9 { secs += 1 }
// else if self.secs < rhs.secs && self.frac >= 1e9 { secs -= 1 }`.
__int128 exact_nanos_since(int64_t secs, uint32_t nanos, int64_t o_secs, uint32_t o_nanos) {
  __int128 total = static_cast<__int128>(secs - o_secs) * 1000000000 +
                   (static_cast<int64_t>(nanos) - static_cast<int64_t>(o_nanos));
  if (secs > o_secs && o_nanos >= 1000000000) {
    total += 1000000000;
  } else if (secs < o_secs && nanos >= 1000000000) {
    total -= 1000000000;
  }
  return total;
}

}  // namespace

int64_t DateTime::signed_seconds_since(const DateTime& o) const {
  // chrono's signed_duration_since(..).num_seconds(): the whole difference,
  // truncated towards zero, which C++'s integer division does.
  return static_cast<int64_t>(exact_nanos_since(secs_, nanos_, o.secs_, o.nanos_) / 1000000000);
}

int64_t DateTime::signed_millis_since(const DateTime& o) const {
  // chrono's TimeDelta::num_milliseconds(): the whole difference in milliseconds,
  // truncated towards zero, not num_seconds()*1000 plus a remainder.
  return static_cast<int64_t>(exact_nanos_since(secs_, nanos_, o.secs_, o.nanos_) / 1000000);
}

DateTime DateTime::plus_seconds(int64_t s) const {
  DateTime dt = *this;
  dt.secs_ = secs_ + s;
  return dt;
}

// ---- parsing ------------------------------------------------------------------

namespace {

std::string_view trim_start(std::string_view s) {
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\v' ||
                          s[i] == '\f' || s[i] == '\r'))
    ++i;
  return s.substr(i);
}

// chrono's scan::number: 1..max ASCII digits, no sign, overflowing to None.
bool scan_number(std::string_view s, size_t min, size_t max, std::string_view& rest,
                 int64_t& out) {
  size_t i = 0;
  int64_t v = 0;
  while (i < s.size() && i < max && s[i] >= '0' && s[i] <= '9') {
    int d = s[i] - '0';
    if (v > (INT64_MAX - d) / 10) return false;
    v = v * 10 + d;
    ++i;
  }
  if (i < min) return false;
  rest = s.substr(i);
  out = v;
  return true;
}

// chrono's scan::nanosecond: one to nine digits scaled to nanoseconds, with any
// further digits skipped.
bool scan_nanosecond(std::string_view s, std::string_view& rest, int64_t& out) {
  static constexpr int64_t SCALE[10] = {0,     100000000, 10000000, 1000000, 100000,
                                        10000, 1000,      100,      10,      1};
  size_t origlen = s.size();
  std::string_view r;
  int64_t v = 0;
  if (!scan_number(s, 1, 9, r, v)) return false;
  v *= SCALE[origlen - r.size()];
  size_t i = 0;
  while (i < r.size() && r[i] >= '0' && r[i] <= '9') ++i;
  rest = r.substr(i);
  out = v;
  return true;
}

// chrono's scan::nanosecond_fixed: exactly `digits` digits, no leading dot.
bool scan_nanosecond_fixed(std::string_view s, size_t digits, std::string_view& rest,
                           int64_t& out) {
  static constexpr int64_t SCALE[10] = {0,     100000000, 10000000, 1000000, 100000,
                                        10000, 1000,      100,      10,      1};
  std::string_view r;
  int64_t v = 0;
  if (!scan_number(s, digits, digits, r, v)) return false;
  rest = r;
  out = v * SCALE[digits];
  return true;
}

// chrono's scan::timezone_offset, with the given allow_zulu, no missing minutes
// and the U+2212 minus sign allowed. `mandatory_colon` is scan::char(':'), the
// separator parse_rfc3339 passes; otherwise it is colon_or_space, which the
// strftime specifiers use.
bool scan_timezone_offset(std::string_view s, bool allow_zulu, bool mandatory_colon,
                          std::string_view& rest, int32_t& out) {
  if (allow_zulu && !s.empty() && (s[0] == 'Z' || s[0] == 'z')) {
    rest = s.substr(1);
    out = 0;
    return true;
  }
  bool negative = false;
  if (!s.empty() && s[0] == '+') {
    s.remove_prefix(1);
  } else if (!s.empty() && s[0] == '-') {
    s.remove_prefix(1);
    negative = true;
  } else if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xE2 &&
             static_cast<unsigned char>(s[1]) == 0x88 &&
             static_cast<unsigned char>(s[2]) == 0x92) {
    s.remove_prefix(3);  // MINUS SIGN, U+2212
    negative = true;
  } else {
    return false;
  }
  if (s.size() < 2) return false;
  if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') return false;
  int32_t hours = (s[0] - '0') * 10 + (s[1] - '0');
  s.remove_prefix(2);
  // The separator: one mandatory ':' in RFC 3339, any number of colons and
  // whitespace in the strftime specifiers.
  if (mandatory_colon) {
    if (s.empty() || s[0] != ':') return false;
    s.remove_prefix(1);
  } else {
    size_t skip = 0;
    while (skip < s.size() && (s[skip] == ':' || s[skip] == ' ' || s[skip] == '\t' ||
                               s[skip] == '\n' || s[skip] == '\r' || s[skip] == '\v' ||
                               s[skip] == '\f'))
      ++skip;
    s.remove_prefix(skip);
  }
  if (s.size() < 2) return false;
  if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') return false;
  if (s[0] > '5') return false;  // minutes 00..59
  int32_t minutes = (s[0] - '0') * 10 + (s[1] - '0');
  s.remove_prefix(2);
  int32_t seconds = hours * 3600 + minutes * 60;
  rest = s;
  out = negative ? -seconds : seconds;
  return true;
}

bool ascii_eq_ignore_case(std::string_view a, std::string_view b) {
  if (a.size() < b.size()) return false;
  for (size_t i = 0; i < b.size(); ++i) {
    if (static_cast<char>(a[i] | 32) != static_cast<char>(b[i] | 32)) return false;
  }
  return true;
}

// chrono's scan::short_or_long_month0: the first three letters of the month name,
// then five letters of its tail when they match.
bool scan_long_month0(std::string_view s, std::string_view& rest, int64_t& month0) {
  static const char* const kSuffixes[12] = {"uary", "ruary", "ch",    "il",  "",    "e",
                                            "y",    "ust",   "tember", "ober", "ember", "ember"};
  if (s.size() < 3) return false;
  char a = static_cast<char>(s[0] | 32);
  char b = static_cast<char>(s[1] | 32);
  char c = static_cast<char>(s[2] | 32);
  int found = -1;
  for (int i = 0; i < 12 && found < 0; ++i) {
    const char* n = kShortMonths[i];
    if (static_cast<char>(n[0] | 32) == a && static_cast<char>(n[1] | 32) == b &&
        static_cast<char>(n[2] | 32) == c)
      found = i;
  }
  if (found < 0) return false;
  std::string_view r = s.substr(3);
  std::string_view suffix = kSuffixes[found];
  if (ascii_eq_ignore_case(r, suffix)) r.remove_prefix(suffix.size());
  rest = r;
  month0 = found;
  return true;
}

// The fields chrono's Parsed holds, restricted to what rtk's format strings set.
struct Parsed {
  std::optional<int64_t> year;
  std::optional<int64_t> month;
  std::optional<int64_t> day;
  std::optional<int64_t> ordinal;
  std::optional<int64_t> hour_div_12;
  std::optional<int64_t> hour_mod_12;
  std::optional<int64_t> minute;
  std::optional<int64_t> second;
  std::optional<int64_t> nanosecond;
};

// chrono's Parsed::set_if_consistent and the setters rtk's formats reach: a field
// already set to a different value makes the whole parse IMPOSSIBLE.
bool set_if_consistent(std::optional<int64_t>& field, int64_t v) {
  if (field && *field != v) return false;
  field = v;
  return true;
}

bool set_month(Parsed& p, int64_t v) {
  if (v < 1 || v > 12) return false;
  return set_if_consistent(p.month, v);
}

bool set_day(Parsed& p, int64_t v) {
  if (v < 1 || v > 31) return false;
  return set_if_consistent(p.day, v);
}

bool set_ordinal(Parsed& p, int64_t v) {
  if (v < 1 || v > 366) return false;
  return set_if_consistent(p.ordinal, v);
}

bool set_hour(Parsed& p, int64_t v) {
  if (v < 0 || v > 23) return false;
  return set_if_consistent(p.hour_div_12, v / 12) && set_if_consistent(p.hour_mod_12, v % 12);
}

bool set_minute(Parsed& p, int64_t v) {
  if (v < 0 || v > 59) return false;
  return set_if_consistent(p.minute, v);
}

bool set_second(Parsed& p, int64_t v) {
  if (v < 0 || v > 60) return false;  // chrono allows 60 for a leap second
  return set_if_consistent(p.second, v);
}

bool set_nanosecond(Parsed& p, int64_t v) {
  if (v < 0 || v > 999999999) return false;
  return set_if_consistent(p.nanosecond, v);
}

bool set_year(Parsed& p, int64_t v) {
  // Parsed::set_year rejects anything outside i32, and NaiveDate holds the
  // narrower -262144..=262143 range.
  if (v < -262144 || v > 262143) return false;
  return set_if_consistent(p.year, v);
}

enum class Field {
  Literal,
  Space,
  Year,
  Ordinal,
  Month,
  Day,
  Hour,
  Minute,
  Second,
  Nanosecond,          // %f, a numeric of width 9
  NanosecondDot,       // %.f
  NanosecondDotFixed,  // %.3f, %.6f, %.9f
  NanosecondFixed,     // %3f, %6f, %9f
  ShortMonth,          // %b
};

struct Item {
  Field field = Field::Literal;
  std::string_view literal;
  size_t fixed = 0;    // the digit count of %.3f and friends
  size_t width = 0;    // the intrinsic width of a numeric specifier
  bool signed_ = false;  // %Y accepts an explicit sign
};

bool parse_items(std::string_view f, std::vector<Item>& items) {
  size_t i = 0;
  while (i < f.size()) {
    char c = f[i];
    if (c == '%') {
      ++i;
      if (i >= f.size()) return false;
      char spec = f[i++];
      Item it;
      switch (spec) {
        case 'Y':
          it.field = Field::Year;
          it.width = 4;
          it.signed_ = true;
          break;
        case 'm':
          it.field = Field::Month;
          it.width = 2;
          break;
        case 'd':
          it.field = Field::Day;
          it.width = 2;
          break;
        case 'j':
          it.field = Field::Ordinal;
          it.width = 3;
          break;
        case 'H':
          it.field = Field::Hour;
          it.width = 2;
          break;
        case 'M':
          it.field = Field::Minute;
          it.width = 2;
          break;
        case 'S':
          it.field = Field::Second;
          it.width = 2;
          break;
        case 'f':
          it.field = Field::Nanosecond;
          it.width = 9;
          break;
        case 'b':
        case 'h':
          it.field = Field::ShortMonth;
          break;
        case '%':
          it.field = Field::Literal;
          it.literal = "%";
          break;
        case 't':
        case 'n':
          it.field = Field::Space;
          break;
        // %F %T %R expand to the items chrono's StrftimeItems queues, so that a
        // failure in the middle behaves the same way.
        case 'F':
        case 'T':
        case 'R': {
          auto literal = [&items](std::string_view s) {
            Item l;
            l.field = Field::Literal;
            l.literal = s;
            items.push_back(l);
          };
          auto numeric = [&items](Field field, size_t width) {
            Item n;
            n.field = field;
            n.width = width;
            items.push_back(n);
          };
          if (spec == 'F') {
            numeric(Field::Year, 4);
            items.back().signed_ = true;
            literal("-");
            numeric(Field::Month, 2);
            literal("-");
            numeric(Field::Day, 2);
          } else if (spec == 'T') {
            numeric(Field::Hour, 2);
            literal(":");
            numeric(Field::Minute, 2);
            literal(":");
            numeric(Field::Second, 2);
          } else {
            numeric(Field::Hour, 2);
            literal(":");
            numeric(Field::Minute, 2);
          }
          continue;
        }
        case '.': {
          if (i >= f.size()) return false;
          char d = f[i++];
          if (d == 'f') {
            it.field = Field::NanosecondDot;
          } else if (d == '3' || d == '6' || d == '9') {
            if (i >= f.size() || f[i] != 'f') return false;
            ++i;
            it.field = Field::NanosecondDotFixed;
            it.fixed = static_cast<size_t>(d - '0');
          } else {
            return false;
          }
          break;
        }
        case '3':
        case '6':
        case '9': {
          // %3f, %6f, %9f: the same digits without the leading dot.
          if (i >= f.size() || f[i] != 'f') return false;
          ++i;
          it.field = Field::NanosecondFixed;
          it.fixed = static_cast<size_t>(spec - '0');
          break;
        }
        default:
          return false;
      }
      items.push_back(it);
      continue;
    }
    if (c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r') {
      size_t start = i;
      while (i < f.size() && (f[i] == ' ' || f[i] == '\t' || f[i] == '\n' || f[i] == '\v' ||
                              f[i] == '\f' || f[i] == '\r'))
        ++i;
      Item it;
      it.field = Field::Space;
      it.literal = f.substr(start, i - start);
      items.push_back(it);
      continue;
    }
    size_t start = i;
    while (i < f.size() && f[i] != ' ' && f[i] != '\t' && f[i] != '\n' && f[i] != '\v' &&
           f[i] != '\f' && f[i] != '\r' && f[i] != '%')
      ++i;
    Item it;
    it.field = Field::Literal;
    it.literal = f.substr(start, i - start);
    items.push_back(it);
  }
  return true;
}

// Parsed::to_naive_time, whose fields are complete only with an hour and a minute.
bool to_naive_time(const Parsed& p, uint32_t& hour, uint32_t& minute, uint32_t& second,
                   uint32_t& nano) {
  if (!p.hour_div_12 || !p.hour_mod_12) return false;
  if (*p.hour_div_12 < 0 || *p.hour_div_12 > 1) return false;
  if (*p.hour_mod_12 < 0 || *p.hour_mod_12 > 11) return false;
  hour = static_cast<uint32_t>(*p.hour_div_12 * 12 + *p.hour_mod_12);
  if (!p.minute) return false;
  if (*p.minute < 0 || *p.minute > 59) return false;
  minute = static_cast<uint32_t>(*p.minute);
  second = 0;
  nano = 0;
  if (p.second) {
    if (*p.second < 0 || *p.second > 59) {
      if (*p.second != 60) return false;
      second = 59;
      nano = 1000000000;  // a leap second
    } else {
      second = static_cast<uint32_t>(*p.second);
    }
  }
  if (p.nanosecond) {
    if (*p.nanosecond < 0 || *p.nanosecond > 999999999) return false;
    if (!p.second) return false;  // a nanosecond with no second is NOT_ENOUGH
    nano += static_cast<uint32_t>(*p.nanosecond);
  }
  return true;
}

}  // namespace

std::optional<DateTime> DateTime::parse_from_rfc3339(std::string_view s) {
  // chrono's format::parse::parse_rfc3339, which is stricter than the relaxed
  // parser `%+` and `FromStr` use: exactly 19 leading bytes in the layout
  // YYYY-MM-DD[Tt ]HH:MM:SS, then the fraction and the offset.
  if (s.size() < 19) return std::nullopt;
  auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
  for (size_t i = 0; i < 19; ++i) {
    if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16) continue;
    if (!is_digit(s[i])) return std::nullopt;
  }
  if (s[4] != '-' || s[7] != '-') return std::nullopt;
  if (s[10] != 't' && s[10] != 'T' && s[10] != ' ') return std::nullopt;
  if (s[13] != ':' || s[16] != ':') return std::nullopt;

  int64_t year = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
  uint32_t month = static_cast<uint32_t>((s[5] - '0') * 10 + (s[6] - '0'));
  uint32_t day = static_cast<uint32_t>((s[8] - '0') * 10 + (s[9] - '0'));
  if (month < 1 || month > 12) return std::nullopt;
  if (day < 1 || day > days_in_month(year, month)) return std::nullopt;

  uint32_t hour = static_cast<uint32_t>((s[11] - '0') * 10 + (s[12] - '0'));
  uint32_t min = static_cast<uint32_t>((s[14] - '0') * 10 + (s[15] - '0'));
  uint32_t sec = static_cast<uint32_t>((s[17] - '0') * 10 + (s[18] - '0'));
  if (hour > 23 || min > 59 || sec > 60) return std::nullopt;
  uint32_t extra_nanos = 0;
  if (sec == 60) {
    sec = 59;
    extra_nanos = 1000000000;
  }

  uint32_t nano;
  std::string_view rest;
  if (s.size() > 19 && s[19] == '.') {
    std::string_view r;
    int64_t v = 0;
    if (!scan_nanosecond(s.substr(20), r, v)) return std::nullopt;
    nano = extra_nanos + static_cast<uint32_t>(v);
    rest = r;
  } else {
    nano = extra_nanos;
    rest = s.substr(19);
  }

  std::string_view after;
  int32_t offset = 0;
  if (!scan_timezone_offset(rest, true, true, after, offset)) return std::nullopt;
  if (!after.empty()) return std::nullopt;  // TOO_LONG
  // FixedOffset::east_opt: -86400 < secs < 86400.
  if (!(offset > -86400 && offset < 86400)) return std::nullopt;

  DateTime dt;
  dt.secs_ = days_from_civil(year, month, day) * 86400 + static_cast<int64_t>(hour) * 3600 +
             static_cast<int64_t>(min) * 60 + static_cast<int64_t>(sec) - offset;
  dt.nanos_ = nano;
  dt.offset_ = offset;
  return dt;
}

std::optional<DateTime> DateTime::parse_naive_utc(std::string_view s, std::string_view f) {
  // NaiveDateTime::parse_from_str, which runs chrono's parse::parse and then
  // Parsed::to_naive_datetime_with_offset(0); `.and_utc()` makes it UTC.
  std::vector<Item> items;
  if (!parse_items(f, items)) return std::nullopt;

  Parsed p;
  std::string_view rest = s;
  for (const Item& item : items) {
    switch (item.field) {
      case Field::Literal:
        if (rest.size() < item.literal.size()) return std::nullopt;
        if (rest.compare(0, item.literal.size(), item.literal) != 0) return std::nullopt;
        rest.remove_prefix(item.literal.size());
        break;
      case Field::Space:
        rest = trim_start(rest);
        break;
      case Field::ShortMonth: {
        std::string_view r;
        int64_t month0 = 0;
        if (!scan_long_month0(rest, r, month0)) return std::nullopt;
        if (!set_month(p, month0 + 1)) return std::nullopt;
        rest = r;
        break;
      }
      case Field::NanosecondDot:
      case Field::NanosecondDotFixed: {
        // Both consume nothing when there is no dot, as chrono's arms do.
        if (!rest.empty() && rest[0] == '.') {
          std::string_view r;
          int64_t v = 0;
          bool ok = item.field == Field::NanosecondDot
                        ? scan_nanosecond(rest.substr(1), r, v)
                        : scan_nanosecond_fixed(rest.substr(1), item.fixed, r, v);
          if (!ok) return std::nullopt;
          if (!set_nanosecond(p, v)) return std::nullopt;
          rest = r;
        }
        break;
      }
      case Field::NanosecondFixed: {
        if (rest.size() < item.fixed) return std::nullopt;
        std::string_view r;
        int64_t v = 0;
        if (!scan_nanosecond_fixed(rest, item.fixed, r, v)) return std::nullopt;
        if (!set_nanosecond(p, v)) return std::nullopt;
        rest = r;
        break;
      }
      default: {
        // A numeric item: chrono trims leading whitespace, then reads up to the
        // specifier's intrinsic width, honouring an explicit sign only for %Y.
        std::string_view t = trim_start(rest);
        std::string_view r;
        int64_t v = 0;
        if (item.signed_ && !t.empty() && (t[0] == '-' || t[0] == '+')) {
          bool negative = t[0] == '-';
          if (!scan_number(t.substr(1), 1, static_cast<size_t>(-1), r, v)) return std::nullopt;
          if (negative) v = -v;
        } else if (!scan_number(t, 1, item.width, r, v)) {
          return std::nullopt;
        }
        rest = r;
        bool ok = false;
        switch (item.field) {
          case Field::Year: ok = set_year(p, v); break;
          case Field::Ordinal: ok = set_ordinal(p, v); break;
          case Field::Month: ok = set_month(p, v); break;
          case Field::Day: ok = set_day(p, v); break;
          case Field::Hour: ok = set_hour(p, v); break;
          case Field::Minute: ok = set_minute(p, v); break;
          case Field::Second: ok = set_second(p, v); break;
          case Field::Nanosecond: ok = set_nanosecond(p, v); break;
          default: return std::nullopt;
        }
        if (!ok) return std::nullopt;
        break;
      }
    }
  }
  if (!rest.empty()) return std::nullopt;  // TOO_LONG

  // Parsed::to_naive_date: a year, a month and a day, or a year and an ordinal.
  if (!p.year) return std::nullopt;
  int64_t year = *p.year;
  uint32_t month;
  uint32_t day;
  if (p.month && p.day) {
    month = static_cast<uint32_t>(*p.month);
    day = static_cast<uint32_t>(*p.day);
    if (day < 1 || day > days_in_month(year, month)) return std::nullopt;
    if (p.ordinal && *p.ordinal != ordinal_of(year, month, day)) return std::nullopt;
  } else if (p.ordinal) {
    int64_t ordinal = *p.ordinal;
    uint32_t year_len = is_leap_year(year) ? 366 : 365;
    if (ordinal < 1 || ordinal > year_len) return std::nullopt;
    month = 1;
    while (ordinal > static_cast<int64_t>(days_in_month(year, month))) {
      ordinal -= days_in_month(year, month);
      ++month;
    }
    day = static_cast<uint32_t>(ordinal);
  } else {
    return std::nullopt;
  }

  uint32_t hour = 0;
  uint32_t minute = 0;
  uint32_t second = 0;
  uint32_t nano = 0;
  if (!to_naive_time(p, hour, minute, second, nano)) return std::nullopt;

  return DateTime::from_timestamp(days_from_civil(year, month, day) * 86400 +
                                      static_cast<int64_t>(hour) * 3600 +
                                      static_cast<int64_t>(minute) * 60 +
                                      static_cast<int64_t>(second),
                                  nano);
}

}  // namespace chrono
}  // namespace rtk

namespace rtk {

std::optional<SystemTime> SystemTime::checked_add(Duration d) const {
  int64_t out;
  if (d.as_nanos() > static_cast<uint64_t>(INT64_MAX) ||
      __builtin_add_overflow(ns_, static_cast<int64_t>(d.as_nanos()), &out))
    return std::nullopt;
  return from_unix_nanos(out);
}

std::optional<SystemTime> SystemTime::checked_sub(Duration d) const {
  int64_t out;
  if (d.as_nanos() > static_cast<uint64_t>(INT64_MAX) ||
      __builtin_sub_overflow(ns_, static_cast<int64_t>(d.as_nanos()), &out))
    return std::nullopt;
  return from_unix_nanos(out);
}

}  // namespace rtk
