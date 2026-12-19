#include "../../src/mac/settings.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>

int main() {
    const auto& value = titan::settings();
    const auto before = value;
    setenv("DIRT_TOWN_CRUSHER_CONFIG", "/nonexistent/titan-settings", 1);
    assert(&value == &titan::settings());
    assert(value.titanSpeed == before.titanSpeed && value.titanConveyor == before.titanConveyor &&
           value.titanYield == before.titanYield && value.trackedSpeed == before.trackedSpeed &&
           value.trackedYield == before.trackedYield && value.trackedEnabled == before.trackedEnabled &&
           value.processingStats == before.processingStats);
    std::printf("%.6g %.6g %.6g %.6g %.6g %d %d\n", value.titanSpeed,
                value.titanConveyor, value.titanYield, value.trackedSpeed, value.trackedYield,
                value.trackedEnabled, value.processingStats);
}
