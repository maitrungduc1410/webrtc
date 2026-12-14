/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef API_VIDEO_CODECS_SCALABILITY_MODE_REFERENCE_STRUCTURE_CONTROLLER_FACTORY_H_
#define API_VIDEO_CODECS_SCALABILITY_MODE_REFERENCE_STRUCTURE_CONTROLLER_FACTORY_H_

#include <memory>

#include "api/video_codecs/reference_structure_controller.h"
#include "api/video_codecs/scalability_mode.h"
#include "rtc_base/system/rtc_export.h"

namespace webrtc {

// NOTE: This interface is for prototyping purposes only and may change without
// prior notice.

class RTC_EXPORT ScalabilityModeReferenceStructureControllerFactory final
    : public ReferenceStructureControllerFactory {
 public:
  explicit ScalabilityModeReferenceStructureControllerFactory(
      ScalabilityMode mode);
  ~ScalabilityModeReferenceStructureControllerFactory() override = default;

  [[nodiscard]] std::unique_ptr<ReferenceStructureController> Create(
      const PredictionConstraints& constraints) const override;

 private:
  const ScalabilityMode mode_;
};

}  // namespace webrtc

#endif  // API_VIDEO_CODECS_SCALABILITY_MODE_REFERENCE_STRUCTURE_CONTROLLER_FACTORY_H_
