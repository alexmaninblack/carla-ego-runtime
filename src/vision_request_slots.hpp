#pragma once

#include <cstddef>

namespace carla_ego_runtime {

enum class VisionRequestKind { None, Context, Assessment };

// Used only on the Gateway event loop, after selected-peer authorization.
// A slot belongs to its session until the response or cancellation completes.
class VisionRequestSlots {
public:
  constexpr bool Acquire(VisionRequestKind request) {
    auto *slot = Slot(request);
    if (!slot || *slot) return false;
    *slot = true;
    return true;
  }

  constexpr void Release(VisionRequestKind request) {
    if (auto *slot = Slot(request)) *slot = false;
  }

  constexpr std::size_t Count() const { return context_ + assessment_; }

private:
  constexpr bool *Slot(VisionRequestKind request) {
    switch (request) {
    case VisionRequestKind::Context: return &context_;
    case VisionRequestKind::Assessment: return &assessment_;
    case VisionRequestKind::None: return nullptr;
    }
    return nullptr;
  }

  bool context_ = false;
  bool assessment_ = false;
};

} // namespace carla_ego_runtime
