---
name: webrtc/avoid-fixed-or-deprecated-field-trial-parameters
description: When defining field trial parsers, StructParametersParser keys, or configuration override structs, omit fixed, hard-coded, internal optimization, or deprecated settings and expose only active experiment knobs
rubric: design
severity: should_fix
---

**Rule.** Do not add field trial parameters, StructParametersParser keys,
FieldTrialParameter instances, or configuration override fields for settings
that are fixed, hard-coded, internal optimizations, or deprecated and unused.
Enable internal optimizations directly in code, and scope field trial parsers
and override structs strictly to parameters actively being tuned or evaluated in
runtime A/B experiments.

**Why.** Field trials are intended for limited-time A/B testing of behavioral
changes and tuning algorithmic parameters, not for persistent or hard-coded
configuration. Exposing fixed settings, internal optimizations, or deprecated
and dead fields creates maintenance overhead, adds unnecessary runtime parsing,
bloats configuration structs, and misleads users or operators into expecting
active runtime configurability.

## Examples

Bad:

```cpp
// Bad: Exposing internal optimization and deprecated/unused fields in StructParametersParser.
StructParametersParser::Create(
    "enable_muted_state", &config.enable_muted_state,
    "enable_rtx_handling", &config.enable_rtx_handling,
    "max_delay_ms", &config.max_delay_ms)
    ->Parse(env.field_trials().Lookup("WebRTC-VoIP-NetEqConfig"));

// Bad: Parsing fixed or hard-coded parameters alongside active experiment knobs.
FieldTrialConstrained<int> vad_reset_period_ms(
    "vad_reset_period_ms", kDefaultAdaptiveDigitalConfig.vad_reset_period_ms, 0, std::nullopt);
ParseFieldTrial({&headroom_db, &max_gain_db, &vad_reset_period_ms}, field_trial_name);
```

Good:

```cpp
// Good: Enable internal optimization directly and omit deprecated fields from the parser.
config.enable_muted_state = true;
StructParametersParser::Create(
    "max_delay_ms", &config.max_delay_ms)
    ->Parse(env.field_trials().Lookup("WebRTC-VoIP-NetEqConfig"));

// Good: Define an override struct containing strictly active experiment parameters.
struct AdaptiveDigitalConfig {
  float headroom_db;
  float max_gain_db;
};
ParseFieldTrial({&headroom_db, &max_gain_db}, field_trial_name);
```
