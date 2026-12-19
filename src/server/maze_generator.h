#pragma once
// ============================================================================
// Maze Generator — Iterative Randomized DFS + Loop Braiding
// ============================================================================
// Generates a flat uint8_t cell grid (0 = walkable path, non-zero = wall).
// After carving a perfect maze via iterative DFS, a configurable fraction of
// dead ends are braided open to create loops and flanking routes for
// multiplayer racing.
// ============================================================================

#include <cstdint>
#include <random>
#include <vector>

namespace maze::server {

enum Wall : uint8_t {
    WALL_OPEN = 0x00,
    WALL_ALL  = 0x0F,
};

class MazeGenerator {
public:
    /// Generate a maze grid (even dimensions are rounded up to the next odd).
    static std::vector<uint8_t> generate(int width, int height,
                                         uint32_t seed = 0,
                                         double braid_chance = 0.35);

    /// Check if target cell is inside bounds and walkable.
    static bool is_walkable(const std::vector<uint8_t>& maze, int width, int x, int y) noexcept;

private:
    static void carve(std::vector<uint8_t>& maze, std::vector<bool>& visited,
                      int width, int height, int x, int y, std::mt19937& rng);

    static void braid_loops(std::vector<uint8_t>& maze, int width, int height,
                            std::mt19937& rng, double braid_chance);

    static int idx(int x, int y, int width) noexcept { return y * width + x; }
};

} // namespace maze::server
