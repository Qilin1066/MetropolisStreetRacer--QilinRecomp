// Keep fractional RGB and alpha until the sorted blend writes the picture.
struct SortNode {
    uint rg;
    uint ba;
    float depth;
    uint blend_and_coverage;
    uint link;
};
