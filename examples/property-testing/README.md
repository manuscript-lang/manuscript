# Property testing

Properties from `@std/test/property.mn` check `insertion_sort` on generated lists.

```sh
mn test examples/property-testing/mn.toml            # 100 cases per property
mn test examples/property-testing/mn.toml --runs 1000
mn test examples/property-testing/mn.toml --fuzz 30s  # keep generating for 30s per property
mn test examples/property-testing/mn.toml --seed 1234 # replay a reported failure
```

Change `sorted.insert(at, n)` to `sorted.append(n)` in `src/main.mn` and rerun to see a shrunk counterexample.
