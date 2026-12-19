#include "../../src/mac/belt.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <utility>

using namespace titan;

namespace {
struct Site {
    struct Grain { CrusherVec3 position, velocity; double age; };

    bool blocked = false, dropping = false;
    unsigned acceptLimit = 128;
    unsigned attempts = 0, thisTick = 0, total = 0;
    unsigned interFrameRejections = 0;
    std::array<unsigned, 3> grains{};
    std::array<CrusherVec3, 128> positions{};
    CrusherVec3 velocity{};
    std::array<Grain, 512> recent{};
    unsigned recentCount = 0;

    void advance(double dt, double motion = 1) {
        thisTick = 0;
        unsigned kept = 0;
        for (unsigned i = 0; i < recentCount; ++i) {
            auto grain = recent[i];
            grain.age += dt;
            if (grain.age > .15) continue;
            grain.position.x += grain.velocity.x * dt * motion;
            grain.position.y += grain.velocity.y * dt * motion - 4.9 * dt * dt;
            grain.position.z += grain.velocity.z * dt * motion;
            grain.velocity.y -= 9.8 * dt;
            recent[kept++] = grain;
        }
        recentCount = kept;
    }
};

bool spawn(void* context, CrusherVec3 position, CrusherVec3 velocity, MaterialId material) noexcept {
    auto& site = *static_cast<Site*>(context);
    ++site.attempts;
    if (site.blocked || site.thisTick == site.acceptLimit) return false;
    // Model the probe against successful placements from this frame and moving preceding frames.
    for (unsigned i = 0; i < site.recentCount; ++i) {
        const auto& prior = site.recent[i];
        if (std::hypot(position.x - prior.position.x, position.y - prior.position.y,
                       position.z - prior.position.z) < .10) {
            assert(prior.age > 0 || site.dropping); // Folded grains can start from different positions on the belt.
            if (prior.age > 0) ++site.interFrameRejections;
            return false;
        }
    }
    assert(material < site.grains.size());
    assert(site.thisTick < site.positions.size());
    assert(site.recentCount < site.recent.size());
    site.recent[site.recentCount++] = {position, velocity, 0};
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
        site.advance(request.dt);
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

void throughputAndBlocking(CrusherBelt request, int hz, double rate, double motion = 1) {
    BeltQueue queue;
    Site site;
    request.dt = 1.0 / hz;
    request.volume = rate / hz;
    const double maxHeight = request.line == 0 && request.halfWidth == .32 ? .535 : .415;
    std::array<double, 3> accepted{};
    auto tick = [&] {
        site.advance(request.dt, motion);
        const auto attempts = site.attempts;
        const auto result = queue.step(request, &site, spawn);
        assert(result.accepted >= 0 && result.accepted <= request.volume);
        if (request.material) accepted[*request.material] += result.accepted;
        assert(result.attempts == site.attempts - attempts);
        assert(result.attempts == result.rejected + site.thisTick);
        assert(near(result.poured, site.thisTick * BeltGrainVolume));
        assert(near(result.secondary + site.total * BeltGrainVolume, accepted[1] + accepted[2]));
        assert(result.secondary <= 2.56 + 1e-10);
        for (unsigned i = 0; i < site.thisTick; ++i) {
            const auto at = site.positions[i];
            assert(std::hypot(at.x - request.tip.x, at.y - request.tip.y, at.z - request.tip.z)
                <= std::hypot(request.halfWidth, maxHeight, .055 + std::min(request.speed, 6.5) * request.dt));
        }
        return result;
    };

    unsigned steadyStart = 0;
    for (int i = 0; i < 16 * hz; ++i) {
        const auto result = tick();
        assert(near(result.accepted, request.volume));
        assert(result.waiting < 40);
        if (i == 4 * hz - 1) steadyStart = site.total;
    }
    assert(std::abs((site.total - steadyStart) * BeltGrainVolume - 12 * rate) < .02);
    assert(site.interFrameRejections <= site.total / 20);
    assert(near(std::hypot(site.velocity.x, site.velocity.y, site.velocity.z), std::min(request.speed, 6.5)));

    const auto beforePause = site.interFrameRejections;
    const auto moving = std::exchange(motion, 0);
    for (int i = 0; i < 4; ++i) tick();
    motion = moving;
    assert(site.interFrameRejections > beforePause);
    for (int i = 0; i < 2 * hz; ++i) tick();
    assert(tick().waiting < 40);

    const auto beforeBlock = site.total;
    site.blocked = true;
    request.material = 2;
    for (int i = 0; i < 16 * hz; ++i) {
        const auto result = tick();
        assert(result.poured == 0);
        if (i >= 4 * hz) assert(result.waiting > 40);
        if (i >= 15 * hz) assert(result.accepted < 1e-10);
    }
    assert(site.total == beforeBlock && site.attempts > site.total);
    request.material.reset();
    request.volume = 0;
    const auto blocked = tick();
    const auto speed = std::exchange(request.speed, 0);
    site.blocked = false;
    assert(tick().waiting == blocked.waiting);
    assert(site.total == beforeBlock);
    request.speed = speed;
    site.acceptLimit = 5;
    double partial = 0;
    for (int i = 0; i < hz; ++i) partial += tick().poured;
    assert(partial > 0 && partial <= hz * 5 * BeltGrainVolume + 1e-10);
    site.acceptLimit = 128;
    for (int i = 0; i < 20 * hz; ++i) tick();
    const auto cleared = tick();
    assert(cleared.waiting == 0 && cleared.secondary < 2 * BeltGrainVolume);
    for (MaterialId material : {1, 2}) {
        const double remainder = accepted[material] - site.grains[material] * BeltGrainVolume;
        assert(remainder >= -1e-10 && remainder < BeltGrainVolume + 1e-10);
    }
}

void integralBatches(CrusherBelt request, int hz) {
    request.dt = 1.0 / hz;
    for (unsigned count : {29, 58, 59}) {
        for (double tail : {-2e-11, -2e-13, 0.0, 2e-13}) {
            BeltQueue queue;
            Site site;
            request.volume = count * BeltGrainVolume + tail;
            assert(queue.step(request, &site, spawn).accepted == request.volume);
            request.volume = 0;
            CrusherBeltResult result{};
            for (int i = 0; i < 2 * hz; ++i) {
                site.advance(request.dt);
                result = queue.step(request, &site, spawn);
            }
            const bool shortOfGrain = tail < -1e-12;
            const double remainder = shortOfGrain ? BeltGrainVolume + tail : std::max(0.0, tail);
            assert(site.total == count - shortOfGrain && result.waiting == 0);
            assert(std::abs(result.secondary - remainder) < 1e-16);
        }
    }
}

void fullBurstAndDrain(CrusherBelt request, int hz) {
    BeltQueue queue;
    Site site;
    request.dt = 1.0 / hz;
    double pending = 0;
    unsigned offered = 0;
    auto tick = [&] {
        request.volume = pending;
        site.advance(request.dt);
        const auto result = queue.step(request, &site, spawn);
        assert(result.accepted >= 0 && result.accepted <= pending);
        pending -= result.accepted;
        assert(result.secondary <= 2.56 + 1e-12);
        assert(near(offered * BeltGrainVolume, pending + result.secondary + site.total * BeltGrainVolume));
        return result;
    };

    constexpr std::array<unsigned, 3> batches{29, 58, 59};
    for (int i = 0; i < 9 * hz; ++i) {
        site.blocked = i < 3 * hz;
        const unsigned count = batches[i % batches.size()];
        pending += count * BeltGrainVolume;
        offered += count;
        const auto result = tick();
        if (i == 3 * hz - 1) assert(result.accepted == 0 && near(result.secondary, 2.56) && pending > 0);
    }
    for (int i = 0; i < 20 * hz; ++i) tick();
    const auto drained = tick();
    assert(pending == 0 && drained.waiting == 0 && drained.secondary < 1e-10);
    assert(site.total == offered);
}

void internalAndFolded(CrusherBelt side, int hz) {
    BeltQueue feedQueue, sideQueue;
    Site site;
    CrusherBelt feed{{0, .0999, -2.7009}, {0, .2191, -.2638}, {0, .9988, -.0488},
        {0, .1595, -1.48235}, .34, .8 * 2.6, 1.0 / hz, 1, .00031, .75, 1.85, 2, 0};
    side.dt = feed.dt;
    side.volume = 41.5 * BeltGrainVolume;
    const auto load = sideQueue.step(side, &site, spawn);
    assert(near(load.accepted, side.volume) && load.poured == 0);

    const auto internal = feedQueue.step(feed, &site, spawn);
    assert(internal.accepted == feed.volume && internal.secondary == 0);
    assert(internal.poured == 0 && internal.attempts == 0 && internal.waiting == 0);
    feed.speed = 0;
    assert(feedQueue.step(feed, &site, spawn).accepted == 0);

    side.mode = 2;
    side.speed = 0;
    side.material = 2;
    site.dropping = true;
    site.blocked = true;
    CrusherBeltResult folded{};
    for (int i = 0; i < hz; ++i) {
        site.advance(side.dt);
        folded = sideQueue.step(side, &site, spawn);
        assert(folded.accepted == 0 && folded.poured == 0 && folded.waiting == 41);
        assert(near(folded.secondary, load.accepted) && folded.attempts == folded.rejected);
    }
    assert(site.attempts > 0 && site.total == 0);
    site.blocked = false;
    for (int i = 0; i < 8 * hz; ++i) {
        site.advance(side.dt);
        folded = sideQueue.step(side, &site, spawn);
        assert(folded.accepted == 0 && near(folded.secondary + site.total * BeltGrainVolume, load.accepted));
    }
    assert(folded.waiting == 0 && near(folded.secondary, BeltGrainVolume / 2));
    assert(site.grains[1] == 41 && site.grains[2] == 0);
    assert(site.velocity.x == 0 && site.velocity.y == 0 && site.velocity.z == 0);

    side.mode = 1;
    side.speed = 2.6;
    side.material = 1;
    side.volume = BeltGrainVolume / 2;
    site.dropping = false;
    const auto unfolded = sideQueue.step(side, &site, spawn);
    assert(near(unfolded.accepted, side.volume));
    side.material.reset();
    side.volume = 0;
    CrusherBeltResult drained{};
    for (int i = 0; i < 3 * hz; ++i) {
        site.advance(side.dt);
        drained = sideQueue.step(side, &site, spawn);
    }
    assert(drained.waiting == 0 && near(drained.secondary, 0));
    assert(site.grains[1] == 42 && site.grains[2] == 0);
}
} // namespace

int main() {
    pathAndFractions();
    const CrusherBelt titan{{0, 0, 0}, {0, 2.75, 7.5}, {0, .938876, -.344255}, {0, 1.375, 3.75},
        .775, 11.1, 0, 1, 0, .08, .70};
    const CrusherBelt main{{0, .0588, .0823}, {0, 2.3196, 4.5195}, {0, .891, -.454},
        {0, 1.1892, 2.3009}, .32, 2.6, 0, 1, 0, .05, .6};
    const CrusherBelt side{{.8388, .1983, .3}, {4.748, 1.6211, .3}, {-.342, .9397, 0},
        {1.6709, .5002, .3}, .21, 2.6, 0, 1, 0, .05, .5, 1};
    auto slowerSide = side;
    slowerSide.speed = 2.4;
    for (int hz : {30, 60}) {
        integralBatches(titan, hz);
        fullBurstAndDrain(titan, hz);
        throughputAndBlocking(titan, hz, 2.88, .9);
        throughputAndBlocking(titan, hz, 1.44, .9);
        throughputAndBlocking(main, hz, .48);
        throughputAndBlocking(side, hz, .20);
        throughputAndBlocking(slowerSide, hz, .20);
        internalAndFolded(side, hz);
    }
}
