---
name: webrtc/cache-clock-current-time-locally
description: Cache clock.CurrentTime() in a local variable instead of querying repeatedly within a function or when initializing fields for the same instant
rubric: correctness
severity: should_fix
---

**Rule.** When the current time is referenced multiple times within a function,
loop, packet callback, or object initialization (such as initializing multiple
fields representing the same instant like first and last receive times), query
the clock once and cache the resulting Timestamp or time value locally (e.g.,
`Timestamp now = env_.clock().CurrentTime();` or `clock_->CurrentTime()`). Avoid
redundant or consecutive calls to `CurrentTime()`, `TimeMillis()`, or other time
APIs within the same execution step.

**Why.** Repeated clock queries within the same function incur redundant
overhead and virtual function calls. In addition, time may advance between
sequential calls due to clock resolution or context switches, leading to subtle
inconsistency bugs or violating invariants (such as first <= last timestamps or
downstream expectations of equal timestamps for simultaneous events).

## Examples

Bad:

```cpp
// Redundant queries across function operations:
if (NextFeedbackTime() <= env_.clock().CurrentTime()) {
  SendFeedback(env_.clock().CurrentTime());
  last_feedback_time_ = env_.clock().CurrentTime();
}

// Repeated calls when initializing fields for the same instant:
receiver_->ManageFrame(std::make_unique<RtpFrameObject>(
    /*first_seq_num=*/seq,
    /*last_seq_num=*/seq,
    /*first_packet_received_time=*/clock_->CurrentTime(),
    /*last_packet_received_time=*/clock_->CurrentTime()));
```

Good:

```cpp
// Query once and cache locally:
Timestamp now = env_.clock().CurrentTime();
if (NextFeedbackTime() <= now) {
  SendFeedback(now);
  last_feedback_time_ = now;
}

// Reuse sampled timestamp across fields for the same instant:
Timestamp receive_time = clock_->CurrentTime();
receiver_->ManageFrame(std::make_unique<RtpFrameObject>(
    /*first_seq_num=*/seq,
    /*last_seq_num=*/seq,
    /*first_packet_received_time=*/receive_time,
    /*last_packet_received_time=*/receive_time));
```
