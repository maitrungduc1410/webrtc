---
name: webrtc/build-gn/avoid-duplicate-gn-list-entries
description: When declaring GN build targets, avoid duplicate list entries in deps or sources, and ensure source files are owned by a single target
rubric: correctness
severity: should_fix
---

**Rule.** In GN build files (`BUILD.gn` and `*.gni`), do not include duplicate
entries within list declarations such as `deps`, `public_deps`, `data_deps`, or
`sources`. Additionally, ensure each source file (`.cc`, `.java`, `.mm`, etc.)
is owned by exactly one target: do not duplicate source files across sibling
library, source-set, or architecture-specific targets. Instead, have other
targets depend on the owning target via `deps` or `public_deps` when sharing
code.

**Why.** Duplicate entries within dependency or source lists create clutter,
merge conflicts, and review noise. Duplicating source files across multiple
targets causes redundant compilation, potential duplicate symbol or ODR
conflicts, ambiguous dependency graphs, and risks compiling sources under
unintended architecture-specific compiler flags.

## Examples

Bad:

```gn
# Bad: duplicate dependency in list
rtc_library("logging") {
  sources = [ "log_sink.cc" ]
  deps = [
    "//third_party/abseil-cpp/absl/strings",
    "//third_party/abseil-cpp/absl/strings",
  ]
}

# Bad: duplicate source files across targets
rtc_android_library("peerconnection_java") {
  sources = [ "api/org/webrtc/NetworkMonitor.java" ]
}
rtc_android_library("network_monitor_java") {
  sources = [ "api/org/webrtc/NetworkMonitor.java" ]
}
```

Good:

```gn
# Good: deduplicated list entries
rtc_library("logging") {
  sources = [ "log_sink.cc" ]
  deps = [
    "//third_party/abseil-cpp/absl/strings",
  ]
}

# Good: single source ownership with target dependency
rtc_android_library("peerconnection_java") {
  sources = [ "api/org/webrtc/PeerConnection.java" ]
  deps = [ ":network_monitor_java" ]
}
rtc_android_library("network_monitor_java") {
  sources = [ "api/org/webrtc/NetworkMonitor.java" ]
}
```
