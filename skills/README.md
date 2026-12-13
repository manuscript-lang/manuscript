# Manuscript skills

[AGENTS.md](../AGENTS.md#targeted-references-read-on-demand) routes sessions to repository workflows. `skills/` is the shared source; `.agents/skills/` and `.claude/skills/` hold discovery symlinks.

Each skill encodes the instructions Chinmay repeats most for that kind of task, in his words. Keep it that way: add a skill only for something he asks for over and over, and cut guidance he never asks for.

- [manuscript-change](manuscript-change/SKILL.md): common contract trace, checks, and wiki-update workflow.
- [language-design](language-design/SKILL.md): syntax, types, semantics, design proposals, and Chinmay's design taste.
- [simplify](simplify/SKILL.md): remove duplicated behavior, unnecessary work, special cases, and layers.
- [documentation](documentation/SKILL.md): guides, generated API reference, Hugo book, and landing-page revamps.
- [repository-maintenance](repository-maintenance/SKILL.md): packages, pins, CI and CI time, releases, and catalog upkeep.
- [create-pr](create-pr/SKILL.md): PR workflow, filing and fixing issues.
- [bug-bash](bug-bash/SKILL.md) / [perf-bash](perf-bash/SKILL.md): bug and perf bashes, including adding a benchmark.

## Maintain the catalog

- Each skill needs `SKILL.md` with `name` and `description` frontmatter, a concrete trigger, repository entry points, and applicable checks. Match the folder and frontmatter names.
- Keep common tracing in `manuscript-change`, design taste in `language-design`, and durable lessons in `design/wiki/` through its "Record durable lessons" section. Link to specifications instead of copying them.
- Keep `agents/openai.yaml`, both discovery links, and the AGENTS.md routing table aligned.
- Check Markdown targets, frontmatter, metadata, and symlinks after catalog edits. Search for removed names. Regenerate changed third-party notices with `make licenses`; verify with `make licenses-check`.
