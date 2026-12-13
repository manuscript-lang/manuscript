// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/counter_aggregate_test.go:75 TestCounterAggregatePrivateCellSelection
alias := cell
// expect-error: MS2001 4:10 unknown binding cell; run 'ms search cell' to look up stdlib or project symbols
