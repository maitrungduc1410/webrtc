---
name: webrtc/assert-invariants-with-rtc-check-over-fallback
description: Assert guaranteed invariants, preconditions, and types with RTC_CHECK or RTC_DCHECK instead of defensive runtime checks, fallback branches, clamping, or recovery
rubric: readability
severity: should_fix
---

**Rule.** Assert guaranteed internal invariants, function preconditions, variant
types (std::holds_alternative), non-null pointers, and
expected states using RTC_CHECK, RTC_DCHECK, or relational comparison macros
(RTC_DCHECK_GE, RTC_DCHECK_LT, RTC_DCHECK_EQ, RTC_CHECK_LE) instead of adding
defensive runtime if checks, dead fallback branches, defensive clamping
(std::min, std::max, std::clamp), defensive rounding adjustments, or silent
error returns.

When asserting invariants, follow these guidelines:
- Post-assertion recovery: Never follow an assertion with redundant defensive handling (e.g., `if (!ptr) return;` after `RTC_DCHECK(ptr)`). Use RTC_CHECK if execution must halt unconditionally in release builds, or omit the recovery branch entirely.
- Boundary and branch conditions: Assert invariant preconditions (e.g., `RTC_CHECK_GE(val, 0)`) and branch only on legitimate runtime edge cases (e.g., `if (val == 0)`) rather than masking impossible states (`if (val <= 0)`). When handling codepaths where an unsupported state is a programming error, assert the precondition directly inside the branch rather than filtering it out of the branch condition and falling through to generic error handling.
- Listeners and state transitions: Assert required event listeners or exhaustive state transitions directly; use RTC_DCHECK_NOTREACHED() in unreachable branches rather than silently dropping events.

**Why.** Defensive runtime conditionals, dead fallback branches, silent error returns, and post-assertion recovery
branches mask upstream caller bugs, introduce dead and untested control paths,
add runtime overhead in performance-sensitive paths, and mislead readers into
believing impossible states or invalid configurations are valid normal execution
paths. Asserting invariants directly with RTC_CHECK and RTC_DCHECK documents
contracts, ensures violations fail fast during development and testing, and
allows checks to be completely compiled out in release builds when using
RTC_DCHECK.

## Examples

Bad:

```cpp
// 1. Silent fallback on invalid precondition or redundant post-DCHECK recovery:
RTC_DCHECK(delegate_);
if (!delegate_ || prio_level < 0 || prio_level >= kNumPriorityLevels) {
  return;
}

// 2. Defensive clamping on guaranteed bounds:
spatial_index = std::min(spatial_index, svc_params_->number_spatial_layers - 1);

// 3. Filtering invalid invariant out of branch condition into generic error:
} else if (server_address_.proto == PROTO_DTLS && !SharedSocket()) {
  // ... create DTLS socket ...
}
if (!socket_) {
  error_ = SOCKET_ERROR;
  return false;
}

// 4. Defensive check on variant guaranteed by contract:
if (!std::holds_alternative<RTPVideoHeaderH264>(packet->video_header.video_type_header)) {
  return result;
}
```

Good:

```cpp
// 1. Direct precondition assertions (use RTC_CHECK if fatal in all builds):
RTC_CHECK(delegate_);
RTC_DCHECK_GE(prio_level, 0);
RTC_DCHECK_LT(prio_level, kNumPriorityLevels);

// 2. Assert bounds with RTC_DCHECK instead of runtime clamping:
RTC_DCHECK_LT(spatial_index, svc_params_->number_spatial_layers);

// 3. Match branch condition and assert precondition directly inside branch:
} else if (server_address_.proto == PROTO_DTLS) {
  RTC_DCHECK(!SharedSocket());
  // ... create DTLS socket ...
}
if (!socket_) {
  error_ = SOCKET_ERROR;
  return false;
}

// 4. Direct access to variant guaranteed by contract:
RTC_DCHECK(std::holds_alternative<RTPVideoHeaderH264>(
    packet->video_header.video_type_header));
```
