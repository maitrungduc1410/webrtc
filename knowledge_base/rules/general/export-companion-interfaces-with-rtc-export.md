---
name: webrtc/export-companion-interfaces-with-rtc-export
description: When annotating classes or functions with RTC_EXPORT, export companion observer interfaces and public utilities, but do not annotate internal or private classes
rubric: readability
severity: should_fix
---

**Rule.** Annotate public API classes, companion listener/observer interfaces,
and public utility functions declared in public headers with RTC_EXPORT for
shared library builds. Do not annotate internal, private, or deprecated
implementation classes with RTC_EXPORT, and remove both the macro and its
#include "rtc_base/system/rtc_export.h" when symbols are internal.

**Why.** In shared library and component builds, unexported companion types or
functions cause unresolved symbol and missing vtable linker errors for external
consumers. Conversely, annotating internal or private classes with RTC_EXPORT
unnecessarily expands the exported symbol surface, creates build coupling, and
misleads consumers about public API availability.

## Examples

Bad:

```cpp
// 1. Missing RTC_EXPORT on companion interface in public header:
class ResourceListener {
 public:
  virtual ~ResourceListener() = default;
};
class RTC_EXPORT Resource {};

// 2. Unnecessary RTC_EXPORT on internal or private class:
#include "rtc_base/system/rtc_export.h"

namespace webrtc {
class RTC_EXPORT InternalFieldTrials : public FieldTrialsRegistry {
 private:
  std::string GetValue(absl::string_view key) const override;
};
}
```

Good:

```cpp
// 1. Companion interface exported alongside public class:
class RTC_EXPORT ResourceListener {
 public:
  virtual ~ResourceListener() = default;
};
class RTC_EXPORT Resource {};

// 2. Internal or private class declared without RTC_EXPORT or its header:
namespace webrtc {
class InternalFieldTrials : public FieldTrialsRegistry {
 private:
  std::string GetValue(absl::string_view key) const override;
};
}
```
