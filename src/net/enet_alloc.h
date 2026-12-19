#pragma once
// ============================================================================
// Global ENet Custom Allocator — Backed by SegregatedSlabAllocator
// ============================================================================
// Uses std::call_once so concurrent NetServer + NetClient startup (e.g., in
// integration tests and load_gen) initializes ENet's global callbacks table
// exactly once with zero ThreadSanitizer races.
// ============================================================================

#include "core/slab_allocator.h"

namespace maze::net {

/// Initialize ENet with thread-safe slab callbacks (idempotent, TSan-safe).
bool enet_slab_init() noexcept;

/// Access global ENet slab allocator telemetry.
core::AllocatorStats enet_slab_stats() noexcept;

} // namespace maze::net
