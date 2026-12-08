---
name: webrtc/guard-expensive-logging-with-rtc-log-check-level
description: When performing loops, string formatting, or lookups solely for logging, guard the entire preparation scope with RTC_LOG_CHECK_LEVEL or RTC_DLOG_IS_ON
rubric: safety
severity: should_fix
---

**Rule.** When performing non-trivial data preparation solely for logging or
diagnostics—such as string concatenation, `webrtc::StringBuilder` assembly, table
lookups, or collection iterations—guard the entire preparation logic and loop at
the outer scope with `if (RTC_LOG_CHECK_LEVEL(sev))` (or
`RTC_LOG_CHECK_LEVEL_V(sev)`) or `if (RTC_DLOG_IS_ON)` before logging. Do not
perform unconditional data preparation outside the logging macro, and do not
place the debug/log check inside a loop body when the entire iteration exists
solely for logging.

**Why.** Code executed outside `RTC_LOG` expressions runs unconditionally
regardless of active log filter levels. Placing checks inside loop bodies still
forces disabled logging runs and release builds to execute collection traversal,
iterator increments, and temporary allocations. Guarding the outer scope with
`RTC_LOG_CHECK_LEVEL` or `RTC_DLOG_IS_ON` avoids CPU and memory allocation
overhead and allows compiler dead-code elimination when the log severity is
inactive.

## Examples

Bad:

```cpp
// Bad: Unconditional string construction before checking log level.
webrtc::StringBuilder sb;
sb << "Stream format changed:\n";
sb << "    Format: " << format << " ("
   << DebugVideoFormatToString(format) << ")\n";
RTC_LOG(LS_INFO) << sb.Release();

// Bad: Iterating over collection when check is inside loop body.
for (const auto& descriptor : packet->descriptors()) {
  if (RTC_DLOG_IS_ON) {
    RTC_DLOG(LS_VERBOSE) << "Received "
                         << DebugConvertChunkToString(descriptor.data);
  }
}
```

Good:

```cpp
// Good: Guard string construction with RTC_LOG_CHECK_LEVEL.
if (RTC_LOG_CHECK_LEVEL(LS_INFO)) {
  webrtc::StringBuilder sb;
  sb << "Stream format changed:\n";
  sb << "    Format: " << format << " ("
     << DebugVideoFormatToString(format) << ")\n";
  RTC_LOG(LS_INFO) << sb.Release();
}

// Good: Guard the entire loop at the outer scope with RTC_DLOG_IS_ON.
if (RTC_DLOG_IS_ON) {
  for (const auto& descriptor : packet->descriptors()) {
    RTC_DLOG(LS_VERBOSE) << "Received "
                         << DebugConvertChunkToString(descriptor.data);
  }
}
```
