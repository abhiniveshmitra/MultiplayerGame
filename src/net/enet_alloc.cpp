#include "enet_alloc.h"

#include <cstdlib>
#include <mutex>

#include <enet/enet.h>

namespace maze::net {

namespace {

core::SegregatedSlabAllocator& global_slab() noexcept {
    static core::SegregatedSlabAllocator slab;
    return slab;
}

void* ENET_CALLBACK slab_malloc(std::size_t size) {
    return global_slab().allocate(size);
}

void ENET_CALLBACK slab_free(void* memory) {
    global_slab().deallocate(memory);
}

void ENET_CALLBACK slab_no_memory() {
    std::abort();
}

std::once_flag g_init_flag;
int g_first_init_result = -1;

} // namespace

bool enet_slab_init() noexcept {
    std::call_once(g_init_flag, [] {
        // Ensure slab singleton is constructed before ENet callbacks fire.
        (void)global_slab();
        const ENetCallbacks cbs = {slab_malloc, slab_free, slab_no_memory};
        g_first_init_result = enet_initialize_with_callbacks(ENET_VERSION, &cbs);
    });
    if (g_first_init_result != 0) {
        return false;
    }
    // Balance refcount for every caller (each destructor calls enet_deinitialize()).
    return enet_initialize() == 0;
}

core::AllocatorStats enet_slab_stats() noexcept {
    return global_slab().stats();
}

} // namespace maze::net
