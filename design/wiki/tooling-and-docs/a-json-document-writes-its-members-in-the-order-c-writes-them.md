# A JSON document writes its members in the order C writes them

Conformance compares the `ms test --json` text of a sidecar fixture, so member order is part of the output. A typed record writes its fields in declaration order, and a required field cannot follow an optional one, so ms1's `TestDocument`, `RunDocument` and `BuildDocument` put `reason`, `listed` and `repeat` last where C writes them first or in the middle.

- `json_pretty_ordered` (`tools/ms1/tooling/src/json_out.ms`) re-orders the top-level members after the record is written; the order lists sit beside the documents (`report_json.ms`, `test_report.ms`), copied from `src/cli/test_document.c`, `run_command.c`, `build_command.c`. Test: `tools/ms1/cli/src/report_json_test.ms`.
- Not done: nested members. `JsonDiag` writes `subcode` last, C writes it after `code`; `ms1 check --json` therefore still differs from C there.
- Most of `tools/ms1/scripts/selfhost-baseline.txt` is not this: only the 43 sidecar fixtures read the JSON, the rest are missing ms1 features.
