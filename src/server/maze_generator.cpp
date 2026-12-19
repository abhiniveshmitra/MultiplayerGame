#include "maze_generator.h"

#include <algorithm>
#include <array>
#include <stack>

namespace maze::server {

std::vector<uint8_t> MazeGenerator::generate(int width, int height,
                                             uint32_t seed,
                                             double braid_chance) {
    if (width < 5) width = 5;
    if (height < 5) height = 5;
    if (width % 2 == 0) ++width;
    if (height % 2 == 0) ++height;

    std::vector<uint8_t> maze(static_cast<std::size_t>(width * height), WALL_ALL);
    std::vector<bool> visited(static_cast<std::size_t>(width * height), false);
    std::mt19937 rng(seed ? seed : std::random_device{}());

    carve(maze, visited, width, height, 1, 1, rng);
    if (braid_chance > 0.0) {
        braid_loops(maze, width, height, rng, braid_chance);
    }

    return maze;
}

void MazeGenerator::carve(std::vector<uint8_t>& maze, std::vector<bool>& visited,
                          int width, int height, int x, int y, std::mt19937& rng) {
    struct Frame {
        int x;
        int y;
        int dir_idx;
        std::array<int, 4> dirs;
    };

    constexpr int dx[] = {0, 0, 2, -2};
    constexpr int dy[] = {-2, 2, 0, 0};

    std::stack<Frame> stack;
    visited[idx(x, y, width)] = true;
    maze[idx(x, y, width)] = WALL_OPEN;

    Frame start{x, y, 0, {0, 1, 2, 3}};
    std::shuffle(start.dirs.begin(), start.dirs.end(), rng);
    stack.push(start);

    while (!stack.empty()) {
        Frame& f = stack.top();
        bool found = false;

        while (f.dir_idx < 4) {
            const int d = f.dirs[f.dir_idx++];
            const int nx = f.x + dx[d];
            const int ny = f.y + dy[d];

            if (nx < 1 || nx >= width - 1 || ny < 1 || ny >= height - 1) continue;
            if (visited[idx(nx, ny, width)]) continue;

            visited[idx(nx, ny, width)] = true;
            maze[idx(nx, ny, width)] = WALL_OPEN;
            maze[idx(f.x + dx[d] / 2, f.y + dy[d] / 2, width)] = WALL_OPEN;

            Frame next{nx, ny, 0, {0, 1, 2, 3}};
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

void MazeGenerator::braid_loops(std::vector<uint8_t>& maze, int width, int height,
                                std::mt19937& rng, double braid_chance) {
    constexpr int dx[] = {0, 0, 1, -1};
    constexpr int dy[] = {-1, 1, 0, 0};
    std::uniform_real_distribution<double> prob(0.0, 1.0);

    for (int y = 1; y < height - 1; y += 2) {
        for (int x = 1; x < width - 1; x += 2) {
            if (maze[idx(x, y, width)] != WALL_OPEN) continue;

            int open_neighbors = 0;
            std::array<int, 4> candidates{};
            int cand_count = 0;

            for (int d = 0; d < 4; ++d) {
                const int wx = x + dx[d];
                const int wy = y + dy[d];
                const int tx = x + 2 * dx[d];
                const int ty = y + 2 * dy[d];
                if (maze[idx(wx, wy, width)] == WALL_OPEN) {
                    ++open_neighbors;
                } else if (tx >= 1 && tx < width - 1 && ty >= 1 && ty < height - 1 &&
                           maze[idx(tx, ty, width)] == WALL_OPEN) {
                    candidates[cand_count++] = d;
                }
            }

            if (open_neighbors == 1 && cand_count > 0 && prob(rng) < braid_chance) {
                std::uniform_int_distribution<int> pick(0, cand_count - 1);
                const int d = candidates[pick(rng)];
                maze[idx(x + dx[d], y + dy[d], width)] = WALL_OPEN;
            }
        }
    }
}

bool MazeGenerator::is_walkable(const std::vector<uint8_t>& maze, int width,
                                int x, int y) noexcept {
    if (width <= 0) return false;
    const int height = static_cast<int>(maze.size()) / width;
    if (x < 0 || x >= width || y < 0 || y >= height) return false;
    return maze[idx(x, y, width)] == WALL_OPEN;
}

} // namespace maze::server
