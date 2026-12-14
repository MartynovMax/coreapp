# Article 1 — Experiment Matrix

Matrix of benchmark scenarios for collecting data for Article 1:
**"Allocation and Lifetime Design Space in C++ Systems"**

The [runner configuration](../config/article1_matrix.json) contains all 39 scenarios. The [benchmark guide](../README.md) shows how to load it with `--config`.

---

## Workload Profiles

| Profile | `size_min` | `size_max` | `operation_count` | `max_live_objects` | `alloc_free_ratio` | Description |
|---|---|---|---|---|---|---|
| `fixed_small`   | 32  | 32  | 100 000 | 1 000 | 0.50 | Fixed 32-byte objects, steady churn |
| `variable_size` | 8   | 512 | 100 000 | 1 000 | 0.50 | Uniform [8–512] bytes              |
| `churn`         | 16  | 64  | 200 000 | 500   | 0.60 | High-churn small objects, smaller live-set |

---

## Baseline matrix (31 scenarios)

`✓` — valid scenario · `✗` — excluded (see reasons below)

### malloc (baseline)

| Lifetime \ Workload | `fixed_small` | `variable_size` | `churn` |
|---|---|---|---|
| `fifo`       | ✓ | ✓ | ✓ |
| `lifo`       | ✓ | ✓ | ✓ |
| `random`     | ✓ | ✓ | ✓ |
| `long_lived` | ✓ | ✓ | ✓ |

**12 scenarios**

### monotonic_arena

| Lifetime \ Workload | `fixed_small` | `variable_size` | `churn` |
|---|---|---|---|
| `fifo`       | ✗ | ✗ | ✗ |
| `lifo`       | ✗ | ✗ | ✗ |
| `random`     | ✗ | ✗ | ✗ |
| `long_lived` | ✓ | ✓ | ✓ |

**3 scenarios**

> **Semantics for all MonotonicArena workloads (bulk-reclaim model):**  
> `BumpArena::Deallocate()` is a no-op — individual frees do not return memory.  
> All three workload profiles use **alloc-only** (ratio forced to 1.0) + `Arena::Reset()` at BulkReclaim phase.  
> - `fixed_small`: allocate fixed 32-byte blocks, accumulate, bulk reset.  
> - `variable_size`: sizes vary [8–512], no individual frees, bulk reset.  
> - `churn`: "allocation pressure with periodic bulk reset" — accumulate under pressure, reset at phase boundary.  
>
> Including FIFO/LIFO/Random lifetimes for MonotonicArena would mix semantics (lifetime model says X, but actual reclaim does Y), making cross-allocator comparison misleading.

### pool_allocator

| Lifetime \ Workload | `fixed_small` | `variable_size` | `churn` |
|---|---|---|---|
| `fifo`       | ✓ | ✗ | ✗ |
| `lifo`       | ✓ | ✗ | ✗ |
| `random`     | ✓ | ✗ | ✗ |
| `long_lived` | ✓ | ✗ | ✗ |

**4 scenarios**

> `PoolAllocator` requires a fixed block size at construction. Variable-size and churn workloads
> cannot be represented correctly without changing the allocator semantics.  
> Proxying through `SegregatedListAllocator` is not done here — it is a different allocator with
> different behavior and belongs in the `segregated_list` row.

### segregated_list

| Lifetime \ Workload | `fixed_small` | `variable_size` | `churn` |
|---|---|---|---|
| `fifo`       | ✓ | ✓ | ✓ |
| `lifo`       | ✓ | ✓ | ✓ |
| `random`     | ✓ | ✓ | ✓ |
| `long_lived` | ✓ | ✓ | ✓ |

**12 scenarios** · size classes: `[16, 32, 64, 128, 256, 512]` bytes, 2048 blocks each

---

## Totals

| Allocator | Valid scenarios |
|---|---|
| `malloc`          | 12 |
| `monotonic_arena` |  3 |
| `pool_allocator`  |  4 |
| `segregated_list` | 12 |
| **Total**         | **31** |

---

## Extended workloads (8 scenarios)

| Workload | Lifetime | Allocators |
| --- | --- | --- |
| Fixed-size, scaled to one million operations | Random | malloc, fixed-size pool, segregated free list |
| Variable-size, scaled to one million operations | Random | malloc, segregated free list |
| High churn | Random | malloc, segregated free list |
| 32-byte requests matched to one size class | Random | segregated free list |

## Exclusion Rules

| Excluded combination | Reason |
|---|---|
| `monotonic_arena` × `fifo` / `lifo` / `random` | `BumpArena::Deallocate()` is a no-op; individual frees impossible; comparison misleading |
| `pool_allocator` × `variable_size` | `PoolAllocator` requires fixed block size; incompatible workload |
| `pool_allocator` × `churn` | Same as above |

---

## Allocator Notes

| Allocator | Implementation | Notes |
|---|---|---|
| `malloc` | `core::MallocAllocator` | Uses the C runtime heap for ordinary alignment |
| `monotonic_arena` | `core::BumpArena` via `ArenaAllocatorAdapter` | Bulk-reclaim semantics only; `Arena::Reset()` at BulkReclaim phase |
| `pool_allocator` | `core::PoolAllocator` | 32-byte blocks. Long-lived objects need 101,000 slots. Other profiles use max_live_objects + 512. |
| `segregated_list` | `core::SegregatedListAllocator` | Size classes: 16/32/64/128/256/512 bytes, 2048 blocks each; fallback = malloc |
| `freelist_allocator` | **Not implemented** | Replaced by `segregated_list` in this matrix |

## Reading the measurements

The runner performs one warmup phase per requested iteration. Each measured
repetition then runs RampUp, Steady and BulkReclaim. The CSV columns
`ops_per_sec_mean` and `throughput_bytes_per_sec_mean` are arithmetic means
of the per-repetition Steady rates only. Without Steady samples these columns
are empty. The event log records allocation failures for each phase.

Long-lived pool scenarios retain the RampUp objects throughout Steady.
Automatic capacity covers both phases and at least one warmup batch.
An explicit `pool_block_count` overrides this default. Any allocation failure
invalidates the matrix scenario, even without the counter system enabled.
Check the exit code and the final CSV status before comparing rates.

### Comparison groups

Compare allocators within a lifetime and workload pair. FIFO, LIFO and random
can also be compared at fixed workload settings. Treat `long_lived` as a
separate retain-until-reclaim experiment. Its allocation-only Steady phase
and growing live set confound a comparison against the churn models. Steady
timings exclude BulkReclaim.

Compare `ideal_fit_32` against `segregated_list/random/fixed_small`. Both
use the same request sequence and 2048 blocks in the 32-byte class. The
specialized configuration uses only that class.

### Workload and footprint checks

The original heavy_churn generator is preserved for comparisons. When the
live count is between zero and 200, it chooses allocation with probability
0.9. At 200 it must free an object. With seed 42 the resulting 200,000
Steady operations comprise 99,999 allocations and 100,001 frees, including
88,843 forced frees per repetition. Report the realized share separately.
The probability does not measure address reuse.

For segregated lists, the footprint estimate adds the peak simultaneous
requested bytes served by fallback to the preallocated class capacities.
The peak includes objects retained from RampUp. Only fallback calls made
during Steady count towards fallback_count. This estimate omits allocator
headers, rounding inside the fallback heap, and process-level memory.
The benchmark measures the fallback path with byte accounting enabled.

### Historical data

The April 2026 archive used the highest rate across all phases, including
warmup, in the mean columns. The archived long-lived pool ran out of slots
after 512 successful Steady allocations per repetition. Exclude this row from
comparisons of successful operations. The old Windows malloc baseline used
VirtualAlloc. Repeat the matrix on comparable hardware with the current runner.
