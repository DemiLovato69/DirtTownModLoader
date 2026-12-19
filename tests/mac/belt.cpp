#include "../../src/mac/belt.h"

#include <array>
#include <cassert>
#include <cmath>

using namespace titan;

namespace {
struct Site {
    bool blocked = false;
    unsigned acceptLimit = 32;
    unsigned attempts = 0, thisTick = 0, total = 0;
    std::array<unsigned, 3> grains{};
    std::array<CrusherVec3, 32> positions{};
    CrusherVec3 velocity{};
};

bool spawn(void* context, CrusherVec3 position, CrusherVec3 velocity, MaterialId material) noexcept {
    auto& site = *static_cast<Site*>(context);
    ++site.attempts;
    if (site.blocked || site.thisTick == site.acceptLimit) return false;
    assert(material < site.grains.size());
    assert(site.thisTick < site.positions.size());
    site.positions[site.thisTick++] = position;
    site.velocity = velocity;
    ++site.grains[material];
    ++site.total;
    return true;
}

bool near(double a, double b) { return std::abs(a - b) < 1e-10; }

void pathAndFractions() {
    BeltQueue queue;
    Site site;
    CrusherBelt request{{0, 0, 0}, {3, 0, 4}, {0, 1, 0}, {3, 0, 0},
        .775, 4, .25, 1, BeltGrainVolume, 0, 0};
    auto tick = [&] {
        site.thisTick = 0;
        return queue.step(request, &site, spawn);
    };

    assert(near(tick().accepted, BeltGrainVolume));
    request.speed = 0;
    assert(tick().accepted == 0);
    assert(site.attempts == 0);
    request.speed = 4;
    request.material = 2;
    request.volume = BeltGrainVolume / 2;
    assert(near(tick().accepted, request.volume));
    request.material = 1;
    assert(near(tick().accepted, request.volume));
    request.material.reset();
    request.volume = 0;
    for (int i = 0; i < 4; ++i) assert(tick().poured == 0);
    const auto first = tick();
    assert(near(first.poured, BeltGrainVolume) && near(first.secondary, BeltGrainVolume));
    assert(site.grains[1] == 1 && site.grains[2] == 0);
    assert(near(site.velocity.x, 0) && near(site.velocity.y, 0) && near(site.velocity.z, 4));
    assert(site.positions[0].z > request.tip.z && site.positions[0].y > request.tip.y);

    request.material = 2;
    request.volume = BeltGrainVolume / 2;
    assert(near(tick().accepted, request.volume));
    request.material.reset();
    request.volume = 0;
    for (int i = 0; i < 10; ++i) tick();
    assert(site.grains[1] == 1 && site.grains[2] == 1);
    assert(near(tick().secondary, BeltGrainVolume / 2));
}

void throughputAndBlocking() {
    BeltQueue queue;
    Site site;
    CrusherBelt request{{0, 0, 0}, {0, 2.75, 7.5}, {0, .938876, -.344255}, {0, 1.375, 3.75},
        .775, 3.7, 1.0 / 60, 1, .96 / 60, .08, .70};
    std::array<double, 3> accepted{};
    auto tick = [&] {
        site.thisTick = 0;
        const auto result = queue.step(request, &site, spawn);
        assert(result.accepted >= 0 && result.accepted <= request.volume);
        if (request.material) accepted[*request.material] += result.accepted;
        assert(near(result.poured, site.thisTick * BeltGrainVolume));
        assert(near(result.secondary + site.total * BeltGrainVolume, accepted[1] + accepted[2]));
        assert(result.secondary <= 2.56 + 1e-10);
        for (unsigned i = 1; i < site.thisTick; ++i) {
            const auto a = site.positions[i - 1], b = site.positions[i];
            assert(std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) >= .10);
        }
        return result;
    };

    for (int i = 0; i < 240; ++i) {
        const auto result = tick();
        assert(near(result.accepted, request.volume));
        assert(result.waiting == 0 && site.thisTick <= 16);
        if (i < 120) assert(result.poured == 0);
        if (i >= 130) assert(site.thisTick == 12 || site.thisTick == 13);
    }

    const auto beforeBlock = site.total;
    site.blocked = true;
    request.material = 2;
    for (int i = 0; i < 360; ++i) {
        const auto result = tick();
        assert(result.poured == 0);
        if (i > 130) assert(result.waiting > 40);
        if (i > 180) assert(result.accepted == 0);
    }
    assert(site.total == beforeBlock && site.attempts > site.total);
    request.material.reset();
    request.volume = 0;
    const auto blocked = tick();
    request.speed = 0;
    site.blocked = false;
    assert(tick().waiting == blocked.waiting);
    assert(site.total == beforeBlock);
    request.speed = 3.7;
    site.acceptLimit = 5;
    const auto partial = tick();
    assert(near(partial.poured, 5 * BeltGrainVolume) && partial.waiting == blocked.waiting - 5);
    site.acceptLimit = 32;
    for (int i = 0; i < 240; ++i) tick();
    const auto cleared = tick();
    assert(cleared.waiting == 0 && cleared.secondary < 2 * BeltGrainVolume);
    for (MaterialId material : {1, 2}) {
        const double remainder = accepted[material] - site.grains[material] * BeltGrainVolume;
        assert(remainder >= -1e-10 && remainder < BeltGrainVolume + 1e-10);
    }
}
} // namespace

int main() {
    pathAndFractions();
    throughputAndBlocking();
}
