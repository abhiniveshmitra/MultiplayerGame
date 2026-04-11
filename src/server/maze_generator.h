#pragma once
// ============================================================================
// Maze Generator — Randomized DFS
// ============================================================================
// Generates a perfect maze using randomized depth-first search (recursive
// backtracker). The maze is stored as a compact wall bitmask array.
// ============================================================================

#include <vector>
#include <cstdint>
#include <random>

namespace maze::server {

/// Wall bitmask — each cell has 4 bits indicating which walls are present.
enum Wall : uint8_t {
    WALL_NORTH = 0x01,
    WALL_SOUTH = 0x02,
    WALL_EAST  = 0x04,
    WALL_WEST  = 0x08,
    WALL_ALL   = 0x0F
};

class MazeGenerator {
public:
    /// Generate a maze of given dimensions.
    /// Width and height should be odd numbers for proper wall placement.
    /// Returns wall data as a flat vector of uint8_t (one byte per cell).
    static std::vector<uint8_t> generate(int width, int height, uint32_t seed = 0);

    /// Check if a position is walkable (no wall blocking movement from src to dst).
    static bool can_move(const std::vector<uint8_t>& maze, int width,
                         int from_x, int from_y, int to_x, int to_y);

    /// Get wall bitmask at position.
    static uint8_t get_walls(const std::vector<uint8_t>& maze, int width, int x, int y);

private:
    static void carve(std::vector<uint8_t>& maze, std::vector<bool>& visited,
                      int width, int height, int x, int y, std::mt19937& rng);

    static int idx(int x, int y, int width) { return y * width + x; }
};

} // namespace maze::server
