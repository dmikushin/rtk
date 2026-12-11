// RTK's rewrite rules: the commands `rtk rewrite` knows, what each becomes, and
// how much of its output the matching filter saves.
//
// `RULES` is data — the registry matches it with a RegexSet and looks entries up
// per command — so every string here is byte-identical to the Rust original.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

namespace rtk::discover::rules {

/// RTK support status for a command.
enum class RtkStatus {
  /// Dedicated handler with filtering (e.g., git status → git_cmd.rs:run_status())
  Existing,
  /// Works via external_subcommand passthrough, no filtering (e.g., cargo fmt → Other)
  Passthrough,
};

/// `PipelineSafety::None` / `ProducerOnly` / `FinalOnly` / `Both`, plus the
/// `impl PipelineSafety` methods. The Rust enum carries no data, but its methods
/// are what call sites use (`rule.pipeline_safety.producer_safe()`), and a C++
/// `enum class` has no members — so the variants are static constants.
struct PipelineSafety {
  enum class Tag : uint8_t { None, ProducerOnly, FinalOnly, Both };

  Tag tag = Tag::None;

  constexpr PipelineSafety() = default;
  constexpr PipelineSafety(Tag t) : tag(t) {}  // NOLINT: enum-like use

  static const PipelineSafety None;
  static const PipelineSafety ProducerOnly;
  static const PipelineSafety FinalOnly;  // #[allow(dead_code)] in Rust
  static const PipelineSafety Both;

  constexpr bool producer_safe() const {
    return tag == Tag::ProducerOnly || tag == Tag::Both;
  }

  constexpr bool final_safe() const { return tag == Tag::FinalOnly || tag == Tag::Both; }

  bool operator==(const PipelineSafety&) const = default;
};

inline constexpr PipelineSafety PipelineSafety::None{PipelineSafety::Tag::None};
inline constexpr PipelineSafety PipelineSafety::ProducerOnly{PipelineSafety::Tag::ProducerOnly};
inline constexpr PipelineSafety PipelineSafety::FinalOnly{PipelineSafety::Tag::FinalOnly};
inline constexpr PipelineSafety PipelineSafety::Both{PipelineSafety::Tag::Both};

struct RtkRule {
  std::string_view pattern = "";
  std::string_view rtk_cmd = "";
  /// Pipeline stage positions this command may be rewritten in (#3171).
  PipelineSafety pipeline_safety = PipelineSafety::None;
  std::span<const std::string_view> rewrite_prefixes{};
  std::string_view category = "";
  double savings_pct = 60.0;
  std::span<const std::pair<std::string_view, double>> subcmd_savings{};
  std::span<const std::pair<std::string_view, RtkStatus>> subcmd_status{};

  // `Default::default()` isn't a const fn on stable, so `RULES` (a const array) can't call
  // it via `..Default::default()` — hence this associated const as the const-context
  // workaround. (The default member initialisers above are `impl Default for RtkRule`;
  // this const carries the same values.)
  static const RtkRule DEFAULT;
};

inline constexpr RtkRule RtkRule::DEFAULT{
    "",
    "",
    PipelineSafety::None,
    std::span<const std::string_view>(),
    "",
    60.0,
    std::span<const std::pair<std::string_view, double>>(),
    std::span<const std::pair<std::string_view, RtkStatus>>(),
};

// Backing storage for the slices each rule carries.
inline constexpr std::array<std::string_view, 2> PREFIXES_0 = {"git", "yadm"};
inline constexpr std::array<std::pair<std::string_view, double>, 5> SUBSCMD_SAVINGS_0 = {{{"diff", 80.0}, {"show", 80.0}, {"add", 59.0}, {"commit", 59.0}, {"ls-tree", 37.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_1 = {"gh"};
inline constexpr std::array<std::pair<std::string_view, double>, 3> SUBSCMD_SAVINGS_1 = {{{"pr", 87.0}, {"run", 82.0}, {"issue", 80.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_2 = {"glab"};
inline constexpr std::array<std::pair<std::string_view, double>, 3> SUBSCMD_SAVINGS_2 = {{{"mr", 87.0}, {"ci", 82.0}, {"issue", 80.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_3 = {"cargo"};
inline constexpr std::array<std::pair<std::string_view, double>, 2> SUBSCMD_SAVINGS_3 = {{{"test", 90.0}, {"check", 80.0}}};
inline constexpr std::array<std::pair<std::string_view, RtkStatus>, 1> SUBCMD_STATUS_3 = {{{"fmt", RtkStatus::Passthrough}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_4 = {"pnpm"};
inline constexpr std::array<std::string_view, 1> PREFIXES_5 = {"npm"};
inline constexpr std::array<std::string_view, 1> PREFIXES_6 = {"npx"};
inline constexpr std::array<std::string_view, 3> PREFIXES_7 = {"cat", "head", "tail"};
inline constexpr std::array<std::string_view, 1> PREFIXES_8 = {"grep"};
inline constexpr std::array<std::string_view, 1> PREFIXES_9 = {"rg"};
inline constexpr std::array<std::string_view, 1> PREFIXES_10 = {"ast-grep"};
inline constexpr std::array<std::string_view, 1> PREFIXES_11 = {"ls"};
inline constexpr std::array<std::string_view, 1> PREFIXES_12 = {"find"};
inline constexpr std::array<std::string_view, 15> PREFIXES_13 = {"npm exec tsc", "npm rum tsc", "npm run tsc", "npm run-script tsc", "npm tsc", "npm urn tsc", "npm x tsc", "npx tsc", "pnpm dlx tsc", "pnpm exec tsc", "pnpm run tsc", "pnpm run-script tsc", "pnpm tsc", "pnpx tsc", "tsc"};
inline constexpr std::array<std::string_view, 41> PREFIXES_14 = {"biome", "eslint", "lint", "npm biome", "npm eslint", "npm exec biome", "npm exec eslint", "npm lint", "npm rum biome", "npm rum eslint", "npm rum lint", "npm run biome", "npm run eslint", "npm run lint", "npm run-script biome", "npm run-script eslint", "npm run-script lint", "npm urn biome", "npm urn eslint", "npm urn lint", "npm x biome", "npm x eslint", "npx biome", "npx eslint", "npx lint", "pnpm biome", "pnpm dlx biome", "pnpm dlx eslint", "pnpm eslint", "pnpm exec biome", "pnpm exec eslint", "pnpm lint", "pnpm run biome", "pnpm run eslint", "pnpm run lint", "pnpm run-script biome", "pnpm run-script eslint", "pnpm run-script lint", "pnpx biome", "pnpx eslint", "pnpx lint"};
inline constexpr std::array<std::string_view, 15> PREFIXES_15 = {"npm exec prettier", "npm prettier", "npm rum prettier", "npm run prettier", "npm run-script prettier", "npm urn prettier", "npm x prettier", "npx prettier", "pnpm dlx prettier", "pnpm exec prettier", "pnpm prettier", "pnpm run prettier", "pnpm run-script prettier", "pnpx prettier", "prettier"};
inline constexpr std::array<std::string_view, 1> PREFIXES_16 = {"ng"};
inline constexpr std::array<std::string_view, 15> PREFIXES_17 = {"next build", "npm exec next build", "npm next build", "npm rum next build", "npm run next build", "npm run-script next build", "npm urn next build", "npm x next build", "npx next build", "pnpm dlx next build", "pnpm exec next build", "pnpm next build", "pnpm run next build", "pnpm run-script next build", "pnpx next build"};
inline constexpr std::array<std::string_view, 30> PREFIXES_18 = {"jest run", "jest", "npm exec jest run", "npm exec jest", "npm jest run", "npm jest", "npm rum jest run", "npm rum jest", "npm run jest run", "npm run jest", "npm run-script jest run", "npm run-script jest", "npm urn jest run", "npm urn jest", "npm x jest run", "npm x jest", "npx jest run", "npx jest", "pnpm dlx jest run", "pnpm dlx jest", "pnpm exec jest run", "pnpm exec jest", "pnpm jest run", "pnpm jest", "pnpm run jest run", "pnpm run jest", "pnpm run-script jest run", "pnpm run-script jest", "pnpx jest run", "pnpx jest"};
inline constexpr std::array<std::string_view, 30> PREFIXES_19 = {"npm exec vitest run", "npm exec vitest", "npm rum vitest run", "npm rum vitest", "npm run vitest run", "npm run vitest", "npm run-script vitest run", "npm run-script vitest", "npm urn vitest run", "npm urn vitest", "npm vitest run", "npm vitest", "npm x vitest run", "npm x vitest", "npx vitest run", "npx vitest", "pnpm dlx vitest run", "pnpm dlx vitest", "pnpm exec vitest run", "pnpm exec vitest", "pnpm run vitest run", "pnpm run vitest", "pnpm run-script vitest run", "pnpm run-script vitest", "pnpm vitest run", "pnpm vitest", "pnpx vitest run", "pnpx vitest", "vitest run", "vitest"};
inline constexpr std::array<std::string_view, 1> PREFIXES_20 = {"ctest"};
inline constexpr std::array<std::string_view, 15> PREFIXES_21 = {"npm exec playwright", "npm playwright", "npm rum playwright", "npm run playwright", "npm run-script playwright", "npm urn playwright", "npm x playwright", "npx playwright", "playwright", "pnpm dlx playwright", "pnpm exec playwright", "pnpm playwright", "pnpm run playwright", "pnpm run-script playwright", "pnpx playwright"};
inline constexpr std::array<std::string_view, 15> PREFIXES_22 = {"npm exec prisma", "npm prisma", "npm rum prisma", "npm run prisma", "npm run-script prisma", "npm urn prisma", "npm x prisma", "npx prisma", "pnpm dlx prisma", "pnpm exec prisma", "pnpm prisma", "pnpm run prisma", "pnpm run-script prisma", "pnpx prisma", "prisma"};
inline constexpr std::array<std::string_view, 1> PREFIXES_23 = {"docker"};
inline constexpr std::array<std::string_view, 1> PREFIXES_24 = {"kubectl"};
inline constexpr std::array<std::string_view, 1> PREFIXES_25 = {"oc"};
inline constexpr std::array<std::string_view, 1> PREFIXES_26 = {"tree"};
inline constexpr std::array<std::string_view, 1> PREFIXES_27 = {"diff"};
inline constexpr std::array<std::string_view, 1> PREFIXES_28 = {"curl"};
inline constexpr std::array<std::string_view, 1> PREFIXES_29 = {"wget"};
inline constexpr std::array<std::string_view, 3> PREFIXES_30 = {"python3 -m mypy", "python -m mypy", "mypy"};
inline constexpr std::array<std::string_view, 1> PREFIXES_31 = {"ruff"};
inline constexpr std::array<std::pair<std::string_view, double>, 2> SUBSCMD_SAVINGS_31 = {{{"check", 80.0}, {"format", 75.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_32 = {"sqlfluff"};
inline constexpr std::array<std::string_view, 3> PREFIXES_33 = {"python3 -m pytest", "python -m pytest", "pytest"};
inline constexpr std::array<std::string_view, 3> PREFIXES_34 = {"pip3", "pip", "uv pip"};
inline constexpr std::array<std::pair<std::string_view, double>, 2> SUBSCMD_SAVINGS_34 = {{{"list", 75.0}, {"outdated", 80.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_35 = {"uv"};
inline constexpr std::array<std::string_view, 1> PREFIXES_36 = {"go"};
inline constexpr std::array<std::pair<std::string_view, double>, 3> SUBSCMD_SAVINGS_36 = {{{"test", 90.0}, {"build", 80.0}, {"vet", 75.0}}};
inline constexpr std::array<std::string_view, 2> PREFIXES_37 = {"golangci-lint run", "golangci run"};
inline constexpr std::array<std::string_view, 1> PREFIXES_38 = {"sbt"};
inline constexpr std::array<std::pair<std::string_view, double>, 3> SUBSCMD_SAVINGS_38 = {{{"test", 90.0}, {"testOnly", 90.0}, {"compile", 75.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_39 = {"bundle"};
inline constexpr std::array<std::string_view, 5> PREFIXES_40 = {"bundle exec rails", "bundle exec rake", "bin/rails", "rails", "rake"};
inline constexpr std::array<std::pair<std::string_view, double>, 1> SUBSCMD_SAVINGS_40 = {{{"test", 90.0}}};
inline constexpr std::array<std::string_view, 3> PREFIXES_41 = {"bundle exec rspec", "bin/rspec", "rspec"};
inline constexpr std::array<std::string_view, 2> PREFIXES_42 = {"bundle exec rubocop", "rubocop"};
inline constexpr std::array<std::string_view, 1> PREFIXES_43 = {"php"};
inline constexpr std::array<std::string_view, 1> PREFIXES_44 = {"php"};
inline constexpr std::array<std::string_view, 1> PREFIXES_45 = {"php run-tests.php"};
inline constexpr std::array<std::string_view, 2> PREFIXES_46 = {"bin/phpunit", "phpunit"};
inline constexpr std::array<std::string_view, 2> PREFIXES_47 = {"bin/phpstan", "phpstan"};
inline constexpr std::array<std::pair<std::string_view, double>, 2> SUBSCMD_SAVINGS_47 = {{{"analyse", 65.0}, {"analyze", 65.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_48 = {"pest"};
inline constexpr std::array<std::string_view, 1> PREFIXES_49 = {"paratest"};
inline constexpr std::array<std::string_view, 1> PREFIXES_50 = {"ecs"};
inline constexpr std::array<std::string_view, 1> PREFIXES_51 = {"pint"};
inline constexpr std::array<std::string_view, 1> PREFIXES_52 = {"aws"};
inline constexpr std::array<std::pair<std::string_view, double>, 14> SUBSCMD_SAVINGS_52 = {{{"sts", 80.0}, {"s3", 60.0}, {"ec2", 85.0}, {"ecs", 90.0}, {"rds", 80.0}, {"cloudformation", 90.0}, {"logs", 88.0}, {"lambda", 90.0}, {"iam", 85.0}, {"dynamodb", 70.0}, {"s3api", 75.0}, {"eks", 87.0}, {"sqs", 78.0}, {"secretsmanager", 75.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_53 = {"psql"};
inline constexpr std::array<std::string_view, 1> PREFIXES_54 = {"bun"};
inline constexpr std::array<std::pair<std::string_view, double>, 3> SUBSCMD_SAVINGS_54 = {{{"test", 90.0}, {"install", 70.0}, {"pm ls", 70.0}}};
inline constexpr std::array<std::pair<std::string_view, RtkStatus>, 3> SUBCMD_STATUS_54 = {{{"run", RtkStatus::Passthrough}, {"pm", RtkStatus::Passthrough}, {"build", RtkStatus::Passthrough}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_55 = {"bunx"};
inline constexpr std::array<std::string_view, 1> PREFIXES_56 = {"deno"};
inline constexpr std::array<std::pair<std::string_view, double>, 3> SUBSCMD_SAVINGS_56 = {{{"test", 90.0}, {"lint", 40.0}, {"check", 50.0}}};
inline constexpr std::array<std::pair<std::string_view, RtkStatus>, 4> SUBCMD_STATUS_56 = {{{"run", RtkStatus::Passthrough}, {"task", RtkStatus::Passthrough}, {"install", RtkStatus::Passthrough}, {"compile", RtkStatus::Passthrough}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_57 = {"ansible-playbook"};
inline constexpr std::array<std::string_view, 1> PREFIXES_58 = {"brew"};
inline constexpr std::array<std::string_view, 1> PREFIXES_59 = {"composer"};
inline constexpr std::array<std::string_view, 1> PREFIXES_60 = {"df"};
inline constexpr std::array<std::string_view, 1> PREFIXES_61 = {"dotnet"};
inline constexpr std::array<std::string_view, 1> PREFIXES_62 = {"du"};
inline constexpr std::array<std::string_view, 1> PREFIXES_63 = {"fail2ban-client"};
inline constexpr std::array<std::string_view, 1> PREFIXES_64 = {"gcloud"};
inline constexpr std::array<std::string_view, 4> PREFIXES_65 = {"./gradlew", "gradlew.bat", "gradlew", "gradle"};
inline constexpr std::array<std::pair<std::string_view, double>, 3> SUBSCMD_SAVINGS_65 = {{{"test", 90.0}, {"build", 80.0}, {"check", 80.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_66 = {"hadolint"};
inline constexpr std::array<std::string_view, 1> PREFIXES_67 = {"helm"};
inline constexpr std::array<std::string_view, 1> PREFIXES_68 = {"iptables"};
inline constexpr std::array<std::string_view, 1> PREFIXES_69 = {"make"};
inline constexpr std::array<std::string_view, 1> PREFIXES_70 = {"markdownlint"};
inline constexpr std::array<std::string_view, 1> PREFIXES_71 = {"mix"};
inline constexpr std::array<std::string_view, 4> PREFIXES_72 = {"./mvnw", "mvnw.cmd", "mvnw", "mvn"};
inline constexpr std::array<std::string_view, 2> PREFIXES_73 = {"mvnd.cmd", "mvnd"};
inline constexpr std::array<std::string_view, 1> PREFIXES_74 = {"ping"};
inline constexpr std::array<std::string_view, 1> PREFIXES_75 = {"pio"};
inline constexpr std::array<std::string_view, 1> PREFIXES_76 = {"poetry"};
inline constexpr std::array<std::string_view, 1> PREFIXES_77 = {"pre-commit"};
inline constexpr std::array<std::string_view, 1> PREFIXES_78 = {"ps"};
inline constexpr std::array<std::string_view, 1> PREFIXES_79 = {"pulumi"};
inline constexpr std::array<std::pair<std::string_view, double>, 5> SUBSCMD_SAVINGS_79 = {{{"up", 66.0}, {"destroy", 72.0}, {"refresh", 35.0}, {"preview", 25.0}, {"stack", 29.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_80 = {"quarto"};
inline constexpr std::array<std::string_view, 1> PREFIXES_81 = {"rsync"};
inline constexpr std::array<std::string_view, 1> PREFIXES_82 = {"shellcheck"};
inline constexpr std::array<std::string_view, 1> PREFIXES_83 = {"shopify"};
inline constexpr std::array<std::string_view, 1> PREFIXES_84 = {"sops"};
inline constexpr std::array<std::string_view, 1> PREFIXES_85 = {"swift"};
inline constexpr std::array<std::pair<std::string_view, double>, 1> SUBSCMD_SAVINGS_85 = {{{"test", 90.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_86 = {"systemctl"};
inline constexpr std::array<std::string_view, 1> PREFIXES_87 = {"terraform"};
inline constexpr std::array<std::string_view, 1> PREFIXES_88 = {"nix"};
inline constexpr std::array<std::pair<std::string_view, double>, 1> SUBSCMD_SAVINGS_88 = {{{"search", 90.0}}};
inline constexpr std::array<std::string_view, 1> PREFIXES_89 = {"tofu"};
inline constexpr std::array<std::string_view, 1> PREFIXES_90 = {"trunk"};
inline constexpr std::array<std::string_view, 1> PREFIXES_91 = {"uv"};
inline constexpr std::array<std::string_view, 1> PREFIXES_92 = {"yamllint"};
inline constexpr std::array<std::string_view, 1> PREFIXES_93 = {"wc"};
inline constexpr std::array<std::string_view, 1> PREFIXES_94 = {"gt"};
inline constexpr std::array<std::string_view, 1> PREFIXES_95 = {"liquibase"};

// `pub const RULES: &[RtkRule]` — 96 rules, in the Rust table's order.
inline constexpr std::array<RtkRule, 96> RULES = {
RtkRule{
  R"(^(?:git|yadm)\s+(?:-[Cc]\s+\S+\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\s|$|[;|&()<>]))",
  "rtk git",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_0),
  "Git",
  70.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_0),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^gh\s+(pr|issue|run|repo|api|release)(?:\s|$|[;|&()<>]))",
  "rtk gh",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_1),
  "GitHub",
  82.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_1),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^glab\s+(mr|issue|ci|pipeline|api|release)(?:\s|$|[;|&()<>]))",
  "rtk glab",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_2),
  "GitLab",
  82.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_2),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^cargo\s+(build|test|clippy|check|fmt|install)(?:\s|$|[;|&()<>]))",
  "rtk cargo",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_3),
  "Cargo",
  80.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_3),
  std::span<const std::pair<std::string_view, RtkStatus>>(SUBCMD_STATUS_3),
},
RtkRule{
  R"(^pnpm\s+(exec|i|install|list|ls|outdated|run|run-script))",
  "rtk pnpm",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_4),
  "PackageManager",
  80.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^npm\s+(exec|run|run-script|rum|urn|x)(\s|$))",
  "rtk npm",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_5),
  "PackageManager",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^npx\s+)",
  "rtk npx",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_6),
  "PackageManager",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(cat|head|tail)\s+)",
  "rtk read",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_7),
  "Files",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^grep\s+)",
  "rtk grep",
  PipelineSafety::Both,
  std::span<const std::string_view>(PREFIXES_8),
  "Files",
  75.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^rg\s+)",
  "rtk rg",
  PipelineSafety::Both,
  std::span<const std::string_view>(PREFIXES_9),
  "Files",
  75.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^ast-grep\s+)",
  "rtk ast-grep",
  // Unlike grep/rg, `rtk ast-grep`'s run() captures with stdin null on the
  // path it filters, so it must not be rewritten as a pipeline's final
  // stage — that would silently drop the pipe input. `run --stdin` and the
  // other subcommands do reach the child's stdin, but only when invoked
  // directly: this rule keeps the hook from producing that form at all.
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_10),
  "Files",
  85.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^ls(\s|$))",
  "rtk ls",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_11),
  "Files",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^find\s+)",
  "rtk find",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_12),
  "Files",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^((p?np(m|x)|p?npm\s+(exec|run|run-script)|npm\s+(rum|urn|x)|pnpm\s+dlx)\s+)?tsc(\s|$))",
  "rtk tsc",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_13),
  "Build",
  83.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^((p?np(m|x)|p?npm\s+(exec|run|run-script)|npm\s+(rum|urn|x)|pnpm\s+dlx)\s+)?(biome|eslint|lint)(\s|$))",
  "rtk lint",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_14),
  "Build",
  84.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^((p?np(m|x)|p?npm\s+(exec|run|run-script)|npm\s+(rum|urn|x)|pnpm\s+dlx)\s+)?prettier(?:\s|$|[;|&()<>]))",
  "rtk prettier",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_15),
  "Build",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^ng\s+build(?:\s|$|[;|&()<>]))",
  "rtk ng",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_16),
  "Build",
  // Angular 22.2.1 real default/lazy build fixtures; diagnostics remain intact.
  20.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^((p?np(m|x)|p?npm\s+(exec|run|run-script)|npm\s+(rum|urn|x)|pnpm\s+dlx)\s+)?next\s+build(?:\s|$|[;|&()<>]))",
  "rtk next",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_17),
  "Build",
  87.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^((p?np(m|x)|p?npm\s+(exec|run|run-script)|npm\s+(rum|urn|x)|pnpm\s+dlx)\s+)?jest(\s+run)?(\s|$))",
  "rtk jest",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_18),
  "Tests",
  99.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^((p?np(m|x)|p?npm\s+(exec|run|run-script)|npm\s+(rum|urn|x)|pnpm\s+dlx)\s+)?vitest(\s+run)?(\s|$))",
  "rtk vitest",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_19),
  "Tests",
  99.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^ctest(?:\s|$))",
  "rtk ctest",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_20),
  "Tests",
  80.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^((p?np(m|x)|p?npm\s+(exec|run|run-script)|npm\s+(rum|urn|x)|pnpm\s+dlx)\s+)?playwright(?:\s|$|[;|&()<>]))",
  "rtk playwright",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_21),
  "Tests",
  94.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^((p?np(m|x)|p?npm\s+(exec|run|run-script)|npm\s+(rum|urn|x)|pnpm\s+dlx)\s+)?prisma(?:\s|$|[;|&()<>]))",
  "rtk prisma",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_22),
  "Build",
  88.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^docker\s+(ps|images|logs|run|exec|build|compose\s+(ps|logs|build))(?:\s|$|[;|&()<>]))",
  "rtk docker",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_23),
  "Infra",
  85.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^kubectl\s+(get|logs|describe|apply)(?:\s|$|[;|&()<>]))",
  "rtk kubectl",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_24),
  "Infra",
  85.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^oc\s+(get|logs|describe|apply|status|adm)(?:\s|$|[;|&()<>]))",
  "rtk oc",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_25),
  "Infra",
  85.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^tree(\s|$))",
  "rtk tree",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_26),
  "Files",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^diff\s+)",
  "rtk diff",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_27),
  "Files",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^curl\s+)",
  "rtk curl",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_28),
  "Network",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^wget\s+)",
  "rtk wget",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_29),
  "Network",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(python3?\s+-m\s+)?mypy(\s|$))",
  "rtk mypy",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_30),
  "Build",
  80.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^ruff\s+(check|format)(?:\s|$|[;|&()<>]))",
  "rtk ruff",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_31),
  "Python",
  80.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_31),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^sqlfluff\s+lint(?:\s|$|[;|&()<>]))",
  "rtk sqlfluff",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_32),
  "Python",
  75.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(python[0-9.]*\s+-m\s+)?pytest(\s|$))",
  "rtk pytest",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_33),
  "Python",
  90.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(pip3?|uv\s+pip)\s+(list|outdated|install|show)(?:\s|$|[;|&()<>]))",
  "rtk pip",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_34),
  "Python",
  75.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_34),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^uv\s+run(?:\s|$))",
  "rtk uv",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_35),
  "Python",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^go\s+(test|build|vet)(?:\s|$|[;|&()<>]))",
  "rtk go",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_36),
  "Go",
  85.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_36),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:golangci-lint|golangci)\s+(run)(?:\s|$))",
  "rtk golangci-lint run",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_37),
  "Go",
  85.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
  // Scala/SBT
RtkRule{
  R"(^sbt\s+["']?(testOnly|testQuick|test|compile|run|clean|assembly|package)(?:[\s"']|$))",
  "rtk sbt",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_38),
  "Build",
  80.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_38),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^bundle\s+(install|update)\b)",
  "rtk bundle",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_39),
  "Ruby",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:bundle\s+exec\s+)?(?:bin/)?(?:rake|rails)\s+test(?:[\s:]|$|[;|&()<>]))",
  "rtk rake",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_40),
  "Ruby",
  85.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_40),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:bundle\s+exec\s+)?rspec(?:\s|$))",
  "rtk rspec",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_41),
  "Tests",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:bundle\s+exec\s+)?rubocop(?:\s|$))",
  "rtk rubocop",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_42),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
  // PHP tooling
RtkRule{
  R"(^php\s+artisan(?:\s|$))",
  "rtk php",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_43),
  "Build",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^php\s+-l(?:\s|$))",
  "rtk php",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_44),
  "Build",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^php\s+run-tests\.php(?:\s|$))",
  "rtk phpt",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_45),
  "Tests",
  99.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:php\s+)?(?:\./)?(?:(?:vendor/)?bin/)?phpunit(?:\s|$))",
  "rtk phpunit",
  PipelineSafety::ProducerOnly,
  // rewrite_segment_inner normalizes the php wrapper, `./`, vendor/bin and
  // composer bin-dir before matching, so only the residual forms remain:
  // a plain `bin/` (not a Composer dir, so it survives normalization) and
  // the bare tool name.
  std::span<const std::string_view>(PREFIXES_46),
  "Tests",
  75.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:php\s+)?(?:\./)?(?:(?:vendor/)?bin/)?phpstan\s+analy[sz]e\b)",
  "rtk phpstan",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_47),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_47),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:\./)?(?:vendor/bin/)?pest(?:\s|$))",
  "rtk pest",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_48),
  "Tests",
  80.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:\./)?(?:vendor/bin/)?paratest(?:\s|$))",
  "rtk paratest",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_49),
  "Tests",
  80.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:\./)?(?:vendor/bin/)?ecs(?:\s|$))",
  "rtk ecs",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_50),
  "Build",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:\./)?(?:vendor/bin/)?pint(?:\s|$))",
  "rtk pint",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_51),
  "Build",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^aws\s+)",
  "rtk aws",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_52),
  "Infra",
  80.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_52),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^psql(\s|$))",
  "rtk psql",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_53),
  "Infra",
  75.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
  // Bun/Deno
RtkRule{
  R"(^bun\s+(install|add|remove|test|build|run|pm\s+ls|pm|x)\b)",
  "rtk bun",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_54),
  "PackageManager",
  75.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_54),
  // Audited against what each subcommand actually does. "pm ls" is
  // filtered and every other "bun pm" is passthrough, which is why the
  // pattern captures the two-word form separately. "build" writes its
  // bundle to stdout unless an output flag is present, so its common form
  // runs unfiltered and it cannot claim the headline number.
  std::span<const std::pair<std::string_view, RtkStatus>>(SUBCMD_STATUS_54),
},
RtkRule{
  R"(^bunx\s+)",
  "rtk bunx",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_55),
  "PackageManager",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^deno\s+(test|lint|check|run|task|compile|install)\b)",
  "rtk deno",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_56),
  "Build",
  75.0,
  // Measured against real deno 2.9.6 output: the lint and check filters
  // remove ANSI, download and blank lines and keep every diagnostic, so
  // they save bytes rather than content.
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_56),
  // Audited alongside the bun rule above: test, lint and check are
  // filtered, the rest run unchanged.
  std::span<const std::pair<std::string_view, RtkStatus>>(SUBCMD_STATUS_56),
},
  // TOML-filtered commands
RtkRule{
  R"(^ansible-playbook\b)",
  "rtk ansible-playbook",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_57),
  "Infra",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^brew\s+(install|upgrade)\b)",
  "rtk brew",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_58),
  "PackageManager",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^composer\s+(install|update|require)\b)",
  "rtk composer",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_59),
  "PackageManager",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^df(\s|$))",
  "rtk df",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_60),
  "System",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^dotnet\s+(build|restore)\b)",
  "rtk dotnet",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_61),
  "Build",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^du\b)",
  "rtk du",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_62),
  "System",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^fail2ban-client\b)",
  "rtk fail2ban-client",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_63),
  "Infra",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^gcloud\b)",
  "rtk gcloud",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_64),
  "Infra",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:\./gradlew|gradlew\.bat|gradlew|gradle)(?:\s+(test|build|clean|assemble\w*|install\w*|check|lint\w*|dependencies))?(\s|$))",
  "rtk gradlew",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_65),
  "Build",
  75.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_65),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^hadolint\b)",
  "rtk hadolint",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_66),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^helm\b)",
  "rtk helm",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_67),
  "Infra",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^iptables\b)",
  "rtk iptables",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_68),
  "Infra",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^make\b)",
  "rtk make",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_69),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^markdownlint\b)",
  "rtk markdownlint",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_70),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^mix\s+(compile|format)(\s|$))",
  "rtk mix",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_71),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^(?:\./mvnw|mvnw\.cmd|mvnw|mvn)\b(?:\s+\S+)*?\s+(compile|test|integration-test|package|install|verify|deploy)\b)",
  "rtk mvn",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_72),
  "Build",
  82.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  // `mvnd` is a separate binary, not a `mvn` wrapper — it must keep its
  // own rtk_cmd so the daemon is what actually runs. mvnd ships
  // `mvnd.cmd` on Windows; listed explicitly (longer prefix first) on
  // both the pattern and rewrite_prefixes, mirroring the mvn rule's
  // `mvnw.cmd` handling — `^mvnd\b` alone matches the `.` boundary in
  // `mvnd.cmd` but can't then reach `\s+(compile|...)`, so it silently
  // fails to classify the command at all.
  R"(^(?:mvnd\.cmd|mvnd)\b(?:\s+\S+)*?\s+(compile|test|integration-test|package|install|verify|deploy)\b)",
  "rtk mvnd",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_73),
  "Build",
  82.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^ping\b)",
  "rtk ping",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_74),
  "Network",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^pio\s+run(?:\s|$|[;|&()<>]))",
  "rtk pio",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_75),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^poetry\s+(install|lock|update)\b)",
  "rtk poetry",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_76),
  "Python",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^pre-commit\b)",
  "rtk pre-commit",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_77),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^ps(\s|$))",
  "rtk ps",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_78),
  "System",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^pulumi\s+(preview|up|destroy|refresh|stack)(\s|$))",
  "rtk pulumi",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_79),
  "Infra",
  45.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_79),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^quarto\s+render(?:\s|$|[;|&()<>]))",
  "rtk quarto",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_80),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^rsync\b)",
  "rtk rsync",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_81),
  "Network",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^shellcheck\b)",
  "rtk shellcheck",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_82),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^shopify\s+theme\s+(push|pull)(?:\s|$|[;|&()<>]))",
  "rtk shopify",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_83),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^sops\b)",
  "rtk sops",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_84),
  "Infra",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^swift\s+(build|test)\b)",
  "rtk swift",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_85),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_85),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^systemctl\s+status\b)",
  "rtk systemctl",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_86),
  "System",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^terraform\s+plan(?:\s|$|[;|&()<>]))",
  "rtk terraform",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_87),
  "Infra",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^nix(?:\s+--?[^\s-]\S*)*\s+search(?:\s|$|[;|&()<>]))",
  "rtk nix",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_88),
  "Infra",
  70.0,
  std::span<const std::pair<std::string_view, double>>(SUBSCMD_SAVINGS_88),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^tofu\s+(fmt|init|plan|validate)(\s|$))",
  "rtk tofu",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_89),
  "Infra",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^trunk\s+build(?:\s|$|[;|&()<>]))",
  "rtk trunk",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_90),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^uv\s+(sync|pip\s+install)\b)",
  "rtk uv",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_91),
  "Python",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^yamllint\b)",
  "rtk yamllint",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_92),
  "Build",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^wc(\s|$))",
  "rtk wc",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_93),
  "Files",
  60.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^gt\s+)",
  "rtk gt",
  PipelineSafety::None,
  std::span<const std::string_view>(PREFIXES_94),
  "Git",
  70.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
RtkRule{
  R"(^liquibase(?:\s|$))",
  "rtk liquibase",
  PipelineSafety::ProducerOnly,
  std::span<const std::string_view>(PREFIXES_95),
  "Infra",
  65.0,
  std::span<const std::pair<std::string_view, double>>(),
  std::span<const std::pair<std::string_view, RtkStatus>>(),
},
};

inline constexpr std::array<std::string_view, 47> IGNORED_PREFIXES = {
    "cd ",
    "cd\t",
    "echo ",
    "printf ",
    "export ",
    "source ",
    "mkdir ",
    "rm ",
    "mv ",
    "cp ",
    "chmod ",
    "chown ",
    "touch ",
    "which ",
    "type ",
    "test ",
    "true",
    "false",
    "sleep ",
    "wait",
    "kill ",
    "set ",
    "unset ",
    "sort ",
    "uniq ",
    "tr ",
    "cut ",
    "awk ",
    "sed ",
    "python3 -c",
    "python -c",
    "node -e",
    "ruby -e",
    "rtk ",
    "pwd",
    "bash ",
    "sh ",
    // `then\n` and friends: the newline is part of the entry, as in Rust.
    "then\n",
    "then ",
    "else\n",
    "else ",
    "do\n",
    "do ",
    "for ",
    "while ",
    "if ",
    "case ",
};

inline constexpr std::array<std::string_view, 10> IGNORED_EXACT = {
    "cd", "echo", "true", "false", "wait", "pwd", "bash", "sh", "fi", "done",
};

}  // namespace rtk::discover::rules
