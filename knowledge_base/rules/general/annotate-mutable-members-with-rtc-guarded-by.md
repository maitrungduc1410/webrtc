---
name: webrtc/annotate-mutable-members-with-rtc-guarded-by
description: Annotate mutable and pointer member variables with RTC_GUARDED_BY or RTC_PT_GUARDED_BY using consistent syntax, and document pending refactoring with TODOs
rubric: safety
severity: should_fix
---

**Rule.** Annotate non-const and mutable class member variables protected by a
synchronization primitive (such as webrtc::Mutex), sequence checker (such as
webrtc::SequenceChecker or RaceChecker), thread (webrtc::Thread*),
or TaskQueueBase with RTC_GUARDED_BY(...) to enable Clang thread-safety static
analysis. Use RTC_PT_GUARDED_BY(...) for pointer or smart-pointer member
variables (including T* const pointers) when protecting access to the pointed-to
object rather than the pointer variable itself. Maintain consistent syntax for
guard expressions across member declarations within the same class (for example,
avoid mixing RTC_GUARDED_BY(task_queue_) and RTC_GUARDED_BY(*task_queue_)).
Annotate thread-affine methods with RTC_RUN_ON(...) and verify execution context
in method and accessor bodies using RTC_DCHECK_RUN_ON(...). Non-pointer const
member variables fixed at construction do not require annotations. When
incrementally refactoring classes where annotations or runtime assertions cannot
yet be applied due to remaining cross-thread accesses, add an explicit
TODO(bugs.webrtc.org/...) documenting the intended guard and citing a tracking issue.

**Why.** Clang thread-safety annotations enable compile-time static analysis to
verify lock acquisition and thread/sequence affinity, catching data races,
unprotected field accesses, and sequence violations at build time. Using
RTC_PT_GUARDED_BY on const or smart pointers ensures the compiler verifies
synchronization when dereferencing the pointed-to object rather than checking
the immutable pointer storage. Maintaining consistent guard expression syntax
eliminates visual confusion and avoids falsely implying differing
synchronization semantics across fields. RTC_DCHECK_RUN_ON verifies thread
affinity at debug runtime. Explicitly documenting pending thread guards with
tracking TODOs prevents concurrency invariants from being lost during
multi-phase refactoring.

## Examples

Bad:

```cpp
class VideoStreamReceiver {
 public:
  void OnFrame(VideoFrame frame) {
    queue_.push_back(std::move(frame));
  }
  ChannelInterface* channel() const { return channel_.get(); }

 private:
  RTC_NO_UNIQUE_ADDRESS SequenceChecker sequence_checker_;
  std::vector<VideoFrame> queue_;  // Missing RTC_GUARDED_BY

  Mutex mutex_;
  std::optional<FrameType> last_frame_type_;
  RtcpRttStats* const rtt_stats_ RTC_GUARDED_BY(mutex_);  // Should be RTC_PT_GUARDED_BY

  // Inconsistent guard syntax across members:
  TaskQueueBase* task_queue_;
  EventHistory config_history_ RTC_GUARDED_BY(task_queue_);
  EventStats stats_ RTC_GUARDED_BY(*task_queue_);

  // Cross-thread access is being refactored, but intended guard is undocumented:
  uint32_t ssrc_ = 0;
  std::unique_ptr<ChannelInterface> channel_;
};
```

Good:

```cpp
class VideoStreamReceiver {
 public:
  void OnFrame(VideoFrame frame) {
    RTC_DCHECK_RUN_ON(&sequence_checker_);
    queue_.push_back(std::move(frame));
  }
  ChannelInterface* channel() {
    RTC_DCHECK_RUN_ON(&sequence_checker_);
    return channel_.get();
  }

 private:
  RTC_NO_UNIQUE_ADDRESS SequenceChecker sequence_checker_;
  std::vector<VideoFrame> queue_ RTC_GUARDED_BY(sequence_checker_);

  Mutex mutex_;
  std::optional<FrameType> last_frame_type_ RTC_GUARDED_BY(mutex_);
  RtcpRttStats* const rtt_stats_ RTC_PT_GUARDED_BY(mutex_);

  // Consistent guard syntax:
  TaskQueueBase* task_queue_;
  EventHistory config_history_ RTC_GUARDED_BY(task_queue_);
  EventStats stats_ RTC_GUARDED_BY(task_queue_);

  // TODO(bugs.webrtc.org/12345): Apply RTC_GUARDED_BY(sequence_checker_) once cross-thread access is removed.
  uint32_t ssrc_ = 0;
  std::unique_ptr<ChannelInterface> channel_ RTC_GUARDED_BY(sequence_checker_);
};
```
