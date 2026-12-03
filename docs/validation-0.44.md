# 0.44.0 reliability validation

This pass addresses host/runtime reliability.

## Checked on 22 November 2026

Linux x64, GCC 14, release build with warnings treated as errors:

| Check | Result |
|---|---|
| Full player entry point and dispatch linked with empty function-table fixture | Passed |
| Recompiler/loader/runtime-helper unit suite | Passed, including synthetic XBE load from a Unicode path |
| x87 consistency, 200,000 cases | Passed |
| Audio engine unit suite | Passed, including zero-length mix/submix handling |
| Kernel/runtime host tests | Passed, including five save generations, backup failure before truncation and in-place write, append, invalid offsets, short information structures, growth seen by read-only handles, and real `/dev/full` write/flush/close failure |
| SDL platform tests | Passed: settings replacement, BOM, Unicode path, audio outage/recovery, virtual rumble stop and subsystem ownership |
| Vulkan renderer | Skipped locally: no working Vulkan device |
| AddressSanitizer + UndefinedBehaviorSanitizer | All four selected suites passed: core, host, audio and platform |

LeakSanitizer is disabled in this environment because it runs under ptrace.
The sanitizer run exposed an empty-buffer reference in zero-length audio mixes;
it was fixed without removing the tests' intentional gain priming.

Windows CI additionally runs the launcher fixture. It uses mock lifter/ninja
children and an empty disc layout. The test checks changed
kit contents at the same version, preserving a locked executable/stamp, then
launching a child with Unicode, spaces, `%PATH%` and `&` in the disc path.
Cross-platform CI compiles the complete player; Linux CI treats inability to
initialise Vulkan as a failure.

Save history is per-file and per-open-handle, not a transaction spanning a group
of save files. Backups may add disk I/O during saves. They preserve the prior
file before destructive work and refuse the mutation if the backup fails.

## Reproduce the checks without game files

```sh
cmake -S . -B build -DQILIN_WERROR=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure

cmake -S . -B build-sanitize -DCMAKE_BUILD_TYPE=Debug \
  -DQILIN_SANITIZE=address,undefined
cmake --build build-sanitize --target qilin_tests qilin_host_tests \
  qilin_audio_tests qilin_platform_tests --parallel
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir build-sanitize \
  -R '^(qilin_tests|qilin_host_tests|qilin_audio_tests|qilin_platform_tests)$' \
  --output-on-failure
```
