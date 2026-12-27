#include "volume_tree.hpp"
#include <cstdio>
#include <set>

int main() {
    using namespace dreamcast::volume_tree;
    unsigned failures = 0;
    const auto check = [&](bool ok, const char* message) {
        if (!ok) ++failures, std::fprintf(stderr, "volume_tree_test: %s\n", message);
    };
    std::vector<Triangle> triangles;
    std::vector<Node> nodes(1);
    build(triangles, nodes);
    check(nodes.empty(), "empty volume clears reused nodes");
    for (unsigned i = 0; i < 1024; ++i) {
        const float x = float((i * 37) % 32) * 20.0f, y = float(i / 32) * 15.0f;
        Triangle t{};
        t[0] = x - 1, t[1] = y - 1, t[2] = x + 31, t[3] = y + 21;
        t[7] = float(i);  // payload, which partitioning must preserve
        triangles.push_back(t);
    }
    // A face covering the entire viewport, mixed with small, overlapping faces.
    triangles[13][0] = -1000, triangles[13][1] = -1000;
    triangles[13][2] = 1000, triangles[13][3] = 1000;
    const auto original = triangles;
    build(triangles, nodes);
    check(!nodes.empty() && nodes[0].escape == nodes.size(), "root escape leaves the whole tree");
    std::set<unsigned> leaves;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& n = nodes[i];
        check(n.escape > i && n.escape <= nodes.size(), "escape always makes bounded progress");
        if (!n.count) continue;
        check(n.count <= 8 && n.first + n.count <= triangles.size(), "leaves have bounded valid ranges");
        for (unsigned t = n.first; t < n.first + n.count; ++t)
            check(leaves.insert(unsigned(triangles[t][7])).second, "each original triangle occurs once");
    }
    check(leaves.size() == original.size(), "all triangle payloads survive partitioning");
    const auto contains = [](const auto& box, float x, float y) {
        return x >= box[0] && y >= box[1] && x <= box[2] && y <= box[3];
    };
    size_t tested = 0;
    for (int y = -20; y < 520; y += 7) for (int x = -20; x < 680; x += 11) {
        std::set<unsigned> expected, actual;
        for (const auto& t : original) if (contains(t, float(x), float(y))) expected.insert(unsigned(t[7]));
        for (uint32_t at = 0; at < nodes.size();) {
            const auto& n = nodes[at];
            if (!contains(n.box, float(x), float(y))) { at = n.escape; continue; }
            for (uint32_t t = n.first; t < n.first + n.count; ++t) {
                ++tested;
                if (contains(triangles[t], float(x), float(y))) actual.insert(unsigned(triangles[t][7]));
            }
            at = n.count ? n.escape : at + 1;
        }
        check(actual == expected, "spatial traversal retains every overlapping face, including edges");
    }
    check(tested < 1024 * 500, "spatially separated faces are skipped instead of all scanned");
    std::vector<Triangle> one{original[0]};
    build(one, nodes);
    check(nodes.size() == 1 && nodes[0].count == 1 && nodes[0].escape == 1, "single face is a complete leaf");
    return failures ? 1 : 0;
}
