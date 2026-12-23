# NIST CSG tests

Run individual correctness tests with their build targets, such as
`cmake --build <build> --target regress-nurbs_nist2_csg`. With the tools and
fixtures already built, list the NIST conversion tests with
`ctest --test-dir <build> -N -R "^regress-nurbs_nist[0-9]+_csg"`.
Narrow the regex to select the cases you want to run.

## Conversion and raytrace benchmark

`cmake --build <build> --target regress-nurbs-csg-bench` runs the full survey.
The target is not part of the default build or CTest suite. Set any of these
environment variables for the build command to run a subset without
reconfiguring. List values are comma-separated.

| Variable | Accepted values | Default |
| --- | --- | --- |
| `NIST_BENCH_CASES` | NIST example numbers `1` through `11` | All 11 |
| `NIST_BENCH_MODES` | `brep`, `exact`, `approx` | All three |
| `NIST_BENCH_PHASES` | `convert`, `render`, `volume` | All three |
| `NIST_BENCH_CACHE` | `cold`, `cached` | Both |
| `NIST_BENCH_RESOLUTION` | Positive square image side length in pixels | `1024` |
| `NIST_BENCH_TRIALS` | Positive count of timed render trials | `3` |

For example, time one cold approximate CSG render of NIST 2 (POSIX shell):

```sh
NIST_BENCH_CASES=2 NIST_BENCH_MODES=approx NIST_BENCH_PHASES=render \
NIST_BENCH_CACHE=cold NIST_BENCH_RESOLUTION=256 NIST_BENCH_TRIALS=1 \
  cmake --build <build> --target regress-nurbs-csg-bench
```

In PowerShell, set the same variables with `$env:NIST_BENCH_CASES = '2'`,
and so on, before running the build command. Remove the overrides afterward
to restore the full survey. To check conversion alone, select `convert`;
to sample approximate volume without timed renders, select `volume` and
include `approx` among the modes.

Selected conversions are regenerated from the original fixture whenever
needed, even when `convert` is not listed. Render and volume runs use the
original BRep camera; cached renders also run an untimed warmup. Volume
compares against the original even if `brep` timing is not selected, and
only runs when a conversion reports using approximation. Resolution applies
to both timed renders and volume sampling; trials apply only to renders.

The script prints the CSV output directory. Subsets write under
`regress/nurbs/csg-bench/subsets/` in the build tree and do not overwrite
the full survey. For already built tools and fixtures, the generated
`regress/nurbs/regress-nurbs-csg-bench.cmake` can also be run with `cmake -P`:
pass `-DMGED=...`, `-DRT=...`, `-DRTWEIGHT=...`, and any selector overrides
before `-P`. A `-D` selector takes precedence over the environment.
