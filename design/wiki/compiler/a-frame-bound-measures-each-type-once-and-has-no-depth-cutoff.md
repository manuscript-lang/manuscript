# A frame bound measures each type once and has no depth cutoff

`tools/ms1/mir/src/frame.ms` bounds a function's frame so the stack check leaves enough room. It used to stop at depth 16 and answer two words, so a record nested deeper got a bound that was too small and the stack check let the frame overflow.

- A type that contains itself is boxed (`boxing.ms`): its value is one pointer, so the bound counts one word for a boxed enum or optional. The types met by value then form a graph without cycles, and no depth is needed.
- Each type is measured once per function and kept. Without that, a tower of records that each hold two of the one below is measured 2^depth times.
- A type is entered at one word while it is being measured, so an unexpected cycle ends instead of looping.
- Test: `tools/ms1/mir/src/depth_test.ms` (a 40-level tower, and a record that holds a boxed enum twice).
