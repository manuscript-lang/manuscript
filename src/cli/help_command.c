/* Owns the help and version commands of help_command.h. */
#include "cli/help_command.h"

#include <stdio.h>

#include "base/cstr.h"
#include "cli/invocation.h"

typedef struct MsHelpPage {
  const char *name;
  const char *text;
} MsHelpPage;

static const MsHelpPage MS_HELP_PAGES[] = {
    {"top",
    "Usage: ms <command> [arguments] [options]\n"
    "       ms help [command]\n"
    "\n"
    "Manuscript checks, builds, and runs .ms source and ms.toml projects.\n"
    "\n"
    "Commands:\n"
    "  check          Check types, formatting, and lint rules; --only picks one, --test adds the tests\n"
    "  fmt            Format source files or a project\n"
    "  build          Build a native executable, or emit its intermediate code with --emit\n"
    "  run            Build and run an application\n"
    "  test           Execute test blocks, including imported modules\n"
    "  bench          Run and time bench blocks, including imported modules\n"
    "  clean          Remove the .ms-cache/ build cache for a workspace, project, or user cache\n"
    "  init           Create a new project with a manifest, entry, test, .gitignore, and .gitattributes\n"
    "  install        Download the packages under [dependencies] and pin them in ms.lock\n"
    "  add            Add a git dependency to ms.toml and install it\n"
    "  remove         Remove a dependency from ms.toml and ms.lock\n"
    "  search         Find a project or standard-library symbol: definition, type, uses\n"
    "  lsp            Serve the language server on stdin/stdout\n"
    "  help           Show help for a command\n"
    "  dev            Tools for working on Manuscript itself\n"
    "\n"
    "Options:\n"
    "  -h, --help  Show help\n"
    "  --version   Print the compiler version\n"
    "\n"
    "Native build levels:\n"
    "  --build-type <Debug|Release|MinSizeRel|ReleaseFast>\n"
    "  Default: Release\n"
    "\n"
    "Start with:\n"
    "  ms init hello\n"
    "  ms check\n"
    "  ms search <words>\n"
    "  ms run ms.toml -- first second\n"
    "\n"
    "Inside a project directory, commands that take a target default to ./ms.toml:\n"
    "  ms run -- first second\n"
    "\n"
    "Bare ms prints this help and exits successfully.\n"
    "Long options that take values also accept --flag=value.\n"
    "Run 'ms help <command>' or 'ms <command> --help' for usage and examples.\n"
    "Builds link with the linker bundled in ms on every platform; no C compiler or SDK is needed.\n"
    "MANUSCRIPT_CACHE_DIR overrides the build cache directory for all projects and standalone files.\n"},
    {"check",
    "Usage: ms check [target...] [--only types|lint|fmt|verify] [--json] [--deny-warnings] [--test]\n"
    "\n"
    "Check a program without running it. With no --only, run three steps on one target and report them together:\n"
    "types (parse, resolve imports, type-check), fmt (is the source formatted), and lint (hygiene and semantic rules).\n"
    "The target defaults to ms.toml. Lint is skipped when types fail; fmt always runs. Exit status is 1 when any step fails.\n"
    "With --json the document holds one entry per step with its status, exit code, and that step's own --json result.\n"
    "\n"
    "Options:\n"
    "  --only <step>    Run one step with its own options and output: types, lint, fmt (ms fmt --check), or verify (Lean 4 formal verification)\n"
    "  --json           Emit versioned JSON instead of terminal messages\n"
    "  --test           With no --only, also run the tests (one target; it builds a native executable)\n"
    "  --deny-warnings  Treat lint warnings as errors (CI)\n"
    "  -h, --help       Show this help without executing the command\n"
    "\n"
    "With no --only, one target is allowed and only --json, --deny-warnings and --test apply. The rest need --only.\n"
    "\n"
    "ms check --only types <file.ms|directory|ms.toml>... [--json [--with-text [--each]]] [--fix] [--std]\n"
    "  Parse, resolve imports, and type-check independent inputs without executing source.\n"
    "  A project directory selects ms.toml and checks all source modules, discovered tests, and its entry signature.\n"
    "  Standalone directories discover .ms files recursively, skipping hidden/vendor/node_modules directories, directory symlinks, and nested projects.\n"
    "  Each input retains its own import root; pass nested projects explicitly. Use -- before flag-like filenames.\n"
    "  --json       Emit versioned JSON diagnostics instead of terminal messages\n"
    "  --with-text  With --json, also carry the terminal output as text.stdout and text.stderr\n"
    "  --each       With --json --with-text, report every input as its own result, `{\"results\": [{\"target\", \"exit_code\", \"document\"}]}`, from one standard-library load\n"
    "  --std        Check every bundled standard-library body, not only those the program reaches\n"
    "  --fix        Apply machine-applicable fixes (the `fix` field of --json diagnostics) in place, then report what remains\n"
    "\n"
    "ms check --only lint <file.ms|directory|ms.toml>... [--json] [--fix] [--deny-warnings] [--syntax] [--std]\n"
    "  Check source hygiene and semantic lint rules in independent inputs and their imports.\n"
    "  --std        Also lint every bundled standard-library module (it is checked in full first)\n"
    "  A project lints all its source modules and test files, imported or not. Discovery skips hidden/vendor/node_modules directories,\n"
    "  directory symlinks, and nested projects.\n"
    "  Each rule is a warning or an error (`severity` in --json). Warnings are reported\n"
    "  without failing; exit status is 1 when any input fails checking or has an error finding, or any finding with --deny-warnings.\n"
    "  --syntax  Run only the rules that need a parse (nested matches) on each file, and on the code fences of a .md file;\n"
    "            code that does not type-check is still linted, code that does not parse is skipped\n"
    "\n"
    "ms check --only verify <file.ms|ms.toml> [--in <text>]\n"
    "  Check formal verification rules (`verify` blocks, `invariant()`, `transition(next)`, `require()`, `prove()`),\n"
    "  lower the program to Lean 4, and verify all generated proof obligations with `lake env lean` when Lean 4 is installed.\n"
    "  --in <text>  Verify only declarations whose source path contains text\n"
    "\n"
    "Examples:\n"
    "  ms check\n"
    "  ms check ms.toml --json\n"
    "  ms check --test --deny-warnings\n"
    "  ms check --only types src utilities.ms --json\n"
    "  ms check --only lint ms.toml --fix\n"
    "  ms check --only verify main.ms\n"},
    {"fmt",
    "Usage: ms fmt <file.ms|directory|ms.toml>... [--check [--json]] [--drop-labels]\n"
    "\n"
    "Format selected source files in place, preserving their file permissions.\n"
    "Directories are recursive; projects include all source modules and test files.\n"
    "Discovery skips hidden, vendor, and node_modules directories.\n"
    "\n"
    "Options:\n"
    "  --check  Leave files unchanged; report every unformatted file and exit 1\n"
    "  --json   Emit versioned file statuses and diagnostics; requires --check\n"
    "  --drop-labels  Also remove redundant argument labels such as key: key where the call binds the same parameter by position; needs source that checks\n"
    "  -h, --help  Show this help without executing the command\n"
    "\n"
    "Examples:\n"
    "  ms fmt main.ms\n"
    "  ms fmt ms.toml --check\n"
    "  ms fmt src test.ms\n"
    "  ms fmt src/*.ms --check\n"},
    {"build",
    "Usage: ms build <file.ms|ms.toml> [--json] [-o output] [--build-type level] [--cpu name] [--emit mir|ir|faults|lean [--opt] [--tests]]\n"
    "\n"
    "Build an application exporting main() Int as a native executable.\n"
    "Builds link with the linker bundled in ms on every platform; no C compiler or SDK is needed.\n"
    "\n"
    "Options:\n"
    "  -o, --output <path>  Executable path (default: ./program; ./program.exe on Windows)\n"
    "  --json              Emit one versioned build result and artifact inventory\n"
    "  --build-type <level>  Debug, Release, MinSizeRel, or ReleaseFast (case-insensitive)\n"
    "  --link <file>         Link an object or static library that defines `extern fn` symbols (repeatable)\n"
    "  --static              Linux: link a static musl executable instead of the system glibc\n"
    "  --cpu <name>          Optimized builds: compile for this CPU (native, haswell, ...); the program may not run on older CPUs\n"
    "  --emit <form>        Print the lowered program as text instead of building: mir (the intermediate code), ir (the LLVM IR of the back end), faults (the fault sites the optimizer cannot prove unreachable, then a count; `--in <text>` keeps the functions whose source path contains it), or lean (Lean 4 MIR semantics and formal verification obligations; `--in <text>` filters obligations)\n"
    "  --opt                With --emit, run the optimization passes first, so the output is what LLVM receives (a Debug build also inlines small leaves)\n"
    "  --tests              With --emit, emit the test executable (the program's test blocks) instead of main\n"
    "                       With --emit, -o writes the text to a file (default: stdout) and --json reports a failure as JSON\n"
    "  Default build type: Release\n"
    "  -h, --help  Show this help without executing the command\n"
    "\n"
    "Examples:\n"
    "  ms build ms.toml -o hello\n"
    "  ms build main.ms --build-type MinSizeRel\n"
    "  ms build main.ms --emit mir\n"
    "  ms build ms.toml --emit mir -o main.mir\n"
    "  ms build main.ms --emit ir --opt\n"
    "  ms build main.ms --emit lean -o Verify.lean\n"},
    {"run",
    "Usage: ms run <file.ms|ms.toml> [--json] [options] [-- program arguments]\n"
    "\n"
    "Build a temporary executable and run its exported main() Int.\n"
    "Arguments after -- are passed unchanged to the application; its exit status is returned.\n"
    "Builds link with the linker bundled in ms on every platform; no C compiler or SDK is needed.\n"
    "\n"
    "Options:\n"
    "  --json                Capture output and emit one versioned result; a runtime fault is reported as data\n"
    "  --build-type <level>  Debug, Release, MinSizeRel, or ReleaseFast (case-insensitive)\n"
    "  --link <file>         Link an object or static library that defines `extern fn` symbols (repeatable)\n"
    "  --static              Linux: link a static musl executable instead of the system glibc\n"
    "  --cpu <name>          Optimized builds: compile for this CPU (native, haswell, ...); the program may not run on older CPUs\n"
    "  Default build type: Debug (light LLVM optimization, builds faster); use --build-type Release for full optimization\n"
    "  -h, --help  Show this help without executing the command\n"
    "\n"
    "\n"
    "Examples:\n"
    "  ms run ms.toml -- first second\n"
    "  ms run main.ms -- first second\n"},
    {"test",
    "Usage: ms test <file.ms|ms.toml> [more.ms ...] [--json] [--filter text] [--timeout duration] [--build-type level] [-- program arguments]\n"
    "\n"
    "Build and execute test blocks in the module and its imported modules.\n"
    "More .ms files after the first build into the same executable and run in one invocation. Files run at once, each in its own promise; a file's tests run in order, and a fault ends its file.\n"
    "Tests run with the project directory (or the test file's directory) as the working directory, so relative fixture paths resolve there.\n"
    "Each test prints RUN before it starts and PASS or FAIL after; a test that exceeds the timeout fails by name.\n"
    "Arguments after -- are passed to the test executable; its exit status is returned.\n"
    "Builds link with the linker bundled in ms on every platform; no C compiler or SDK is needed.\n"
    "\n"
    "Options:\n"
    "  --json              Emit one versioned result; stdout is captured, stderr stays live\n"
    "  --filter <text>      Run only tests whose module::name contains text\n"
    "  --timeout <duration> Fail a test that runs longer (default 60s; 0 disables)\n"
    "  --test <full-name>   Select exact module::name (repeatable)\n"
    "  --match <regex>      Include names matching a regular expression\n"
    "  --exclude <regex>    Exclude names matching a regular expression\n"
    "  --list              List selected tests without running them\n"
    "  --fail-fast         Stop after the first failed test\n"
    "  --verbose           Print a RUN and PASS line for every test (default: failures and the summary)\n"
    "  --repeat <count>     Run the selected tests count times\n"
    "  --shuffle <seed>     Shuffle with a reproducible integer seed\n"
    "  --runs <count>       Cases per property test from @std/test/property.ms (default 100)\n"
    "  --seed <seed>        Start property tests at this integer seed to replay a failure\n"
    "  --fuzz <duration>    Run each property for this long, with fresh seeds, instead of a fixed case count; disables the default --timeout\n"
    "  --build-type <level>  Debug, Release, MinSizeRel, or ReleaseFast (case-insensitive)\n"
    "  --link <file>         Link an object or static library that defines `extern fn` symbols (repeatable)\n"
    "  --static              Linux: link a static musl executable instead of the system glibc\n"
    "  --cpu <name>          Optimized builds: compile for this CPU (native, haswell, ...); the program may not run on older CPUs\n"
    "  Default build type: Debug (light LLVM optimization, builds faster); use --build-type Release for full optimization\n"
    "  -h, --help  Show this help without executing the command\n"
    "\n"
    "Examples:\n"
    "  ms test test.ms\n"
    "  ms test ms.toml --fuzz 30s\n"
    "  ms test ms.toml --seed 1234 --filter \"sorting\"\n"
    "  ms test ms.toml --build-type Release\n"
    "  ms test ms.toml --filter \"nick collisions\" --timeout 10s\n"},
    {"bench",
    "Usage: ms bench <file.ms|ms.toml> [--json] [--filter text] [--time duration] [--samples count] [--iterations count] [--ops] [--profile] [--baseline file --fail-over percent] [--timeout duration] [--build-type level] [-- program arguments]\n"
    "\n"
    "Build and run bench blocks in the module and its imported modules. A project also loads bench.ms and *_bench.ms files.\n"
    "A bench body is one iteration: the @std/test/bench.ms driver repeats it until a sample takes --time (this calibration is the warmup),\n"
    "then times --samples samples and reports per-iteration min, median, mean, max, and standard deviation. One more counted run\n"
    "reports the runtime's work per operation: allocations and bytes allocated. These counts do not depend\n"
    "on machine load, so they can gate a build where times cannot.\n"
    "Each bench runs in its own process with the project directory (or the file's directory) as the working directory. A bench that\n"
    "fails (an error, a fault, or the timeout) fails by name. Standard output written by a bench is discarded.\n"
    "Arguments after -- are passed to the bench executable; its exit status is 1 when any bench failed.\n"
    "\n"
    "Options:\n"
    "  --json              Emit one versioned result with each bench's statistics under stats (nanoseconds per iteration)\n"
    "  --time <duration>    Target duration of one sample (default 100ms; at least 1ms)\n"
    "  --samples <count>    Timed samples per bench (default 10)\n"
    "  --iterations <count> Fixed iterations per sample; skips calibration\n"
    "  --ops                Build with a counter of the MIR operations the program executes and run each bench once; the same on\n"
    "                       every platform and backend, and it counts your code, not the runtime. Times of an --ops run are not meaningful\n"
    "  --profile            Build with deterministic per-function profiling (calls, MIR ops, allocations, bytes, clones per operation)\n"
    "                       and run each bench once; emits a sorted table or stats.profile with --json. Times of a --profile run are not meaningful\n"
    "  --baseline <file>    An earlier `--json` result; the run fails when a work count rose more than --fail-over (times are never compared)\n"
    "  --fail-over <percent> Rise over the baseline a work count may have (default 3)\n"
    "  --filter <text>      Run only benches whose module::name contains text\n"
    "  --timeout <duration> Fail a bench that runs longer (default 10m; 0 disables)\n"
    "  --bench <full-name>  Select exact module::name (repeatable); --test is the same option\n"
    "  --match <regex>      Include names matching a regular expression\n"
    "  --exclude <regex>    Exclude names matching a regular expression\n"
    "  --list              List selected benches without running them\n"
    "  --fail-fast         Stop after the first failed bench\n"
    "  --repeat <count>     Run the selected benches count times\n"
    "  --build-type <level>  Debug, Release, MinSizeRel, or ReleaseFast (case-insensitive); benchmark with the default Release\n"
    "  --link <file>         Link an object or static library that defines `extern fn` symbols (repeatable)\n"
    "  --static              Linux: link a static musl executable instead of the system glibc\n"
    "  --cpu <name>          Optimized builds: compile for this CPU (native, haswell, ...); the program may not run on older CPUs\n"
    "  -h, --help  Show this help without executing the command\n"
    "\n"
    "Examples:\n"
    "  ms bench bench.ms\n"
    "  ms bench ms.toml --filter \"parse\" --time 500ms\n"
    "  ms bench ms.toml --profile --json\n"
    "  ms bench ms.toml --json --samples 20 > bench.json\n"
    "  ms bench ms.toml --baseline bench.json --fail-over 3\n"},
    {"clean",
    "Usage: ms clean [path] [--user]\n"
    "\n"
    "Remove the compiled-artifact cache (.ms-cache/) for the enclosing workspace or project,\n"
    "or the standalone user cache when run outside a project or with --user.\n"
    "\n"
    "Options:\n"
    "  --user      Remove the standalone user cache (MANUSCRIPT_CACHE_DIR or host cache directory)\n"
    "  -h, --help  Show this help without removing files\n"
    "\n"
    "Environment:\n"
    "  MANUSCRIPT_CACHE_DIR  Override the cache directory for all projects and standalone files\n"
    "  MS_CACHE              off or 0 disables the cache; verify recompiles and checks byte equality\n"
    "  MS_CACHE_MAX_MB       Maximum cache size in MiB before LRU pruning (default 512)\n"
    "\n"
    "Examples:\n"
    "  ms clean\n"
    "  ms clean path/to/ms.toml\n"
    "  ms clean --user\n"},
    {"init",
    "Usage: ms init [--lib | --workspace] [directory]\n"
    "\n"
    "Create a runnable project in the directory (default: the current directory).\n"
    "Writes ms.toml, src/main.ms (a hello program), test.ms, a .gitignore that excludes the\n"
    ".ms-cache/ build cache, and a .gitattributes that keeps source, manifests and the lock LF\n"
    "on Windows checkouts. An existing .gitignore or .gitattributes gets the lines appended.\n"
    "An existing file is never overwritten; the command fails before writing anything when\n"
    "ms.toml, src/main.ms, or test.ms exist.\n"
    "\n"
    "--lib creates a library, which a package must be: its ms.toml has no entry, and\n"
    "src/lib.ms holds a function and a test in place of main.\n"
    "\n"
    "--workspace creates a workspace: a root ms.toml listing the members, an app that\n"
    "imports a greeter library through a path dependency, and one shared ms.lock location\n"
    "at the root. Run `ms test` at the root to test every member.\n"
    "\n"
    "Keep .ms-cache/ out of version control.\n"
    "\n"
    "Options:\n"
    "  --lib        Create a library with no entry, for sharing as a package\n"
    "  --workspace  Create a workspace with an app member and a library member\n"
    "  -h, --help  Show this help without creating files\n"
    "\n"
    "Examples:\n"
    "  ms init\n"
    "  ms init --lib greeter\n"
    "  ms init --workspace team\n"
    "  ms init hello\n"
    "  cd hello && ms run ms.toml -- first second\n"},
    {"install",
    "Usage: ms install [--update @name]... [ms.toml]\n"
    "\n"
    "Download the packages under [dependencies] with git and pin them in ms.lock.\n"
    "A version requirement picks the highest tag that satisfies every requirement of that\n"
    "repository in the whole graph, one copy for each compatible range (a new major is a\n"
    "separate copy). A lock entry that still satisfies them is kept, and it is downloaded\n"
    "at exactly its commit and fails if the content hash differs. Packages are cached read-only outside the project\n"
    "(MS_PACKAGE_CACHE overrides the location). Every other command works offline from\n"
    "the lock and the cache.\n"
    "\n"
    "Options:\n"
    "  --update @name  Pick that dependency's version again and rewrite its lock entry\n"
    "  -h, --help      Show this help\n"},
    {"add",
    "Usage: ms add <url> (--version <requirement> | --tag <tag> | --sha <commit>) [--as @name] [--allow]\n"
    "\n"
    "Add a git dependency to ms.toml and install it. The package name defaults to the\n"
    "repository name without a leading ms- (https://github.com/acme/ms-pg.git is @pg).\n"
    "The package declares the effects it may use; ms prints them, and --allow writes\n"
    "them under [effects] so the project accepts them.\n"
    "\n"
    "Options:\n"
    "  --version <req> A semver requirement on the repository's tags: 1.2 means ^1.2,\n"
    "                  and ~1.2.3 and =1.2.3 are also allowed. One copy is built for\n"
    "                  all requirements in a compatible range.\n"
    "  --tag <tag>     Exactly this tag\n"
    "  --sha <commit>  Exactly this full 40-digit commit\n"
    "  --as @name      The name imports use (@name/file.ms)\n"
    "  --allow         Allow the effects the package declares\n"
    "  -h, --help      Show this help\n"},
    {"remove",
    "Usage: ms remove @name\n"
    "\n"
    "Remove a dependency from [dependencies] and [effects] in ms.toml and from ms.lock.\n"
    "The cached copy stays in the package cache.\n"
    "\n"
    "Options:\n"
    "  -h, --help  Show this help\n"},
    {"search",
    "Usage: ms search [<name or words>... | <path>] [--limit n] [--json]\n"
    "\n"
    "Find a symbol, in the project or the standard library. Matching ignores case\n"
    "and tolerates partial names, small typos, missing underscores, and plain words\n"
    "(read file lines). Exact names rank first.\n"
    "  A project match prints its definition, type, description, and uses.\n"
    "  A standard-library match prints its signature and a path for details.\n"
    "  A lone module or declaration path shows its page, in bounded size:\n"
    "    ms search                 Standard modules, each with a few names\n"
    "    ms search json            One module: a line per declaration\n"
    "    ms search prelude.List    A declaration with its members\n"
    "    ms search prelude.List.sorted\n"
    "                                     One member's signature and doc\n"
    "Run it from the project directory, or any folder under its ms.toml.\n"
    "\n"
    "Options:\n"
    "  --limit <n>  Maximum matches (default 5, at most 10)\n"
    "  --json       Always search, and emit versioned JSON\n"
    "  -h, --help   Show this help\n"
    "\n"
    "Examples:\n"
    "  ms search parse_config\n"
    "  ms search read file lines\n"
    "  ms search json.parse\n"},
    {"lsp",
    "Usage: ms lsp\n"
    "\n"
    "Serve the language server over stdin/stdout until the client disconnects.\n"
    "Configure an LSP-capable editor to launch ms lsp. No file argument is needed.\n"
    "\n"
    "Options:\n"
    "  -h, --help  Show this help without executing the command\n"
    "\n"
    "Examples:\n"
    "  ms lsp\n"},
    {"help",
    "Usage: ms help [command]\n"
    "\n"
    "Show the command list, or detailed usage for one command.\n"
    "\n"
    "Options:\n"
    "  -h, --help  Show this help without executing the command\n"
    "\n"
    "Examples:\n"
    "  ms help\n"
    "  ms help run\n"},
    {"dev",
    "Usage: ms dev doc\n"
    "\n"
    "Tools for working on Manuscript itself. They are not part of writing programs and may change without notice.\n"
    "\n"
    "  doc  Print the documentation of the bundled standard library as versioned JSON: every importable module\n"
    "       (prelude first, then by path) with its declarations, their source excerpts, descriptions, declared effects and\n"
    "       documented members. tools/docgen.ms builds the API reference, the downloads and the description coverage from it.\n"
    "\n"
    "Options:\n"
    "  -h, --help  Show this help\n"
    "\n"
    "Examples:\n"
    "  ms dev doc > stdlib.json\n"},
};
static const size_t MS_HELP_PAGE_COUNT = MS_COUNT_OF(MS_HELP_PAGES);

enum { STATUS_USAGE = 2, SUGGEST_LIMIT = 3, DISTANCE_MAX = 64 };

static void print_text(FILE *stream, const char *text) {
  (void)fputs(text, stream);
}

const char *ms_help_page(MsSpan command) {
  for (size_t i = 1; i < MS_HELP_PAGE_COUNT; i++) {
    if (ms_span_is_text(command, MS_HELP_PAGES[i].name)) {
      return MS_HELP_PAGES[i].text;
    }
  }
  return NULL;
}

void ms_help_print_top(void) {
  print_text(stdout, MS_HELP_PAGES[0].text);
}

/* Levenshtein distance; names past DISTANCE_MAX bytes are far. */
static size_t edit_distance(MsSpan a, MsSpan b) {
  if (a.len > DISTANCE_MAX || b.len > DISTANCE_MAX) {
    return DISTANCE_MAX;
  }
  size_t previous[DISTANCE_MAX + 1];
  size_t current[DISTANCE_MAX + 1];
  for (size_t j = 0; j <= b.len; j++) {
    previous[j] = j;
  }
  for (size_t i = 1; i <= a.len; i++) {
    current[0] = i;
    for (size_t j = 1; j <= b.len; j++) {
      size_t best = previous[j] + 1;
      best = current[j - 1] + 1 < best ? current[j - 1] + 1 : best;
      const size_t diagonal = previous[j - 1] + (a.ptr[i - 1] != b.ptr[j - 1]);
      current[j] = diagonal < best ? diagonal : best;
    }
    for (size_t j = 0; j <= b.len; j++) {
      previous[j] = current[j];
    }
  }
  return previous[b.len];
}

static bool ends_with(MsSpan text, const char *suffix) {
  const size_t length = ms_span_of_text(suffix).len;
  return text.len >= length && ms_span_equal(ms_span_of(text.ptr + text.len - length, length), ms_span_of_text(suffix));
}

static bool looks_like_path(MsSpan name) {
  for (size_t i = 0; i < name.len; i++) {
    if (name.ptr[i] == '/' || name.ptr[i] == '\\') {
      return true;
    }
  }
  return ends_with(name, ".ms") || ends_with(name, ".toml");
}

void ms_help_unknown_command(MsSpan name) {
  (void)fprintf(stderr, "unknown command: %.*s\n", (int)name.len, (const char *)name.ptr);
  const char *best = NULL;
  size_t best_distance = SUGGEST_LIMIT;
  for (size_t i = 1; i < MS_HELP_PAGE_COUNT; i++) {
    const size_t distance = edit_distance(name, ms_span_of_text(MS_HELP_PAGES[i].name));
    if (distance < best_distance) {
      best = MS_HELP_PAGES[i].name;
      best_distance = distance;
    }
  }
  if (best != NULL) {
    (void)fprintf(stderr, "Did you mean 'ms %s'?\n", best);
  } else if (looks_like_path(name)) {
    (void)fprintf(stderr, "'%.*s' looks like a path; commands come first, e.g. 'ms run %.*s' or 'ms check %.*s'.\n",
                  (int)name.len, (const char *)name.ptr, (int)name.len, (const char *)name.ptr, (int)name.len,
                  (const char *)name.ptr);
  }
  print_text(stderr, "Commands: ");
  for (size_t i = 1; i < MS_HELP_PAGE_COUNT; i++) {
    print_text(stderr, i > 1 ? ", " : "");
    print_text(stderr, MS_HELP_PAGES[i].name);
  }
  print_text(stderr, ". Run 'ms --help' for details.\n");
}

bool ms_help_requested(int argc, char **argv) {
  for (int i = 0; i < argc; i++) {
    const MsSpan arg = ms_span_of_text(argv[i]);
    if (ms_span_is_text(arg, "--")) {
      return false;
    }
    if (ms_span_is_text(arg, "-h") || ms_span_is_text(arg, "--help")) {
      return true;
    }
    i += ms_invocation_skips_value(arg);
  }
  return false;
}

int ms_help_command(int argc, char **argv) {
  if (argc == 0) {
    ms_help_print_top();
    return 0;
  }
  if (argc == 1) {
    const char *page = ms_help_page(ms_span_of_text(argv[0]));
    if (page != NULL) {
      print_text(stdout, page);
      return 0;
    }
    ms_help_unknown_command(ms_span_of_text(argv[0]));
    return STATUS_USAGE;
  }
  print_text(stderr, "usage: ms help [command | code]\nRun 'ms --help' to list commands.\n");
  return STATUS_USAGE;
}

int ms_version_command(int argc, char **argv) {
  (void)argv;
  if (argc > 0) {
    (void)fprintf(stderr, "ms --version takes no arguments\n");
    return STATUS_USAGE;
  }
  (void)printf("Manuscript %s\n", MS_VERSION);
  return 0;
}
