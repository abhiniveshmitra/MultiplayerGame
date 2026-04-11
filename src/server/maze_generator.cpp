#include "maze_generator.h"
#include <algorithm>
#include <array>
#include <numeric>
#include <stack>

namespace maze::server {

std::vector<uint8_t> MazeGenerator::generate(int width, int height, uint32_t seed) {
    // Ensure odd dimensions for proper maze structure
    if (width % 2 == 0) width++;
    if (height % 2 == 0) height++;

    std::vector<uint8_t> maze(width * height, WALL_ALL);
    std::vector<bool> visited(width * height, false);

    std::mt19937 rng(seed ? seed : std::random_device{}());

    // Start from (1, 1)
    carve(maze, visited, width, height, 1, 1, rng);

    return maze;
}

void MazeGenerator::carve(std::vector<uint8_t>& maze, std::vector<bool>& visited,
                           int width, int height, int x, int y, std::mt19937& rng) {
    // Iterative DFS with explicit stack (avoids stack overflow on large mazes)
    struct Frame {
        int x, y;
        int dir_idx;
        std::array<int, 4> dirs;
    };

    std::stack<Frame> stack;

    // Direction offsets: N, S, E, W (step of 2 to skip wall cells)
    constexpr int dx[] = {0, 0, 2, -2};
    constexpr int dy[] = {-2, 2, 0, 0};
    // Opposite wall bits
    constexpr uint8_t remove_wall[] = {WALL_NORTH, WALL_SOUTH, WALL_EAST, WALL_WEST};
    constexpr uint8_t remove_opposite[] = {WALL_SOUTH, WALL_NORTH, WALL_WEST, WALL_EAST};

    visited[idx(x, y, width)] = true;
    // Remove all walls from starting cell (mark as open)
    maze[idx(x, y, width)] = 0;

    Frame start;
    start.x = x;
    start.y = y;
    start.dir_idx = 0;
    start.dirs = {0, 1, 2, 3};
    std::shuffle(start.dirs.begin(), start.dirs.end(), rng);
    stack.push(start);

    while (!stack.empty()) {
        Frame& f = stack.top();

        bool found = false;
        while (f.dir_idx < 4) {
            int d = f.dirs[f.dir_idx];
            f.dir_idx++;

            int nx = f.x + dx[d];
            int ny = f.y + dy[d];

            // Check bounds (cells are at odd coordinates: 1, 3, 5, ...)
            if (nx < 1 || nx >= width - 1 || ny < 1 || ny >= height - 1) continue;
            if (visited[idx(nx, ny, width)]) continue;

            visited[idx(nx, ny, width)] = true;

            // Remove wall between current and neighbor
            maze[idx(f.x, f.y, width)] &= ~remove_wall[d];
            maze[idx(nx, ny, width)] &= ~remove_opposite[d];
            maze[idx(nx, ny, width)] = 0;  // Open the destination cell

            // Also clear the wall cell in between
            int wx = f.x + dx[d] / 2;
            int wy = f.y + dy[d] / 2;
            maze[idx(wx, wy, width)] = 0;

            Frame next;
            next.x = nx;
            next.y = ny;
            next.dir_idx = 0;
            next.dirs = {0, 1, 2, 3};
            std::shuffle(next.dirs.begin(), next.dirs.end(), rng);
            stack.push(next);

            found = true;
            break;
        }

        if (!found) {
            stack.pop();
        }
    }
}

bool MazeGenerator::can_move(const std::vector<uint8_t>& maze, int width,
                              int from_x, int from_y, int to_x, int to_y) {
    (void)from_x;
    (void)from_y;
    // Check bounds
    int height = static_cast<int>(maze.size()) / width;
    if (to_x < 0 || to_x >= width || to_y < 0 || to_y >= height) return false;

    // Target cell must be open (wall value == 0 means passable)
    return maze[idx(to_x, to_y, width)] == 0;
}

uint8_t MazeGenerator::get_walls(const std::vector<uint8_t>& maze, int width, int x, int y) {
    return maze[idx(x, y, width)];
}

} // namespace maze::server
