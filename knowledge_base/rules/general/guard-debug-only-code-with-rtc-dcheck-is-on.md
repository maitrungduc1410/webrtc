---
name: webrtc/guard-debug-only-code-with-rtc-dcheck-is-on
description: 'When acquiring locks, calculating values, or branching solely for RTC_DCHECK assertions, guard supporting code with #if RTC_DCHECK_IS_ON or inline inside the macro'
rubric: safety
severity: should_fix
---

**Rule.** When acquiring synchronization locks (such as `MutexLock`), reading state, computing
intermediate values, or evaluating edge-case checks solely for `RTC_DCHECK`
assertions, keep the logic inside the `RTC_DCHECK` expression (e.g. using
short-circuit boolean operators) or guard the supporting code and assertions
together with `#if RTC_DCHECK_IS_ON` (or `if constexpr (RTC_DCHECK_IS_ON)`). Do
not execute debug-only calculations, lock acquisitions, or control-flow branches
unconditionally outside `RTC_DCHECK`.

**Why.** In release builds without DCHECKs enabled, `RTC_DCHECK` compiles out
completely. Unconditionally acquiring mutexes, reading synchronization state,
performing calculations, or introducing production control-flow branches solely
for debug checks introduces unnecessary lock contention, runtime CPU overhead,
and binary size. Inlining logic into `RTC_DCHECK` or enclosing both setup and
assertions within `#if RTC_DCHECK_IS_ON` ensures debug work is completely
eliminated in release builds.

## Examples

Bad:

```cpp
// Bad: Mutex acquired in release builds or assertion left outside guard.
MutexLock lock(&pending_lock_);
RTC_DCHECK(pending_.empty());

// Bad: Intermediate calculation executed unconditionally in release builds solely for RTC_DCHECK.
int64_t millihertz = frequency.millihertz<int64_t>();
int64_t kMaxBeforeConversion =
    std::numeric_limits<int64_t>::max() / 8 / millihertz;
RTC_DCHECK_LE(size.bytes(), kMaxBeforeConversion);
```

Good:

```cpp
// Good: Enclose both debug-only lock and assertion inside #if RTC_DCHECK_IS_ON.
#if RTC_DCHECK_IS_ON
MutexLock lock(&pending_lock_);
RTC_DCHECK(pending_.empty());
#endif

// Good: Guard debug-only calculation with #if RTC_DCHECK_IS_ON (preserving any production early returns outside).
#if RTC_DCHECK_IS_ON
int64_t millihertz = frequency.millihertz<int64_t>();
RTC_DCHECK_LE(size.bytes(),
              std::numeric_limits<int64_t>::max() / 8 / millihertz);
#endif
```
