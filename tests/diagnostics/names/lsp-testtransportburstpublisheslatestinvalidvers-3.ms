// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/lsp/scheduling_test.go:123 TestTransportBurstPublishesLatestInvalidVersion
fn answer() Int => missing
// expect-error: MS2001 4:20 unknown binding missing; run 'ms search missing' to look up stdlib or project symbols
