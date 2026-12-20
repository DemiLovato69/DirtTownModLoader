#pragma once

namespace titan {

struct Settings {
    double titanSpeed = 3, titanConveyor = 3, titanYield = 2;
    double trackedSpeed = 1, trackedYield = 2;
    double gmmSpeed = 1, gmmYield = 2;
    bool trackedEnabled = true, gmmEnabled = true, processingStats = true;
};

const Settings& settings() noexcept;

} // namespace titan
