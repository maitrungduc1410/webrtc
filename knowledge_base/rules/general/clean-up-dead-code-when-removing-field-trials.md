---
name: webrtc/clean-up-dead-code-when-removing-field-trials
description: When removing an expired field trial or feature toggle, delete all associated struct fields, dead branches, helper functions, obsolete tests, and deprecation TODOs
rubric: correctness
severity: should_fix
---

**Rule.** When deprecating or removing an expired field trial, feature flag, or
configuration toggle, remove all associated references across the codebase in
the same CL. This includes: (1) struct fields, member variables, dead
conditional branches, dedicated helper functions, and glue code gated by the
trial; (2) obsolete test cases, test fixtures, ScopedFieldTrials setup, and
deprecation TODO comments; and (3) the field trial entry in
`ACTIVE_FIELD_TRIALS` (`experiments/field_trials.py`). Do not leave unused state
variables, dead branches, no-op tests, or deferred TODO cleanups behind.

**Why.** Per WebRTC field trial guidelines (`g3doc/field-trials.md`), retiring a
field trial requires removing all references across the codebase. Leaving behind
unused struct fields, dead branches, or orphaned helper functions increases
maintenance burden and memory footprint. Retaining obsolete tests or no-op field
trial setups is misleading and creates dead test maintenance overhead.
Performing complete cleanup in the same CL prevents dead code accumulation and
ensures clear component control flow.

## Examples

Bad:

```cpp
// Bad: Leaving dead struct fields and conditional branches in production code:
state->channels = channels;
state->sample_rate_hz = sample_rate_hz;
state->smooth_energy_non_active_frames = 0.0f;

if (inst->avoid_noise_pumping_during_dtx && WebRtcOpus_GetUseDtx(inst) == 1 &&
    WebRtcOpus_IsHighEnergyRefreshDtxPacket(inst, frame, encoded)) {
  RefreshDtxPacket(inst, frame, encoded);
}

// Bad: Keeping obsolete field trial test cases and deprecation TODO comments:
// TODO(bugs.webrtc.org/7494): Remove when "WebRTC-Audio-GainController2" is deprecated.
TEST(AudioProcessingImplTest, CanDisableTsWithAgc2FieldTrialDisabled) {
  webrtc::test::ScopedFieldTrials field_trials(
      "WebRTC-Audio-GainController2/Disabled/");
  // Test modified to assert default behavior while retaining obsolete trial setup.
}
```

Good:

```cpp
// Good: Completely removing obsolete struct fields, dead branches, and helper functions:
state->channels = channels;
state->sample_rate_hz = sample_rate_hz;
// Removed smooth_energy_non_active_frames, avoid_noise_pumping_during_dtx,
// and associated dead helper functions.

// Good: Completely deleting obsolete field trial tests and deprecation TODOs in the same CL:
// (Removed obsolete TEST(AudioProcessingImplTest, CanDisableTsWithAgc2FieldTrialDisabled)
// and its deprecation TODO comment; removed trial from experiments/field_trials.py)
```
