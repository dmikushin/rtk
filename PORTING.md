# Porting rtk from Rust to C++

> **After the cutover.** The port lived under `cpp/` while the Rust tree was
> still the reference. The Rust tree is gone, `cpp/*` is the repository root,
> and the paths below that read `cpp/src/...` are the ones used while it was
> being written: today the same files are `src/...` and `test/...`. The rules
> are unchanged — they are how the tree got here.

rtk is being translated **file for file** from the Rust sources in `../src` to
C++20 in `cpp/src`. The Rust tree stays in place and is the reference: the C++
binary must produce byte-identical output, exit codes and side effects for the
same input. When both agree everywhere, the Rust tree is deleted.

This file is the contract every translation follows. Read it whole before
translating anything.

## The one rule

**Translate, do not rewrite.** Every Rust function becomes a C++ function with
the same name, the same parameters, the same control flow, the same string
literals (byte for byte, including every space, newline and Unicode character),
the same comments, in the same order. Do not simplify, merge, "improve", reorder
or re-derive anything. If the Rust code does something odd, the C++ code does the
same odd thing. If you cannot translate a construct faithfully, stop and say so;
never guess.

## Files

| Rust | C++ |
|---|---|
| `src/a/b/c.rs` | `cpp/src/a/b/c.hpp` (public items) + `cpp/src/a/b/c.cpp` (everything else) |
| `src/a/b/c.rs`, `#[cfg(test)] mod tests` | `cpp/test/a/b/c_test.cpp` (googletest) |
| `src/a/b/mod.rs` | `cpp/src/a/b/mod.hpp` only when it has items; module declarations vanish |
| `src/lib.rs` | `cpp/src/lib.cpp` + `cpp/src/cli.hpp` |
| `src/filters/*.toml` | unchanged, embedded at build time |

Namespaces mirror modules: `crate::core::utils::truncate` is
`rtk::core::utils::truncate`; `crate::cmds::git::git_cmd::run` is
`rtk::cmds::git::git_cmd::run`. Includes use the path from `cpp/src`:
`#include "core/utils.hpp"`.

Items that are `pub`/`pub(crate)` in Rust are declared in the `.hpp`. Private
items stay in the `.cpp` inside an anonymous namespace — except those a test
module reaches through `use super::*`: declare those in the `.hpp` inside a
nested `namespace detail` so the test can call them, with a comment
`// test-visible: private in Rust`.

Every `.cpp` under `cpp/src` is compiled (globbed); there is no list to edit.
Other files are being translated at the same time, so build only what yours
needs, in your own directory:

    cmake -S cpp -B /tmp/rtk-cpp-<your-file> -G Ninja \
      -DRTK_PREBUILT_DEPS=/tmp/rtk-cpp-deps \
      -DRTK_ONLY="src/compat/*.cpp;src/core/utils.cpp" \
      -DRTK_ONLY_TESTS="test/core/utils_test.cpp"
    cmake --build /tmp/rtk-cpp-<your-file> && /tmp/rtk-cpp-<your-file>/rtk_tests

`/tmp/rtk-cpp-deps` holds the third-party libraries already built; never build
them yourself (the machine has 8 cores shared by every worker). Do not modify
it. Use `-j2` for your own build.

## Types

| Rust | C++ |
|---|---|
| `String` / `&str` | `std::string` / `std::string_view` (UTF-8 bytes) |
| `&[String]`, `&[&str]` | `const std::vector<std::string>&`, `const std::vector<std::string_view>&` |
| `Vec<T>` | `std::vector<T>` |
| `Option<T>` | `std::optional<T>` |
| `HashMap<K,V>` / `HashSet<T>` | `std::unordered_map` / `std::unordered_set` — **but** if the Rust code iterates one and the iteration order reaches output, stop and report: Rust's order is randomised, so the Rust code must sort somewhere; find where |
| `BTreeMap` / `BTreeSet` | `std::map` / `std::set` |
| `VecDeque` | `std::deque` |
| `usize` / `u64` / `i64` / `u32` / `i32` / `u8` / `f64` | `size_t` / `uint64_t` / `int64_t` / `uint32_t` / `int32_t` / `uint8_t` / `double` |
| `char` | `char32_t` (a Unicode scalar), see `compat/str.hpp` |
| `Box<T>` | `std::unique_ptr<T>`; `Rc`/`Arc` → `std::shared_ptr` |
| `Path` / `PathBuf` | `rtk::Path` / `rtk::PathBuf` from `compat/path.hpp` |
| `OsString` / `OsStr` | `std::string` |
| `std::time::Duration` / `Instant` / `SystemTime` | `compat/time.hpp` |
| `serde_json::Value` | `nlohmann::ordered_json` (alias `rtk::json::Value`, `compat/json.hpp`) |
| `toml::Value` / `toml_edit` | toml++ (`compat/toml.hpp`) |
| enums without data | `enum class` with the same variant names |
| enums with data | `std::variant` of structs named after the variants, or a struct with a tag — keep the variant names |
| `#[derive(Debug, Clone, PartialEq)]` | default copy, `bool operator==(const T&) const = default;`; Debug output only if something prints it |
| `impl Display` | a `std::string to_string() const` member + `fmt::formatter` specialisation if it is used in `format!` |
| traits | abstract classes or templates; closures → lambdas, `impl Fn` params → `std::function` or a template |
| `const X: T` / `static X` | `inline constexpr` / `inline const` in the header |
| `LazyLock<T>` / `OnceLock<T>` | a function returning a reference to a function-local `static` |

## Errors and panics — `compat/result.hpp`

`anyhow::Result<T>` is `rtk::Result<T>`, `Result<()>` is `rtk::Result<rtk::Unit>`.
`?` is `RTK_TRY(expr)` (or `RTK_TRY_VOID(expr);`), `.context(..)` and
`.with_context(..)` keep their names, `bail!` is `RTK_BAIL(...)`, `anyhow!(..)` is
`rtk::Error::msg(fmt::format(..))`. `return Ok(x)` is `return x;`, `Ok(())` is
`rtk::Ok()`, `Err(e)` is `rtk::Err(e)`. Do not use C++ exceptions for errors.

A Rust panic (`panic!`, `unwrap()`/`expect()` on None/Err, `unreachable!`, index
out of bounds that Rust would panic on) is `rtk::panic(msg)`, which throws
`rtk::Panic`; `catch_unwind` is `try { } catch (const rtk::Panic&) { }`. Slice
indexing that would panic in Rust must panic in C++ too — use the checked
helpers, never let it become undefined behaviour.

## Strings — `compat/str.hpp`

Never use the C library's notion of whitespace, case or lines. Rust semantics
are in `rtk::str`: `lines`, `trim*`, `split*`, `split_whitespace`, `strip_prefix`,
`find`, `chars`, `char_count`, `to_lowercase`, `parse<T>`, `from_utf8_lossy`,
`debug` (for `{:?}`), char classification. Byte offsets stay byte offsets.
`s[a..b]` on a `&str` panics in Rust when a or b is not a char boundary — use
`rtk::str::slice(s, a, b)` which does the same.

## Formatting — {fmt}

`format!`/`println!`/`eprintln!`/`write!` become `fmt::format`/`rtk::io::println`/
`rtk::io::eprintln`/`fmt::format_to` with the **same format string**. {fmt}
accepts Rust's specs (`{}`, `{:>8}`, `{:<20}`, `{:.1}`, `{:08.3}`, `{:x}`,
`{0}`). Named arguments `{name}` become positional `{}` in the same order, or
`fmt::arg("name", v)`. **Floats differ:** in Rust `{:.1}` on an `f64` is fixed-point ("40.0"); in
{fmt} `{:.1}` is general format ("4e+01"). Every precision on a float gets an
explicit `f`: `{:.1}` → `{:.1f}`, `{:>6.1}` → `{:>6.1f}`, `{:.0}` → `{:.0f}`.
Plain `{}` on a float matches Rust for ordinary values (`1.5`, `1` for 1.0),
but not for very large or small ones (Rust's Display never uses exponent
notation) — use `rtk::str::display_f64(x)` where such values can occur.
`{:?}` has no {fmt} equivalent: format with
`rtk::str::debug(s)` for strings, and write the Debug form explicitly for other
types exactly as Rust's derive would print it. Padding counts chars in Rust and
display width in {fmt}; for non-ASCII padded text use `rtk::str::pad_*`.
`print!`/`println!` go through `compat/io.hpp` (buffered stdout that is flushed
at exit and before spawning children, as Rust's line-buffered stdout behaves).

## Regex — `compat/regex.hpp`

PCRE2 behind the regex crate's API and semantics. Keep every pattern string
byte-identical (use raw string literals `R"(...)"`; pick a delimiter
`R"re(...)re"` when the pattern contains `)"`). `LazyLock<Regex>` statics become
function-local statics.

## Processes, files, environment, paths, time

`compat/process.hpp` (`Command`, `Stdio`, `Output`, `ExitStatus`, `Child`),
`compat/fs.hpp` (`std::fs`), `compat/path.hpp` (`Path`/`PathBuf`),
`compat/io.hpp` (stdout/stderr/stdin, `IsTerminal`), `compat/time.hpp`
(`Duration`, `Instant`, `SystemTime`, chrono). Environment variables are read
only through `core/user_env` and paths only through `core/user_dirs`, exactly as
in Rust.

## `cfg(test)` and tests

`#[cfg(test)]` code in non-test modules becomes `#ifdef RTK_TEST`. Test modules
become googletest files: one `TEST(<module>, <rust_test_name>)` per `#[test]`,
same name, same inputs, same assertions. `assert_eq!(a, b)` → `EXPECT_EQ(a, b)`
(or `ASSERT_EQ` when later lines depend on it), `assert!(c, msg)` →
`EXPECT_TRUE(c) << msg`. `#[ignore]` → `TEST(.., DISABLED_name)`.
`include_str!("../../tests/fixtures/x")` → `rtk::test::fixture("tests/fixtures/x")`
(path relative to the repository root). A test that cannot be translated is
written as `GTEST_SKIP() << "reason"` and reported, never deleted.

## Platform

Linux and macOS. `#[cfg(windows)]` code is dropped; `#[cfg(unix)]` code is kept
unconditionally; `#[cfg(target_os = "macos")]` becomes `#ifdef __APPLE__`.

## Definition of done for a file

1. Every function, type, constant, string literal and comment of the Rust file
   is present in C++, in the same order.
2. `cmake --build` compiles it with no warnings.
3. Its ported tests pass (`rtk_tests --gtest_filter='<module>.*'`), or the ones
   that need modules not yet translated are listed in the report.
4. The report lists anything not translated 1:1 and why.

## Headers

Headers are written first, for every module, so every translation can include
the headers of the modules it uses before their `.cpp` exists. A header holds:

- every `pub`/`pub(crate)` item of the Rust file, with its doc comment;
- structs and enums in full (all fields, private ones too — C++ needs the
  layout), with Rust's `impl Default` values as default member initialisers;
- methods of `impl` blocks as member declarations; trait impls such as
  `Display`/`Default`/`PartialEq`/`From` as the corresponding members;
- `pub const` / `pub static` as `inline constexpr` / `inline const` with
  their values; a `pub static X: LazyLock<T>` as a function `const T& X()`;
- generic functions as templates **defined** in the header (their bodies are
  translated here, since a template has no `.cpp`);
- the private items the file's own test module uses, in `namespace detail`
  (see Files).

Mapping for signatures: `&str` → `std::string_view`; `String` →
`std::string`; `&[String]` → `const std::vector<std::string>&`; `&[&str]` →
`const std::vector<std::string_view>&`; `&Path` → `const rtk::Path&`; `&T` →
`const T&`; `&mut T` → `T&`; `Option<&T>` → `const T*` (nullptr for None);
`Option<&str>` → `std::optional<std::string_view>`; return `&str` borrowed from
an argument or `'static` → `std::string_view`; `impl Fn(A) -> R` / generic
`F: Fn..` parameters → `const std::function<R(A)>&`; `Box<dyn Trait>` →
`std::unique_ptr<Trait>`; `u8` verbosity → `uint8_t`; `i32` exit codes →
`int32_t`. Keep parameter names.

`pub use a::b::X;` becomes `using a::b::X;` in the re-exporting namespace.
`crate::git_cmd` (a re-export at the crate root in lib.rs) is the real path:
`rtk::cmds::git::git_cmd`. The `rtk-text` crate (`../text`) is `rtk::text`
in `cpp/src/text/lib.hpp`.

A header includes exactly the headers it needs, by their path from `cpp/src`,
whether or not they exist yet. `#pragma once`, no `using namespace` at
namespace scope.

## Implementation phase

The headers exist for every module except the command filters. You translate
one Rust file's production code into its `.cpp` and its test module into
`cpp/test/<path>_test.cpp`. The header was written by someone else: you now own
it. Fix a declaration that is wrong or missing, but keep every signature other
modules already use unless it is wrong, and list every header change in your
report.

Modules you depend on may not have their `.cpp` yet, so your tests may not
link. Then check that your files compile, and run what does link:

    cmake -S cpp -B /tmp/rtk-cpp-<you> -G Ninja -DRTK_PREBUILT_DEPS=/tmp/rtk-cpp-deps \
      -DRTK_ONLY="src/compat/*.cpp;src/text/*.cpp;src/core/<yours>.cpp" \
      -DRTK_ONLY_TESTS="test/core/<yours>_test.cpp"
    ninja -C /tmp/rtk-cpp-<you> -j2 rtk_lib_test                                        # your .cpp compiles
    ninja -C /tmp/rtk-cpp-<you> -j2 CMakeFiles/rtk_tests.dir/test/core/<yours>_test.cpp.o   # your test compiles
    ninja -C /tmp/rtk-cpp-<you> -j2 && /tmp/rtk-cpp-<you>/rtk_tests                      # links once deps exist

Add the `.cpp` files of the modules you call to `RTK_ONLY` when they exist
(`ls cpp/src/...`). Write large files in several steps (a first Write, then
appends), never one enormous tool call. You have a limited number of turns:
read the Rust file once, completely, then translate in order.

`std::env::args()` / `args_os()` is `rtk::env::args()` (`compat/args.hpp`),
recorded by `main()` with `rtk::env::set_args(argc, argv)` first thing.

## The CLI layer (lib.rs → cpp/src/cli.{hpp,cpp} + main.cpp)

clap is replaced by hand-written parsing, because rtk's CLI is not one command:
`Commands` has ~80 variants, 52 of which are pure passthrough
(`trailing_var_arg`, `allow_hyphen_values`: the tool's argv is the remainder
verbatim) and 29 carry their own options plus `gain`'s twenty.

- **Passthrough subcommands** parse nothing: match the name, hand the rest of
  argv to the filter.
- **Subcommands with options** are parsed by one small scanner in `cli.cpp`
  that reproduces `getopt_long` in non-permuting mode (`+`, and `:` with
  `opterr = 0`): it stops at the first non-option, accepts `--opt=val`,
  `--opt val`, `-s val`, `-sval`, bundled short flags, and `--`. `+` matters:
  without it GNU getopt permutes argv and steals flags that belong to the
  wrapped tool.
  Why not `getopt_long` itself: its state (`optind`, `optarg`) is global and
  resets differently per platform, and the test harness parses thousands of
  command lines in one process — the scanner is the same semantics in one
  reentrant place instead of a wrapper that has to save and restore globals.
- **By hand**, because getopt cannot express them: subcommand and nested
  subcommand dispatch (`git status`, `docker compose …`, `kubectl get …`),
  global flags (`-v`/`--verbose` recognized only before the subcommand;
  `--skip-env` is `global = true`), clap's constraints (`requires`,
  `conflicts_with`, default values, `value_parser` membership), and the
  behaviour on a parse error: for a meta command print the error and exit 2,
  for anything else take the fallback path and run the command as it is.
- Help text need not be byte-identical, as PORTING.md already says for clap.
