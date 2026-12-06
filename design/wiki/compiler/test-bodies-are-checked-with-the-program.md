# Test bodies are checked with the program

C type-checks `test` blocks in a plain `mn check`, not only when tests run. ms1 now registers each test of the program's own modules as a function (`register_tests`) whatever the mode, so their diagnostics appear. Only a test build renames `main` and synthesises the runner.

Registering a test must not create types for a program without tests: `make_result_ty` runs when the first test is found.
