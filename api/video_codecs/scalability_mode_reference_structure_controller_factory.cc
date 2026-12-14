/*
 *  Copyright (c) 2026 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "api/video_codecs/scalability_mode_reference_structure_controller_factory.h"

#include <memory>

#include "api/video_codecs/reference_structure_controller.h"
#include "api/video_codecs/scalability_mode.h"
#include "modules/video_coding/svc/scalable_video_controller_adapter.h"

namespace webrtc {

ScalabilityModeReferenceStructureControllerFactory::
    ScalabilityModeReferenceStructureControllerFactory(ScalabilityMode mode)
    : mode_(mode) {}

std::unique_ptr<ReferenceStructureController>
ScalabilityModeReferenceStructureControllerFactory::Create(
    const PredictionConstraints& constraints) const {
  return ScalableVideoControllerAdapter::Create(mode_, constraints);
}

}  // namespace webrtc
