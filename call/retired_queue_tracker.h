/*
 *  Copyright 2026 The WebRTC Project Authors. All rights reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#ifndef CALL_RETIRED_QUEUE_TRACKER_H_
#define CALL_RETIRED_QUEUE_TRACKER_H_

#include <cstdint>
#include <optional>
#include <set>
#include <utility>

#include "rtc_base/checks.h"

namespace webrtc {

// Tracks queues that are draining. Retiring is included in Drained only after
// every queue that was retiring when it was taken has finished, regardless of
// finish order.
class RetiredQueueTracker {
 public:
  // Opaque identifier for a retired queue (usable as a map key).
  class QueueId {
   public:
    bool operator==(const QueueId& other) const = default;

    template <typename H>
    friend H AbslHashValue(H h, const QueueId& id) {
      return H::combine(std::move(h), id.value_);
    }

   private:
    friend class RetiredQueueTracker;
    explicit QueueId(uint64_t value) : value_(value) {}
    uint64_t value_;
  };

  // Represents the set of queues that were retiring when taken.
  class Retiring {
   private:
    friend class RetiredQueueTracker;
    friend class Drained;
    explicit Retiring(uint64_t newest_id) : newest_id_(newest_id) {}
    uint64_t newest_id_;
  };

  // Represents the contiguous prefix of queue IDs that have finished draining
  // (0 if the first queue has not finished yet).
  class Drained {
   public:
    bool Includes(const Retiring& retiring) const {
      return drained_up_to_ >= retiring.newest_id_;
    }

   private:
    friend class RetiredQueueTracker;
    explicit Drained(uint64_t drained_up_to) : drained_up_to_(drained_up_to) {}
    uint64_t drained_up_to_;
  };

  // Records that a retired queue has begun draining and returns its opaque ID.
  QueueId BeginDraining() {
    const uint64_t id = next_id_++;
    retiring_ids_.insert(id);
    return QueueId(id);
  }

  // Marks the retired queue identified by `id` as drained. `id` must be an
  // active ID returned by `BeginDraining()`.
  void EndDraining(QueueId id) {
    const bool erased = retiring_ids_.erase(id.value_) == 1;
    RTC_DCHECK(erased);
  }

  // Returns the queues drained so far across all retired queues.
  Drained DrainedSoFar() const {
    return Drained(retiring_ids_.empty() ? next_id_ - 1
                                         : *retiring_ids_.begin() - 1);
  }

  // Returns the set of queues currently retiring, or nullopt if none are.
  std::optional<Retiring> CurrentlyRetiring() const {
    if (retiring_ids_.empty()) {
      return std::nullopt;
    }
    return Retiring(*retiring_ids_.rbegin());
  }

 private:
  uint64_t next_id_ = 1;
  // IDs of queues that are still draining, ordered so that the oldest one is
  // first.
  std::set<uint64_t> retiring_ids_;
};

}  // namespace webrtc

#endif  // CALL_RETIRED_QUEUE_TRACKER_H_
