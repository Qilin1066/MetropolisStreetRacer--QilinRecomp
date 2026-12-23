// A stackless spatial tree for translucent modifier-volume faces. Leaves
// reorder complete triangle records; parity and the original clip/depth tests
// are independent of face order. Escape indices skip a whole rejected branch.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace dreamcast::volume_tree {
using Triangle = std::array<float, 16>;  // xy bounds, then three original corners
struct Node {
    std::array<float, 4> box;
    uint32_t escape = 0, first = 0, count = 0, unused = 0;
};
static_assert(sizeof(Node) == 32);

inline std::vector<Node> build(std::span<Triangle> triangles) {
    std::vector<Node> nodes;
    if (triangles.empty()) return nodes;
    nodes.reserve(triangles.size() / 2 + 1);
    const auto branch = [&](auto&& self, uint32_t first, uint32_t count) -> void {
        const auto at = uint32_t(nodes.size());
        auto box = std::array{triangles[first][0], triangles[first][1], triangles[first][2], triangles[first][3]};
        for (uint32_t i = first + 1; i < first + count; ++i) {
            box[0] = std::min(box[0], triangles[i][0]), box[1] = std::min(box[1], triangles[i][1]);
            box[2] = std::max(box[2], triangles[i][2]), box[3] = std::max(box[3], triangles[i][3]);
        }
        nodes.push_back({box});
        if (count <= 8) {
            nodes[at].first = first, nodes[at].count = count;
        } else {
            const unsigned axis = box[2] - box[0] >= box[3] - box[1] ? 0u : 1u;
            const uint32_t half = count / 2;
            std::nth_element(triangles.begin() + first, triangles.begin() + first + half, triangles.begin() + first + count,
                             [axis](const Triangle& a, const Triangle& b) {
                                 return a[axis] + a[axis + 2] < b[axis] + b[axis + 2];
                             });
            self(self, first, half);
            self(self, first + half, count - half);
        }
        nodes[at].escape = uint32_t(nodes.size());
    };
    branch(branch, 0, uint32_t(triangles.size()));
    return nodes;
}
}  // namespace dreamcast::volume_tree
