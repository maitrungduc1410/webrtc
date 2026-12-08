---
name: webrtc/use-wraparound-helpers-for-rtp-timestamps-and-sequence-numbers
description: When comparing or computing differences between modular RTP timestamps or sequence numbers (16/32-bit or 24-bit), use wraparound helpers like IsNewerTimestamp or explicit modulo bitmasking
rubric: correctness
severity: should_fix
---

**Rule.** When comparing, ordering, or measuring intervals between modular
unsigned values such as RTP timestamps (32-bit) or sequence numbers (16-bit),
use wraparound-aware helper functions (such as IsNewerTimestamp,
IsNewerSequenceNumber, AheadOf, AheadOrAt, ForwardDiff, ReverseDiff, or MinDiff)
instead of direct arithmetic subtraction or relational comparison operators (<,
>, <=, >=). When checking interval thresholds, pass the expected future
threshold timestamp directly into IsNewerTimestamp(current, previous + delta).
Additionally, when computing differences between timestamps or sequence numbers
with non-standard bit widths (such as 24-bit RTP absolute send time stored in
uint32_t), reduce the subtraction modulo the wrap-around period (e.g., %
kWrapAroundPeriod) or apply the appropriate bitmask (e.g., & 0x00FFFFFF) rather
than raw unmasked subtraction.

**Why.** RTP timestamps, sequence numbers, and header extensions wrap around
during active media streams. Direct arithmetic subtraction (e.g., timestamp -
last_timestamp >= delta) and relational comparisons break across unsigned
integer wraparound boundaries, leading to stalled packet processing, dropped
frames, or incorrect sampling intervals. Furthermore, for non-standard bit
widths like 24-bit absolute send times stored in uint32_t, raw subtraction
causes 32-bit integer underflow (~0xFFFFFFFF) across the 2^24 wrap-around
boundary unless explicitly masked or reduced modulo the custom period.

## Examples

Bad:

```cpp
// Variant 1: Direct subtraction or relational comparison on 32-bit RTP timestamps.
bool FrameSampler::ShouldBeSampled(const VideoFrame& frame) {
  if (!last_rtp_timestamp_sampled_.has_value() ||
      (frame.rtp_timestamp() - *last_rtp_timestamp_sampled_ >= 90'000)) {
    last_rtp_timestamp_sampled_ = frame.rtp_timestamp();
    return true;
  }
  return false;
}

// Variant 2: Raw unmasked subtraction on 24-bit absolute send time stored in uint32_t.
uint32_t delta = new_sendtime - previous_sendtime;
```

Good:

```cpp
// Variant 1: Uses AheadOrAt to handle 32-bit modular wraparound with inclusive semantics.
constexpr uint32_t kTimestampDifference = 90'000;
bool FrameSampler::ShouldBeSampled(const VideoFrame& frame) {
  if (!last_rtp_timestamp_sampled_.has_value() ||
      AheadOrAt(frame.rtp_timestamp(),
                *last_rtp_timestamp_sampled_ + kTimestampDifference)) {
    last_rtp_timestamp_sampled_ = frame.rtp_timestamp();
    return true;
  }
  return false;
}

// Variant 2: Use ForwardDiff from rtc_base/numerics/mod_ops.h for 24-bit forward elapsed time.
uint32_t delta = ForwardDiff<uint32_t, 1 << 24>(previous_sendtime, new_sendtime);
```
