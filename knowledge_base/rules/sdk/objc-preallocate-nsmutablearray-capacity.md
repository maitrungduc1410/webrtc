---
name: webrtc/objc-preallocate-nsmutablearray-capacity
description: 'Preallocate NSMutableArray with arrayWithCapacity: when populating from a known-size collection, but use [NSMutableArray array] when elements are conditionally filtered'
rubric: readability
severity: nit
---

**Rule.** When constructing and populating an NSMutableArray in
Objective-C/Objective-C++:
1. If populating 1:1 from a source collection whose element count is known upfront (such as a std::vector, webrtc::ArrayView, or NSArray), initialize with [NSMutableArray arrayWithCapacity:count] (or initWithCapacity:) instead of bare [[NSMutableArray alloc] init] or [NSMutableArray array].
2. If elements are conditionally filtered or the exact final count is unknown, initialize with [NSMutableArray array] rather than over-allocating with [NSMutableArray arrayWithCapacity:] based on unfiltered candidate collection size.

**Why.** Preallocating an NSMutableArray with arrayWithCapacity: when the count
is known upfront avoids redundant backing store reallocations and copies as
elements are appended. Conversely, passing an unfiltered candidate collection
count when elements are conditionally skipped wastes heap memory and
misleadingly implies a 1:1 population.

## Examples

Bad:

```cpp
// Anti-pattern 1: Unhinted allocation for 1:1 mapping from known-size collection
NSMutableArray *headerExtensions = [[NSMutableArray alloc] init];
for (const auto &headerExtension : nativeHeaderExtensions) {
  [headerExtensions addObject:[[RTC_OBJC_TYPE(RTCRtpHeaderExtensionCapability) alloc]
                                  initWithNativeRtpHeaderExtensionCapability:headerExtension]];
}

// Anti-pattern 2: Preallocating candidate size when elements are conditionally filtered
NSMutableArray<NSString *> *modes =
    [NSMutableArray arrayWithCapacity:std::size(webrtc::kAllScalabilityModes)];
for (webrtc::ScalabilityMode mode : webrtc::kAllScalabilityModes) {
  if (webrtc::VP9Encoder::SupportsScalabilityMode(mode)) {
    [modes addObject:[NSString stringForAbslStringView:webrtc::ScalabilityModeToString(mode)]];
  }
}
```

Good:

```cpp
// Correct 1: Preallocate exact known size for 1:1 mapping
NSMutableArray *headerExtensions =
    [NSMutableArray arrayWithCapacity:nativeHeaderExtensions.size()];
for (const auto &headerExtension : nativeHeaderExtensions) {
  [headerExtensions addObject:[[RTC_OBJC_TYPE(RTCRtpHeaderExtensionCapability) alloc]
                                  initWithNativeRtpHeaderExtensionCapability:headerExtension]];
}

// Correct 2: Use unhinted array when element count is filtered or dynamic
NSMutableArray<NSString *> *modes = [NSMutableArray array];
for (webrtc::ScalabilityMode mode : webrtc::kAllScalabilityModes) {
  if (webrtc::VP9Encoder::SupportsScalabilityMode(mode)) {
    [modes addObject:[NSString stringForAbslStringView:webrtc::ScalabilityModeToString(mode)]];
  }
}
```
