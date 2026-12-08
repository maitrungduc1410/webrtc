---
name: webrtc/avoid-nesting-rtc-log-error-in-arguments
description: When logging and returning RTCErrors, use explicit return RTC_LOG_ERROR(...) rather than duplicate RTC_LOG statements, hidden-return macros, or nesting in arguments
rubric: readability
severity: should_fix
---

**Rule.** Use explicit `return RTC_LOG_ERROR(...)` when logging and returning
`RTCError`s instead of duplicating error messages in a separate
`RTC_LOG(LS_ERROR)` call. Do not use macros that conceal return statements or
control flow (such as `LOG_AND_RETURN_ERROR`), and do not nest
`RTC_LOG_ERROR(...)` inside function or callback arguments.

**Why.** `RTC_LOG_ERROR` is designed for visible `return RTC_LOG_ERROR(...)`
statements that eliminate duplicate error strings by logging at `LS_ERROR` and
returning the `RTCError` directly. Macros that hide return statements obscure
control flow at the call site, while nesting logging macros inside argument
expressions conceals logging side-effects during parameter evaluation.

## Examples

Bad:

```cpp
// Bad: Duplicating log message and return error
RTC_LOG(LS_ERROR) << "No transport assigned for mid=" << mid();
return RTCError::InvalidState()
       << "No transport assigned for mid=" << mid();

// Bad: Macro conceals return statement
LOG_AND_RETURN_ERROR(RTCErrorType::INVALID_MODIFICATION,
                     "Failed to start SCTP transport.");

// Bad: Nesting RTC_LOG_ERROR inside callback argument
std::move(callback)(RTC_LOG_ERROR(
    RTCError::UnsupportedParameter()
    << "Attempted to set an unimplemented parameter."));
return;
```

Good:

```cpp
// Good: Explicit return with RTC_LOG_ERROR (no duplicate logging)
return RTC_LOG_ERROR(RTCError::InvalidState()
                     << "No transport assigned for mid=" << mid());

// Good: Return RTCError directly to callback without nesting RTC_LOG_ERROR
std::move(callback)(
    RTCError::UnsupportedParameter()
    << "Attempted to set an unimplemented parameter.");
return;
```
