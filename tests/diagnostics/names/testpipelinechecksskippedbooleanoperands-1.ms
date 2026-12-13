// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/pipeline_test.go:47 TestPipelineChecksSkippedBooleanOperands
fn value() Bool => return false and missing
// expect-error: MS2001 4:37 unknown binding missing; run 'ms search missing' to look up stdlib or project symbols
