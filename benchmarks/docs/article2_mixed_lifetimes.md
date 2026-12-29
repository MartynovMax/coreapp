# Article 2: mixed lifetimes

These scenarios place short-lived and long-lived objects in one live set. They are the workload side of the question behind Article 2: how much memory stays occupied when a few long-lived objects sit between many short-lived ones.

The [runner configuration](../config/article2_mixed_lifetimes.json) contains 18 scenarios: six workloads for `malloc`, `pool_allocator` and `segregated_list`.

```bash
./build/benchmarks/coreapp_benchmarks \
  --config=benchmarks/config/article2_mixed_lifetimes.json \
  --filter='article2/*/mixed/bimodal' \
  --measurements=timer,counter --format=all --out=results/bimodal
```

## Model

Time is counted in allocations, not in nanoseconds. An object that is created by allocation `t` with lifetime `L` is freed immediately before allocation `t + L`. Every allocator therefore receives the same requests in the same order, no matter how fast it is.

A workload has lifetime classes and stages:

- A **class** has a uniform size range and a lifetime: `exponential` with a mean, `uniform` with a minimum and a maximum, or `permanent` (the object lives until BulkReclaim).
- A **stage** has a number of allocations and a weight for each class. The share of a class is its weight divided by the sum of the weights. Classes that are not listed get no allocations.

The first stage is RampUp. The remaining stages form the timed Steady phase. BulkReclaim frees the survivors in the order of their creation.

The runner resolves the whole sequence before the timed region, so sampling lifetimes does not affect the timings. The seed fixes the sequence. Class selection, sizes and lifetimes use separate random streams: changing the lifetime of one class does not change the sizes or the classes of the other objects. Lifetimes are sampled with integer arithmetic, which keeps the sequence identical on every platform.

## Expected live objects

In a steady state, Little's law gives the number of live objects of a class:

```
live objects = share of allocations × mean lifetime
```

| Workload | Class | Share | Mean lifetime | Expected live objects |
| --- | --- | ---: | ---: | ---: |
| `bimodal` | short | 0.98 | 256 | 251 |
| `bimodal` | long | 0.02 | 50 000 | 1 000 |
| `trimodal` | short | 0.90 | 128 | 115 |
| `trimodal` | medium | 0.09 | 4 096 | 369 |
| `trimodal` | long | 0.01 | 50 000 | 500 |

In `bimodal`, 2% of the allocations produce about 80% of the live objects. A class approaches its expected count as `1 - exp(-t / mean)`, so the RampUp stage of 200 000 allocations (four mean lifetimes) reaches about 98% of it.

## Workloads

| Workload | Classes and sizes in bytes | Purpose |
| --- | --- | --- |
| `bimodal` | 98% short and 2% long, all 16–256 | Long-lived objects scattered among short-lived ones of the same sizes |
| `trimodal` | 90% short, 9% medium, 1% long, all 16–256 | Adds objects that outlive the short ones but do not stay |
| `phase_shift` | As `trimodal`; the shares change between four Steady stages | Changes the mix while long-lived objects stay, for studying whether memory is reused after a medium-heavy stage |
| `small_long_large_short` | Long 16–64, short 256–512 | Small survivors in the memory of large short-lived objects |
| `small_short_large_long` | Short 16–64, long 256–512 | The opposite correlation of size and lifetime |
| `anchors_churn` | RampUp: 90% churn, 10% permanent; Steady: churn only | Fixed anchors with churn around them |

Except in `anchors_churn`, RampUp has 200 000 allocations and Steady 300 000 (`phase_shift`: 400 000). `anchors_churn` has 20 000 and 300 000.

## Allocators

- `pool_allocator` has one block size, equal to the largest size of the workload, and as many blocks as the peak number of live objects.
- `segregated_list` uses the same size classes as Article 1.
- `monotonic_arena` is not included. It ignores individual frees, so lifetimes would have no effect on it.

## Output

The JSONL output has a `LifetimeClassSample` event for each class at the end of each stage. The manifest records the parameters and the seed of each workload. See the [output schema](../output/README.md#lifetime-class-samples).

## Limitations

- The lifetimes are independent samples. In real programs, objects that are allocated together tend to die together, and [Johnstone and Wilson](https://sfkaplan.people.amherst.edu/courses/2016/fall/COSC-461/documents/Johnstone-Memory-fragmentation-problem.pdf) show that random traces do not predict how an allocator performs on a real program. Use these scenarios to isolate the effect of the lifetime mix, not to rank allocators for an application.
- The shares and lifetimes are chosen for the experiment, not measured in an application. The shape follows published profiles in which most objects are short-lived and a few live much longer ([Maas et al., ASPLOS 2020](https://cs.utexas.edu/~mckinley/papers/llama-asplos-2020.pdf); [Zhou et al., ASPLOS 2024](https://people.csail.mit.edu/delimitrou/papers/2024.asplos.memory.pdf)).
- The live set is small. Its peak is between about 150 and 420 KB, and it falls to about 24 KB in the `short_only` stage of `phase_shift`. Resident memory of the process is too coarse to compare allocators at this scale. Increase the lifetimes and the number of allocations for such a measurement.
- The scenarios do not measure fragmentation yet. They report reserved bytes once per repetition, and only for allocators that expose them. For the pool and the segregated list this value is mostly the capacity fixed at construction, so it does not show reuse. `malloc` reports nothing.
