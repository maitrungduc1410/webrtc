---
name: webrtc/annotate-sequence-checker-with-rtc-no-unique-address
description: When declaring SequenceChecker member variables in classes or structs, annotate them with RTC_NO_UNIQUE_ADDRESS to eliminate memory and alignment overhead in release builds
rubric: safety
severity: should_fix
---

**Rule.** When declaring `webrtc::SequenceChecker` or
`webrtc::SequenceChecker` (and other conditionally empty checker types)
member variables in class or struct declarations, annotate them with
`RTC_NO_UNIQUE_ADDRESS` and include `rtc_base/system/no_unique_address.h`. Do
not leave `SequenceChecker` members unannotated or use the raw
`[[no_unique_address]]` attribute directly.

**Why.** In non-DCHECK release builds (`RTC_DCHECK_IS_ON` disabled),
`SequenceChecker` evaluates to an empty struct (`SequenceCheckerDoNothing`).
Without `RTC_NO_UNIQUE_ADDRESS`, standard C++ object layout rules allocate at
least 1 byte plus alignment padding for empty member subobjects, unnecessarily
bloating the memory footprint of every class instance. `RTC_NO_UNIQUE_ADDRESS`
allows the compiler to optimize their size to zero bytes.

## Examples

Bad:

```cpp
#include "api/sequence_checker.h"

class PacketRouter {
 private:
  webrtc::SequenceChecker sequence_checker_;
  int count_ RTC_GUARDED_BY(sequence_checker_) = 0;
};
```

Good:

```cpp
#include "api/sequence_checker.h"
#include "rtc_base/system/no_unique_address.h"

class PacketRouter {
 private:
  RTC_NO_UNIQUE_ADDRESS webrtc::SequenceChecker sequence_checker_;
  int count_ RTC_GUARDED_BY(sequence_checker_) = 0;
};
```
