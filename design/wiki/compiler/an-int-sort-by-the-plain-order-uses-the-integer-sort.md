# An Int sort by the plain order uses the integer sort

`specialize_int_sorts` (`tools/ms1/opt/src/sort_order.ms`, after `inline_module`) runs a known comparator closure on the three orderings of its two arguments, with the arguments standing for themselves. Only comparisons, constants, branches, local stores and calls are followed; arithmetic makes it give up, so `a - b` and `a % 4` keep the generic sort. A comparator that answers below 0 for `a < b` and above 0 for `a > b` turns `MOP_LIST_SORT_CMP` into `MOP_LIST_SORT` (`b` = 1 for the reverse), which the emitter sends to `msrt_list_sort_ints`.

Measured: `sort_1M` fell from about 85 ms to the C `ms` time (about 40 ms with start-up). Equal `Int`s are indistinguishable, so the unstable radix sort gives the stable sort's list. Port of `opt_sortgen.c`'s plain-order check; the difference order (`a - b`) and generated sorts for other elements are not ported.
