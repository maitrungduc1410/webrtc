---
name: webrtc/gate-risky-behavior-behind-field-trial
description: When introducing risky production rollout changes (such as algorithmic heuristics, fallback changes, or timing behavior), consider gating behind a kill-switch field trial
rubric: design
severity: nit
---

**Rule.** When introducing risky production rollout changes (such as new algorithmic
heuristics, congestion-control/pacing timing changes, or fallback behavior
alterations), gate the new logic behind a field trial flag or kill-switch
(e.g., `env_.field_trials().IsEnabled(...)`, `!IsDisabled(...)`, or
`FieldTrialFlag("Disabled")`). Where active experimentation is planned,
parameterize knobs via `StructParametersParser` or `FieldTrialParameter` with
safe defaults. Ensure field trials default
to safe baseline behavior, support remote kill-switching, and are registered in
`experiments/field_trials.py`.

**Why.** Modifying heuristics, timestamp sources, state transitions, fallback
logic, or tuning constants without field trials risks regressions and prevents
remote optimization in production. Guarding behavioral changes behind field
trial flags and exposing heuristic parameters via `StructParametersParser` or
`FieldTrialParameter` enables safe canary rollouts, remote A/B testing across
diverse network environments, and instant production kill-switching without
requiring emergency binary releases.

## Examples

Bad:

```cpp
// Variant 1: Modifying cadence or legacy fallback without a field trial flag or kill-switch
void FrameCadenceAdapterImpl::OnFrameOnMainQueue(Timestamp post_time,
                                                 bool queue_overload,
                                                 const VideoFrame& frame) {
  RTC_DCHECK_RUN_ON(queue_);
  current_adapter_mode_->UpdateFrameRate(
      Timestamp::Micros(frame.timestamp_us()));
}

// Variant 2: Hardcoding algorithmic heuristic constants instead of field trial parameters
void NackTracker::UpdatePacketLossRate(int packets_lost) {
  constexpr double alpha = 0.004;  // Hardcoded smoothing factor cannot be tuned remotely.
  packet_loss_rate_ = (1.0 - alpha) * packet_loss_rate_;
}
```

Good:

```cpp
// Variant 1: Gated behind a field trial flag/kill-switch (registered in experiments/field_trials.py)
Timestamp update_frame_rate_timestamp =
    use_video_frame_timestamp_ ? *last_incoming_frame_timestamp_ : post_time;
UpdateFrameRate(update_frame_rate_timestamp);

// Variant 2: Configurable heuristic parameters parsed via StructParametersParser or FieldTrialParameter
struct Config {
  double packet_loss_forget_factor = 0.996;
  int ms_per_loss_percent = 20;
};
auto parser = StructParametersParser::Create(
    "packet_loss_forget_factor", &config_.packet_loss_forget_factor,
    "ms_per_loss_percent", &config_.ms_per_loss_percent);
parser->Parse(field_trials.Lookup("WebRTC-NackTrackerConfig"));
```
