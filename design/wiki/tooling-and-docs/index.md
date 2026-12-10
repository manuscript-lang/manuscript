[Wiki](../index.md) › Tooling and docs

# Tooling and docs

Formatter, LSP, CLI, diagnostics, documentation, site.

- [A JSON document writes its members in the order C writes them](a-json-document-writes-its-members-in-the-order-c-writes-them.md): `json_pretty_ordered` fixes top-level order for test, run and build documents; nested `subcode` still differs.
- [One command per job, with options for variants](one-command-per-job-with-options-for-variants.md): 23 subcommands became 15; `--only`, `--only` and `--emit` replace the old names, with no aliases.
- [Effects are implicit-deny comment directives](effects-are-implicit-deny-comment-directives.md): `allow_effect` permits, `effect` declares, `std.` tags on exported stdlib functions, MSL116 warns first.
- [Packages are git dependencies pinned by lock and hash](packages-are-git-dependencies-pinned-by-lock-and-hash.md): `ms install` resolves versions (one copy per compatible range) and pins commit and content hash; builds then work offline; packages declare effects the importer allows.
- [Embedded examples are checked by docs-check](embedded-examples-are-checked-by-docs-check.md): `tools/example-check.ms` runs every `manuscript-example` fence, so a syntax change cannot leave a stale one.
- [Bounded editor work rules](bounded-editor-work-rules.md): Formatter, navigation and token-batch work stays bounded to the query and required context.
- [`--emit faults` lists what the range prover leaves](the-faults-report-lists-what-the-range-prover-leaves.md): unproved fault sites per function; first step toward verifying the stdlib.
- [Workspace scans filter files before running the checker](workspace-scans-filter-files-before-running-the-checker.md): `ms search` took minutes at the repository root until the lexical prefilter and reference search skipped unrelated files.
- [A run over many targets reads, hashes and parses each file once](a-run-over-many-targets-reads-hashes-and-parses-each-file-once.md): `ms check` of a workspace shares one table of read, hashed and parsed files across its targets.

- [A checkout copy of a bundled file is the bundled module](a-checkout-copy-of-a-bundled-file-is-the-bundled-module.md): editing `src/stdlib/*.ms` declared every type twice, giving "expected T, found T"; the file now is the bundled module.
- [Agent help is CLI commands, not a protocol server](agent-help-is-cli-commands-not-a-protocol-server.md): the user evaluated an MCP server (PR #528), judged the CLI the better surface for coding agents, and had it removed.
- [Agents get machine-applicable fixes, structured faults and named replacements](agents-get-machine-applicable-fixes-structured-faults-and-na.md): diagnostics carry a `fix` field when the repair is mechanical (nearest-name misspellings, missing imports), and `ms check --only types --fix` / `ms check --only lint…
- [Diagnostics are `<cause>; <fix>`, and tools key on the cause](diagnostics-are-cause-fix-and-tools-key-on-the-cause.md): agents act on a diagnostic only when it names the cause, the location, and a concrete fix (nearest name, import line, valid options).
- [Editor recovery must preserve delimiter continuations](editor-recovery-must-preserve-delimiter-continuations.md): strict parsing accepts multiline parameters, but declaration recovery that splits their column-zero closing delimiters into separate chunks…
- [The language server is C in src/lsp](the-language-server-is-c-in-src-lsp.md): `ms lsp` is C beside the other commands; sessions are replayed from `tests/lsp`; the deleted Rust server was the reference.
- [Tools read structured causes, not message or line text](tools-read-structured-causes-not-message-or-line-text.md): diagnostics carry an opener line, spawn sites a flag, build settings one `BuildOptions` value.
- [Suppress only pending recovery responses](suppress-only-pending-recovery-responses.md): forward ordinary client replies with the private replay ID before and after recovery.
- [Recovered navigation needs local header ranges](recovered-navigation-needs-local-header-ranges.md): a malformed neighbor must not move declaration names to their keyword positions.
- [Type parameters need scope and receiver positions](type-parameters-need-scope-and-receiver-positions.md): merged method blocks keep one receiver, so each method keeps its receiver arguments; receiver names are uses of the type's parameters.
- [Keep CLI and HTTP documentation with their packages](keep-cli-and-http-documentation-with-their-packages.md): the user explicitly removed the "Application hosts" section.
- [Polish the documentation design without expanding its prose](polish-the-documentation-design-without-expanding-its-prose.md): the user selected Tailwind CSS and Vercel as documentation design references and asked not to add filler.
- [Preserve OS argument identity before dispatch](preserve-os-argument-identity-before-dispatch.md): lossy conversion can select an existing replacement-character filename instead of the requested byte path.
- [Project review must keep library internals behind their boundary](project-review-must-keep-library-internals-behind-their-boun.md): inspection deliberately includes bundled standard source modules.
- [Readable formatting needs paragraphs while retaining inline guards](readable-formatting-needs-paragraphs-while-retaining-inline.md): the user's formatter request keeps inline `if` bodies and introduces natural reading boundaries around declarations, guard sections, substan…
- [Sell the language through a story and concrete proof](sell-the-language-through-a-story-and-concrete-proof.md): unify README and website hero on "Simple like Go. Safe and fast like Rust." with "A compiled language for code written by agents." as the subline; keep technical proof concise and verifiable.
- [Shared editor analysis must preserve selected roots and overlays](shared-editor-analysis-must-preserve-selected-roots-and-over.md): resolve the nearest manifest before sharing analysis.
- [Signature labels follow checked callees](signature-labels-follow-checked-callees.md): use checked callee spans and retain grouped receiver boundaries inside interpolation.
- [Source freshness does not establish published freshness](source-freshness-does-not-establish-published-freshness.md): after the concurrency simplification, source declarations and generated Markdown were current while the checked-in website still exposed ret…
- [Standard declarations are source that tools must navigate](standard-declarations-are-source-that-tools-must-navigate.md): the user asked to keep standard type definitions in Manuscript so editor tooling can use them.
- [Standard-library prose has the same owner as declarations](standard-library-prose-has-the-same-owner-as-declarations.md): the user requires `.ms` standard-library sources to own all library documentation.
- [Teach a runnable path before formal reference](teach-a-runnable-path-before-formal-reference.md): public documentation should focus on Manuscript and what readers can build.
- [User tooling must work in the shipped binary](user-tooling-must-work-in-the-shipped-binary.md): documentation generation was requested as an `ms` subcommand for users, rather than only a repository generator.
- [Tooling change checklist](tooling-change-checklist.md): formatter, LSP, CLI, diagnostics, and debugging rules to check before editing tooling.
- [Stdout errors include the final flush](stdout-errors-include-final-flush.md): small buffered writes and large direct writes fail at different points; neither failure may silently become a successful command.
- [CLI durations truncate each component exactly](cli-durations-truncate-each-component-exactly.md): float rounding and summing fractions before truncation can admit budgets below the command's minimum.
- [Keep the toolchain lean: no map, review, inspect, explain, watch or profile](keep-the-toolchain-lean-no-map-review-profile-watch.md): the cut list and why `ms search` stayed.
- [Profile native programs by Manuscript position](profile-native-programs-by-manuscript-position.md): `ms run --profile` was cut (2026-12); the debug-information and native-debugger lessons still apply.
- [ReleaseFast drops every index check and 64-bit overflow checks](releasefast-drops-list-bounds-and-64-bit-overflow-checks.md): one shared MIR flag; measured gain; what stays checked.
