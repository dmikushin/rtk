// std::path::{Path, PathBuf} with Rust's (Unix) semantics.
//
// The component walker below is std::path::Components (library/std/src/path.rs,
// the Unix configuration: no prefixes, has_physical_root is "starts with /"),
// translated state for state, because every other Path method is defined in
// terms of it. is_sep_byte is '/' and is_verbatim_sep never applies here.

#include "compat/path.hpp"

#include "compat/fs.hpp"

#include <cstdint>
#include <utility>

namespace rtk {

namespace {

using sv = std::string_view;

bool is_sep_byte(char b) { return b == '/'; }

// ---- UTF-8 -----------------------------------------------------------------
//
// Rust's OsStr holds arbitrary bytes and `to_string_lossy`/`to_str` decode them
// as UTF-8. This is core's Utf8Chunks (library/core/src/str/lossy.rs) — Path
// deliberately does not depend on compat/str, which is a separate translation.

/// https://tools.ietf.org/html/rfc3629
size_t utf8_char_width(uint8_t b) {
  if (b < 0x80) return 1;
  if (b < 0xC2) return 0;
  if (b < 0xE0) return 2;
  if (b < 0xF0) return 3;
  if (b < 0xF5) return 4;
  return 0;
}

struct Utf8Chunk {
  sv valid;
  sv invalid;
};

class Utf8Chunks {
 public:
  explicit Utf8Chunks(sv source) : source_(source) {}

  std::optional<Utf8Chunk> next() {
    if (source_.empty()) return std::nullopt;

    constexpr uint8_t TAG_CONT_U8 = 128;
    auto safe_get = [this](size_t i) -> uint8_t {
      return i < source_.size() ? static_cast<uint8_t>(source_[i]) : 0;
    };

    size_t i = 0;
    size_t valid_up_to = 0;
    while (i < source_.size()) {
      auto byte = static_cast<uint8_t>(source_[i]);
      ++i;

      if (byte < 128) {
        // This could be a `1 => ...` case in the match below, but for
        // the common case of all-ASCII inputs, we bypass loading the
        // sizeable UTF8_CHAR_WIDTH table into cache.
      } else {
        bool broken = false;
        switch (utf8_char_width(byte)) {
          case 2:
            if ((safe_get(i) & 192) != TAG_CONT_U8) broken = true;
            else ++i;
            break;
          case 3:
            switch (byte) {
              case 0xE0: broken = safe_get(i) < 0xA0 || safe_get(i) > 0xBF; break;
              case 0xED: broken = safe_get(i) < 0x80 || safe_get(i) > 0x9F; break;
              case 0xE1: case 0xE2: case 0xE3: case 0xE4: case 0xE5: case 0xE6:
              case 0xE7: case 0xE8: case 0xE9: case 0xEA: case 0xEB: case 0xEC:
              case 0xEE: case 0xEF:
                broken = safe_get(i) < 0x80 || safe_get(i) > 0xBF;
                break;
              default:
                broken = true;
                break;
            }
            if (broken) break;
            ++i;
            if ((safe_get(i) & 192) != TAG_CONT_U8) broken = true;
            else ++i;
            break;
          case 4:
            switch (byte) {
              case 0xF0: broken = safe_get(i) < 0x90 || safe_get(i) > 0xBF; break;
              case 0xF4: broken = safe_get(i) < 0x80 || safe_get(i) > 0x8F; break;
              case 0xF1: case 0xF2: case 0xF3:
                broken = safe_get(i) < 0x80 || safe_get(i) > 0xBF;
                break;
              default:
                broken = true;
                break;
            }
            if (broken) break;
            ++i;
            if ((safe_get(i) & 192) != TAG_CONT_U8) broken = true;
            else ++i;
            if (!broken) {
              if ((safe_get(i) & 192) != TAG_CONT_U8) broken = true;
              else ++i;
            }
            break;
          default:
            broken = true;
            break;
        }
        if (broken) break;
      }

      valid_up_to = i;
    }

    sv inspected = source_.substr(0, i);
    source_ = source_.substr(i);
    return Utf8Chunk{inspected.substr(0, valid_up_to), inspected.substr(valid_up_to)};
  }

 private:
  sv source_;
};

/// `String::from_utf8_lossy`
std::string from_utf8_lossy(sv v) {
  constexpr sv REPLACEMENT = "\uFFFD";

  Utf8Chunks iter(v);
  auto chunk = iter.next();
  if (!chunk) return "";
  if (chunk->invalid.empty()) return std::string(chunk->valid);

  std::string res;
  res += chunk->valid;
  res += REPLACEMENT;
  while (auto next_chunk = iter.next()) {
    res += next_chunk->valid;
    if (!next_chunk->invalid.empty()) res += REPLACEMENT;
  }
  return res;
}

/// `std::str::from_utf8(bytes).is_ok()`
bool is_valid_utf8(sv v) {
  Utf8Chunks iter(v);
  auto chunk = iter.next();
  return !chunk || chunk->invalid.empty();
}

/// `format!("{:?}", extension)` on Unix: quoted, invalid bytes as \xHH.
/// Only the reachable case is modelled exactly: the panic below fires when the
/// extension contains a separator, so the bytes are ASCII in practice. Valid
/// multi-byte UTF-8 passes through as Rust's `escape_debug` leaves printable
/// characters alone.
std::string debug_os_str(sv s) {
  std::string out = "\"";
  size_t i = 0;
  while (i < s.size()) {
    auto b = static_cast<uint8_t>(s[i]);
    size_t len = utf8_char_width(b);
    bool valid = len != 0 && i + len <= s.size() &&
                 is_valid_utf8(sv(s).substr(i, len));
    if (!valid) {
      out += fmt::format("\\x{:02X}", b);
      ++i;
      continue;
    }
    sv c = s.substr(i, len);
    i += len;
    switch (b) {
      case '\t': out += "\\t"; continue;
      case '\r': out += "\\r"; continue;
      case '\n': out += "\\n"; continue;
      case '\\': out += "\\\\"; continue;
      case '"': out += "\\\""; continue;
      default: break;
    }
    if (b < 0x20 || b == 0x7f) {
      out += fmt::format("\\u{{{:x}}}", b);
      continue;
    }
    out += c;
  }
  out += "\"";
  return out;
}

// ---- Component parsing -----------------------------------------------------

// Component parsing works by a double-ended state machine; the cursors at the
// front and back of the path each keep track of what parts of the path have
// been consumed so far.
enum class State {
  Prefix = 0,    // c:
  StartDir = 1,  // / or . or nothing
  Body = 2,      // foo/bar/baz
  Done = 3,
};

struct Component {
  // Same order as std's Component, which its derived Ord relies on.
  enum class Kind { Prefix, RootDir, CurDir, ParentDir, Normal } kind;
  sv raw{};           // Normal only
  size_t offset = 0;  // byte offset of `raw` within the whole path

  bool is_normal() const { return kind == Kind::Normal; }
  // Normal | CurDir | ParentDir
  bool is_dir_suffix() const {
    return kind == Kind::Normal || kind == Kind::CurDir || kind == Kind::ParentDir;
  }
};

bool components_equal(const Component& a, const Component& b) {
  if (a.kind != b.kind) return false;
  if (a.kind != Component::Kind::Normal) return true;
  return a.raw == b.raw;
}

/// Component's `Ord`: by variant, then Normal by bytes.
int compare_components(const Component& a, const Component& b) {
  int ak = static_cast<int>(a.kind);
  int bk = static_cast<int>(b.kind);
  if (ak != bk) return ak < bk ? -1 : 1;
  if (a.kind != Component::Kind::Normal) return 0;
  int c = a.raw.compare(b.raw);
  return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

/// An iterator over the components of a path.
class Components {
 public:
  explicit Components(sv path)
      : full_(path),
        path_(path),
        has_physical_root_(!path.empty() && is_sep_byte(path[0])),
        front_(State::StartDir),  // HAS_PREFIXES is false: no Prefix state
        back_(State::Body) {}

  std::optional<Component> next() {
    while (!finished()) {
      switch (front_) {
        // most likely case first
        case State::Body:
          if (!path_.empty()) {
            auto [size, comp] = parse_next_component();
            path_ = path_.substr(size);
            if (comp) return comp;
            break;
          }
          front_ = State::Done;
          break;
        case State::StartDir:
          front_ = State::Body;
          if (has_physical_root_) {
            path_ = path_.substr(1);
            return Component{Component::Kind::RootDir};
          } else if (include_cur_dir()) {
            path_ = path_.substr(1);
            return Component{Component::Kind::CurDir};
          }
          break;
        case State::Prefix:
          front_ = State::StartDir;
          break;
        case State::Done:
          break;
      }
    }
    return std::nullopt;
  }

  std::optional<Component> next_back() {
    while (!finished()) {
      switch (back_) {
        case State::Body:
          if (path_.size() > len_before_body()) {
            auto [size, comp] = parse_next_component_back();
            path_ = path_.substr(0, path_.size() - size);
            if (comp) return comp;
            break;
          }
          back_ = State::StartDir;
          break;
        case State::StartDir:
          back_ = State::Done;
          if (has_physical_root_) {
            path_ = path_.substr(0, path_.size() - 1);
            return Component{Component::Kind::RootDir};
          } else if (include_cur_dir()) {
            path_ = path_.substr(0, path_.size() - 1);
            return Component{Component::Kind::CurDir};
          }
          break;
        case State::Prefix:
          back_ = State::Done;
          return std::nullopt;
        case State::Done:
          break;
      }
    }
    return std::nullopt;
  }

  /// Extracts a slice corresponding to the portion of the path remaining for
  /// iteration (`as_path`).
  sv as_path() const {
    Components comps = *this;
    if (comps.front_ == State::Body) comps.trim_left();
    if (comps.back_ == State::Body) comps.trim_right();
    return comps.path_;
  }

 private:
  // is the iteration complete?
  bool finished() const {
    return front_ == State::Done || back_ == State::Done || front_ > back_;
  }

  // Should the normalized path include a leading . ?
  bool include_cur_dir() const {
    if (has_physical_root_) return false;
    sv slice = path_;  // prefix_remaining() is 0 without prefixes
    if (slice.empty()) return false;
    if (slice == ".") return true;
    return slice[0] == '.' && slice.size() > 1 && is_sep_byte(slice[1]);
  }

  // Given the iteration so far, how much of the pre-State::Body path is left?
  size_t len_before_body() const {
    size_t root = (front_ <= State::StartDir && has_physical_root_) ? 1 : 0;
    size_t cur_dir = (front_ <= State::StartDir && include_cur_dir()) ? 1 : 0;
    return root + cur_dir;
  }

  // parse a given byte sequence following the OsStr encoding into the
  // corresponding path component
  static std::optional<Component> parse_single_component(sv comp, size_t offset) {
    // "." components are normalized away, except at the beginning of a path,
    // which is treated separately via `include_cur_dir`
    if (comp == ".") return std::nullopt;
    if (comp == "..") return Component{Component::Kind::ParentDir};
    if (comp.empty()) return std::nullopt;
    return Component{Component::Kind::Normal, comp, offset};
  }

  // byte offset of `path_` within `full_`
  size_t path_offset() const { return static_cast<size_t>(path_.data() - full_.data()); }

  // parse a component from the left, saying how many bytes to consume to
  // remove the component
  std::pair<size_t, std::optional<Component>> parse_next_component() const {
    auto i = path_.find('/');
    size_t extra = i == sv::npos ? 0 : 1;
    sv comp = i == sv::npos ? path_ : path_.substr(0, i);
    return {comp.size() + extra, parse_single_component(comp, path_offset())};
  }

  // parse a component from the right, saying how many bytes to consume to
  // remove the component
  std::pair<size_t, std::optional<Component>> parse_next_component_back() const {
    size_t start = len_before_body();
    sv body = path_.substr(start);
    auto i = body.rfind('/');
    size_t extra = i == sv::npos ? 0 : 1;
    sv comp = i == sv::npos ? body : body.substr(i + 1);
    // `comp` is a suffix of `path_`
    return {comp.size() + extra,
            parse_single_component(comp, path_offset() + path_.size() - comp.size())};
  }

  // trim away repeated separators (i.e., empty components) on the left
  void trim_left() {
    while (!path_.empty()) {
      auto [size, comp] = parse_next_component();
      if (comp) return;
      path_ = path_.substr(size);
    }
  }

  // trim away repeated separators (i.e., empty components) on the right
  void trim_right() {
    while (path_.size() > len_before_body()) {
      auto [size, comp] = parse_next_component_back();
      if (comp) return;
      path_ = path_.substr(0, path_.size() - size);
    }
  }

  sv full_;
  sv path_;
  bool has_physical_root_;
  State front_;
  State back_;
};

/// `self.components().rev()`: std's `Rev` drives `next_back` from `next`.
class RevComponents {
 public:
  explicit RevComponents(Components c) : c_(c) {}
  std::optional<Component> next() { return c_.next_back(); }

 private:
  Components c_;
};

// Iterate through `iter` while it matches `prefix`; return `None` if `prefix`
// is not a prefix of `iter`, otherwise return `Some(iter_after_prefix)` giving
// `iter` after having exhausted `prefix`.
template <typename I, typename J>
std::optional<I> iter_after(I iter, J prefix) {
  while (true) {
    I iter_next = iter;
    auto x = iter_next.next();
    auto y = prefix.next();
    if (x && y) {
      if (components_equal(*x, *y)) {
        // `(Some(ref x), Some(ref y)) if x == y` => ()
      } else {
        return std::nullopt;  // (Some(_), Some(_)) => return None
      }
    } else if (x) {  // (Some(_), None) => return Some(iter)
      return iter;
    } else if (!y) {  // (None, None) => return Some(iter)
      return iter;
    } else {  // (None, Some(_)) => return None
      return std::nullopt;
    }
    iter = iter_next;
  }
}

// basic workhorse for splitting stem and extension
std::pair<std::optional<sv>, std::optional<sv>> rsplit_file_at_dot(sv file) {
  if (file == "..") return {file, std::nullopt};

  auto i = file.rfind('.');
  if (i == sv::npos) return {file, std::nullopt};

  std::optional<sv> before = file.substr(0, i);
  std::optional<sv> after = file.substr(i + 1);
  if (before->empty()) return {file, std::nullopt};
  return {before, after};
}

void validate_extension(sv extension) {
  for (char b : extension) {
    if (is_sep_byte(b)) {
      rtk::panic(fmt::format("extension cannot contain path separators: {}",
                             debug_os_str(extension)));
    }
  }
}

}  // namespace

std::string Path::to_string_lossy() const { return from_utf8_lossy(s_); }

std::optional<std::string> Path::to_str() const {
  if (!is_valid_utf8(s_)) return std::nullopt;
  return s_;
}

Path Path::join(const Path& path) const {
  Path buf = *this;
  buf.push(path);
  return buf;
}

void Path::push(const Path& path) {
  // in general, a separator is needed if the rightmost byte is not a separator
  bool need_sep = !s_.empty() && !is_sep_byte(s_.back());

  // The `C:` special case, the verbatim branch and the "root but no prefix"
  // branch of std's _push are Windows-only; on Unix a prefix is always None,
  // so push() reduces to the following.

  // absolute `path` replaces `self`
  if (path.is_absolute()) {
    s_.clear();

    // `path` is a pure relative path
  } else if (need_sep) {
    s_.push_back(MAIN_SEPARATOR);
  }

  s_ += path.s_;
}

bool Path::pop() {
  // match self.parent().map(|p| p.as_u8_slice().len())
  auto p = parent();
  if (!p) return false;
  s_.resize(p->s_.size());
  return true;
}

std::optional<Path> Path::parent() const {
  Components comps{s_};
  auto comp = comps.next_back();
  if (comp && comp->is_dir_suffix()) return Path(std::string(comps.as_path()));
  return std::nullopt;
}

std::vector<Path> Path::ancestors() const {
  // Ancestors { next: Some(&self) }, where each step is Path::parent
  std::vector<Path> out;
  std::optional<Path> next = *this;
  while (next) {
    out.push_back(*next);
    next = next->parent();
  }
  return out;
}

std::optional<std::string> Path::file_name() const {
  Components comps{s_};
  auto p = comps.next_back();
  if (p && p->is_normal()) return std::string(p->raw);
  return std::nullopt;
}

std::optional<std::string> Path::file_stem() const {
  auto name = file_name();
  if (!name) return std::nullopt;
  auto [before, after] = rsplit_file_at_dot(*name);
  if (before) return std::string(*before);
  if (after) return std::string(*after);
  return std::nullopt;
}

std::optional<std::string> Path::extension() const {
  auto name = file_name();
  if (!name) return std::nullopt;
  auto [before, after] = rsplit_file_at_dot(*name);
  if (before && after) return std::string(*after);
  return std::nullopt;
}

Path Path::with_extension(sv extension) const {
  size_t self_len = s_.size();

  sv slice_to_copy;
  auto previous_extension = this->extension();
  if (!previous_extension) {
    // the whole path gets copied; the extension and its dot are appended
    slice_to_copy = s_;
  } else {
    slice_to_copy = sv(s_).substr(0, self_len - previous_extension->size());
  }

  Path new_path{std::string(slice_to_copy)};
  new_path.set_extension(extension);
  return new_path;
}

void Path::set_extension(sv extension) {
  validate_extension(extension);

  Components comps{s_};
  auto file = comps.next_back();
  if (!file || !file->is_normal()) return;  // file_stem() is None

  auto [before, after] = rsplit_file_at_dot(file->raw);
  std::optional<sv> stem = before ? before : after;
  if (!stem) return;

  // truncate until right after the file stem
  size_t end_file_stem = file->offset + stem->size();
  s_.resize(end_file_stem);

  // add the new extension, if any
  if (!extension.empty()) {
    s_.push_back('.');
    s_.append(extension);
  }
}

Path Path::with_file_name(sv name) const {
  // _with_file_name: buf = self.to_path_buf(); buf.set_file_name(file_name)
  Path buf = *this;
  // _set_file_name: pop when there is a file name, then push
  if (buf.file_name().has_value()) {
    bool popped = buf.pop();
    (void)popped;
  }
  buf.push(Path{std::string(name)});
  return buf;
}

bool Path::starts_with(const Path& base) const {
  return iter_after(Components{s_}, Components{base.s_}).has_value();
}

bool Path::ends_with(const Path& child) const {
  return iter_after(RevComponents{Components{s_}}, RevComponents{Components{child.s_}}).has_value();
}

std::optional<Path> Path::strip_prefix(const Path& base) const {
  auto rest = iter_after(Components{s_}, Components{base.s_});
  if (!rest) return std::nullopt;
  return Path(std::string(rest->as_path()));
}

std::vector<std::string> Path::components() const {
  std::vector<std::string> out;
  Components comps{s_};
  while (auto c = comps.next()) {
    switch (c->kind) {
      case Component::Kind::Prefix: break;  // does not occur on Unix
      case Component::Kind::RootDir: out.emplace_back("/"); break;
      case Component::Kind::CurDir: out.emplace_back("."); break;
      case Component::Kind::ParentDir: out.emplace_back(".."); break;
      case Component::Kind::Normal: out.emplace_back(c->raw); break;
    }
  }
  return out;
}

bool Path::operator==(const Path& o) const {
  // Components' PartialEq: Iterator::eq over both directions is equivalent to
  // comparing the component sequences, which is what this does.
  Components left{s_};
  Components right{o.s_};
  while (true) {
    auto x = left.next();
    auto y = right.next();
    if (!x || !y) return !x && !y;
    if (!components_equal(*x, *y)) return false;
  }
}

bool Path::operator<(const Path& o) const {
  // Components' Ord: Iterator::cmp over the component sequences.
  Components left{s_};
  Components right{o.s_};
  while (true) {
    auto x = left.next();
    auto y = right.next();
    if (!y) return false;              // right is a prefix of (or equal to) left
    if (!x) return true;               // left is a proper prefix
    int c = compare_components(*x, *y);
    if (c != 0) return c < 0;
  }
}

bool Path::exists() const { return fs::metadata(*this).is_ok(); }

bool Path::is_file() const {
  auto m = fs::metadata(*this);
  return m.is_ok() && m.value().is_file();
}

bool Path::is_dir() const {
  auto m = fs::metadata(*this);
  return m.is_ok() && m.value().is_dir();
}

bool Path::is_symlink() const {
  auto m = fs::symlink_metadata(*this);
  return m.is_ok() && m.value().is_symlink();
}


}  // namespace rtk
