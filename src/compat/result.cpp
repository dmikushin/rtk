#include "compat/result.hpp"

#include <cstdio>
#include <cstring>

namespace rtk {

IoErrorKind io_error_kind_from_errno(int err) {
  // std::sys::pal::unix::decode_error_kind, the variants rtk distinguishes.
  switch (err) {
    case ENOENT: return IoErrorKind::NotFound;
    case EPERM:
    case EACCES: return IoErrorKind::PermissionDenied;
    case EEXIST: return IoErrorKind::AlreadyExists;
    case EAGAIN: return IoErrorKind::WouldBlock;
    case EINVAL: return IoErrorKind::InvalidInput;
    case ETIMEDOUT: return IoErrorKind::TimedOut;
    case EINTR: return IoErrorKind::Interrupted;
    case EPIPE: return IoErrorKind::BrokenPipe;
    case EISDIR: return IoErrorKind::IsADirectory;
    case ENOTDIR: return IoErrorKind::NotADirectory;
    case ENOTEMPTY: return IoErrorKind::DirectoryNotEmpty;
    case EROFS: return IoErrorKind::ReadOnlyFilesystem;
    default: return IoErrorKind::Other;
  }
}

IoError IoError::from_errno(int err) {
  // Display of io::Error::from_raw_os_error: "<strerror> (os error N)".
  char buf[256];
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
  const char* s = strerror_r(err, buf, sizeof buf);
#else
  const char* s = strerror_r(err, buf, sizeof buf) == 0 ? buf : "Unknown error";
#endif
  return IoError{err, io_error_kind_from_errno(err), fmt::format("{} (os error {})", s, err)};
}

IoError IoError::new_(IoErrorKind kind, std::string message) {
  return IoError{0, kind, std::move(message)};
}

Error Error::msg(std::string message) {
  Error e;
  e.chain_.push_back(ErrorCause{std::move(message), std::nullopt, std::nullopt});
  return e;
}

Error Error::from_io(IoError io) {
  Error e;
  std::string m = io.message;
  e.chain_.push_back(ErrorCause{std::move(m), std::move(io), std::nullopt});
  return e;
}

Error Error::from_sqlite(SqliteError s, std::string display) {
  Error e;
  e.chain_.push_back(ErrorCause{std::move(display), std::nullopt, std::move(s)});
  return e;
}

Error Error::context(std::string c) && {
  chain_.insert(chain_.begin(), ErrorCause{std::move(c), std::nullopt, std::nullopt});
  return std::move(*this);
}

Error Error::context(std::string c) const& {
  Error copy = *this;
  return std::move(copy).context(std::move(c));
}

std::string Error::to_string() const { return chain_.empty() ? std::string() : chain_.front().message; }

std::string Error::to_string_alternate() const {
  std::string out;
  for (size_t i = 0; i < chain_.size(); ++i) {
    if (i) out += ": ";
    out += chain_[i].message;
  }
  return out;
}

std::string Error::to_string_debug() const {
  if (chain_.empty()) return {};
  std::string out = chain_.front().message;
  if (chain_.size() == 1) return out;
  out += "\n\nCaused by:";
  if (chain_.size() == 2) {
    out += "\n    " + chain_[1].message;
    return out;
  }
  for (size_t i = 1; i < chain_.size(); ++i) {
    out += fmt::format("\n    {}: {}", i - 1, chain_[i].message);
  }
  return out;
}

const IoError* Error::io() const {
  for (const auto& c : chain_)
    if (c.io) return &*c.io;
  return nullptr;
}

const SqliteError* Error::sqlite() const {
  for (const auto& c : chain_)
    if (c.sqlite) return &*c.sqlite;
  return nullptr;
}

void panic(const std::string& msg) { throw Panic{msg}; }

}  // namespace rtk
