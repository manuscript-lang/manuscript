# Manuscript skills

[AGENTS.md](../AGENTS.md#workflow-skills) routes sessions to repository workflows. `skills/` is the shared source; `.agents/skills/` and `.claude/skills/` hold discovery symlinks.

- [manuscript-change](manuscript-change/SKILL.md): common contract trace, checks, and wiki-update workflow.
- [language-design](language-design/SKILL.md): syntax, types, semantics, and Chinmay's design taste.
- [simplify](simplify/SKILL.md): remove duplicated behavior, unnecessary work, special cases, and layers.
- [author-proposal](author-proposal/SKILL.md): structure, checked examples, and review flow for `design/proposals/`.
- [documentation](documentation/SKILL.md): guides, generated API reference, Hugo book, and landing-page revamps.
- [repository-maintenance](repository-maintenance/SKILL.md): packages, pins, CI, releases, and catalog upkeep.
- [create-pr](create-pr/SKILL.md) / [create-issue](create-issue/SKILL.md) / [fix-issue](fix-issue/SKILL.md): PR, issue, and issue-to-close workflows.
- [bug-bash](bug-bash/SKILL.md) / [perf-bash](perf-bash/SKILL.md) / [add-benchmark](add-benchmark/SKILL.md) / [ci-time](ci-time/SKILL.md): bug-bash, perf-bash, benchmarks, and 10-minute CI budget workflows.

## Maintain the catalog

- Each skill needs `SKILL.md` with `name` and `description` frontmatter, a concrete trigger, repository entry points, and applicable checks. Match the folder and frontmatter names.
- Keep common tracing in `manuscript-change`, design taste in `language-design`, and durable lessons in `design/wiki/` through its "Record durable lessons" section. Link to specifications instead of copying them.
- Keep `agents/openai.yaml`, both discovery links, and the AGENTS.md routing table aligned.
- Check Markdown targets, frontmatter, metadata, and symlinks after catalog edits. Search for removed names. Regenerate changed third-party notices with `make licenses`; verify with `make licenses-check`.
