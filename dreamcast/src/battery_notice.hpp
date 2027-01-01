// When to say that a battery runs low: a full-screen game hides the system's own notice, and a controller just stops.
#pragma once

namespace dreamcast {

// Once at a tenth and once more at a twentieth; again only after it was charged.
class BatteryNotice {
public:
    // `percent` left, or -1 where nobody knows or it isn't on its battery. Whether to say so now.
    bool low(int percent) {
        if (percent < 0 || percent > 15) said_ = 100;
        if (percent < 0) return false;
        const int step = percent <= 5 ? 5 : percent <= 10 ? 10 : 100;
        if (step >= said_) return false;
        said_ = step;
        return true;
    }

private:
    int said_ = 100;
};

}  // namespace dreamcast
