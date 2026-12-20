#include "backend.h"

#include "belt.h"
#include "grains.h"
#include "rocks.h"
#include "settings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>
#include <utility>

namespace titan {
extern const std::uint8_t* game;

namespace {

struct PendingRock {
    CrusherAsk ask;
    std::uint32_t tick;
};

struct RockWork {
    std::optional<BodyId> candidate;
    std::optional<PendingRock> rockRequest;
    std::optional<CrusherRock> rockReply;
    std::string rockName;
    bool replyCanBeCandidate = false;
};

struct ProcessingStats {
    double rock = 0, loose = 0, accepted = 0, discharged = 0;
    double activeTime = 0, blockedTime = 0, tickDt = 0;
    std::array<double, 3> backlog{};
    std::uint64_t attempts = 0, rejected = 0;
    bool tracked = false, gmm = false, running = false, started = false;
    bool active = false, blocked = false;

    void recordBelt(const CrusherBelt& request, const CrusherBeltResult& result) noexcept {
        if (std::isfinite(request.dt) && request.dt > tickDt) tickDt = request.dt;
        tracked |= request.line != 0;
        running |= request.speed > 0;
        backlog[request.line] = result.secondary;
        active |= result.accepted > 0 || result.poured > 0;
        if (request.mode == 0) return;
        accepted += result.accepted;
        discharged += result.poured;
        attempts += result.attempts;
        rejected += result.rejected;
        blocked |= result.poured == 0 && result.waiting > 0 && result.attempts > 0;
    }

    void finishTick(CrusherId id) noexcept {
        started = active || blocked || (running && started);
        if (started) activeTime += tickDt;
        if (blocked) blockedTime += tickDt;
        tickDt = 0;
        active = blocked = running = false;
        // Keep counting running time across gaps in feed without emitting empty reports.
        if (activeTime < 10 || !(rock > 0 || loose > 0 || accepted > 0 || discharged > 0 || attempts)) return;
        const char* label = gmm ? "GMM" : tracked ? "Tracked" : "Titan";
        std::fprintf(stderr, "[DirtTown %s crusher %u] %.1f s of active simulation: rock in %.3f m³, loose in %.3f m³, "
                     "output accepted %.3f m³, discharged %.3f m³ (%.3f m³/s); belt backlog main %.3f, "
                     "side %.3f, feed %.3f m³; placements rejected %llu/%llu, blocked %.2f s\n",
                     label, static_cast<unsigned>(id), activeTime, rock, loose, accepted, discharged,
                     discharged / activeTime, backlog[0], backlog[1], backlog[2],
                     static_cast<unsigned long long>(rejected), static_cast<unsigned long long>(attempts), blockedTime);
        rock = loose = accepted = discharged = activeTime = blockedTime = 0;
        attempts = rejected = 0;
    }
};

enum class Step { Unseen, Serviced, Refreshed };

struct Machine {
    CrusherId id = 0;
    bool opened = false;
    Step step = Step::Unseen;
    std::array<RockWork, 2> rocks;
    std::array<std::unique_ptr<BeltQueue>, 3> belts;
    ProcessingStats stats;
};

struct Runtime {
    // shortcut: cap concurrent VM records; increase if a site needs more than 64 crushers.
    std::unordered_map<void*, Machine> machines;
    std::uintptr_t siteKey = 0;
    // The binding calls session(L) synchronously before calling a backend operation.
    void* callVm = nullptr;
};

thread_local Runtime runtime;
std::atomic<std::uint64_t> nextId{1};

Machine* findVm(void* L) noexcept {
    const auto found = runtime.machines.find(L);
    return found == runtime.machines.end() ? nullptr : &found->second;
}

Machine* observeVm(void* L) noexcept {
    if (auto* machine = findVm(L)) return machine;
    if (runtime.machines.size() == 64) return nullptr;
    try {
        return &runtime.machines.try_emplace(L).first->second;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

void expireRequest(Machine& machine) noexcept {
    machine.step = Step::Unseen;
    for (auto& work : machine.rocks) work.rockRequest.reset();
    machine.stats.finishTick(machine.id);
}

bool usableSite(SiteSession live) noexcept {
    if (live.session == CrusherSession::Multiplayer) {
        // Pending work expires online, but the same VM still owns committed material.
        for (auto& entry : runtime.machines) {
            auto& machine = entry.second;
            expireRequest(machine);
            for (auto& work : machine.rocks) {
                work.candidate.reset();
                work.replyCanBeCandidate = false;
                if (work.rockReply && work.rockReply->outcome == CrusherRockOutcome::Candidate)
                    work.rockReply.reset();
            }
        }
    }
    if (live.session != CrusherSession::SinglePlayer || !live.site) return false;
    const auto key = reinterpret_cast<std::uintptr_t>(live.site);
    if (key != runtime.siteKey) {
        runtime.machines.clear();
        runtime.siteKey = key;
    }
    return true;
}

CrusherSession session(void* L) noexcept {
    runtime.callVm = nullptr;
    if (!L) return CrusherSession::NotReady;
    const auto live = GetSiteSession(game, L);
    if (usableSite(live)) {
        if (const auto* machine = findVm(L); machine && machine->step != Step::Unseen) {
            runtime.callVm = L;
            return CrusherSession::SinglePlayer;
        }
    } else if (auto* machine = findVm(L)) {
        expireRequest(*machine);
    }
    return live.session == CrusherSession::Multiplayer ? CrusherSession::Multiplayer : CrusherSession::NotReady;
}

struct Call { void* vm; void* site; };

Call currentCall() noexcept {
    void* L = std::exchange(runtime.callVm, nullptr);
    if (!L) return {};
    const auto live = GetSiteSession(game, L);
    if (usableSite(live)) return {L, live.site};
    if (auto* machine = findVm(L)) expireRequest(*machine);
    return {};
}

Machine* machineFor(Call call, CrusherId id) noexcept {
    Machine* machine = call.vm ? findVm(call.vm) : nullptr;
    return machine && id && machine->id == id && machine->step == Step::Refreshed ? machine : nullptr;
}

std::optional<CrusherId> name(CrusherVec3, CrusherId previous) noexcept {
    const auto call = currentCall();
    auto* machine = call.vm ? findVm(call.vm) : nullptr;
    if (!machine) return {};
    if (machine->step != Step::Serviced || (previous && machine->id != previous)) {
        expireRequest(*machine);
        return {};
    }
    if (!machine->id) {
        const auto id = nextId.fetch_add(1, std::memory_order_relaxed);
        if (id > std::numeric_limits<CrusherId>::max()) return {};
        machine->id = static_cast<CrusherId>(id);
        machine->stats.gmm = isGmmCrusherVm(call.vm);
    }
    machine->step = Step::Refreshed;
    return machine->id;
}

bool open(CrusherId id) noexcept {
    auto* machine = machineFor(currentCall(), id);
    if (!machine) return false;
    machine->opened = true;
    return true;
}

std::optional<MaterialId> material(std::string_view name) noexcept {
    const auto call = currentCall();
    if (!call.site) return {};
    return findGrainMaterial(game, call.site, name);
}

std::optional<CrusherRock> ask(CrusherId id, const CrusherAsk& request) noexcept {
    const auto call = currentCall();
    auto* machine = machineFor(call, id);
    if (!machine || !machine->opened || request.lane >= machine->rocks.size()) return {};
    auto& work = machine->rocks[request.lane];
    auto reply = std::exchange(work.rockReply, {});
    const bool eat = request.eat && work.candidate == request.eat && request.eat != request.exclude;
    const auto tick = siteTick(call.site);
    if (!work.rockRequest || work.rockRequest->tick != tick || (eat && !work.rockRequest->ask.eat)) {
        work.rockRequest = PendingRock{request, tick};
        if (eat) work.candidate.reset();
        else work.rockRequest->ask.eat.reset();
    }
    if (reply) {
        reply->material.name = work.rockName;
        if (work.replyCanBeCandidate) work.candidate = reply->body;
        else work.candidate.reset();
    }
    return reply;
}

std::optional<CrusherMaterial> grains(CrusherId id, const CrusherGrains& request) noexcept {
    const auto call = currentCall();
    auto* machine = machineFor(call, id);
    if (!machine || !machine->opened) return {};
    auto sample = collectGrains(call.site, request);
    if (sample && settings().processingStats) {
        machine->stats.loose += sample->volume;
        machine->stats.active = true;
    }
    return sample;
}

std::optional<CrusherBeltResult> belt(CrusherId id, const CrusherBelt& request) noexcept {
    const auto call = currentCall();
    auto* machine = machineFor(call, id);
    if (!machine || !machine->opened || request.line >= machine->belts.size() || request.mode > 2) return {};
    auto& queue = machine->belts[request.line];
    if (!queue) queue.reset(new (std::nothrow) BeltQueue);
    if (!queue) return {};
    auto offer = request;
    // The internal feed carries raw rock IDs and does not place loose grains.
    if (offer.mode != 0 && offer.material && offer.volume > 0 && !validGrainMaterial(call.site, *offer.material)) {
        offer.material.reset();
        offer.volume = 0;
    }
    const auto result = queue->step(offer, call.site, spawnGrain);
    if (settings().processingStats) machine->stats.recordBelt(offer, result);
    return result;
}

void ownMaterial(CrusherMaterial& material, std::string& storage) noexcept {
    try {
        storage.assign(material.name);
    } catch (...) {
        storage.clear(); // Preserve the material ID and volume if its name cannot be copied.
    }
    material.name = {};
}

void serviceRock(RockWork& work, const RockWork& other, ProcessingStats& stats,
                 void* site, std::uint32_t tick) noexcept {
    const auto request = std::exchange(work.rockRequest, {});
    if (!request || work.rockReply || request->tick != tick) return;
    // The other jaw can have a Lua candidate, an unread post-step result, and a queued eat.
    const auto otherReply = other.rockReply && other.replyCanBeCandidate
        ? std::optional{other.rockReply->body} : std::nullopt;
    const auto otherEat = other.rockRequest && other.rockRequest->tick == tick
        ? other.rockRequest->ask.eat : std::nullopt;
    work.rockReply = processRockRequest(game, site, request->ask, {other.candidate, otherReply, otherEat});
    work.replyCanBeCandidate = work.rockReply && work.rockReply->outcome != CrusherRockOutcome::Consumed;
    if (!work.rockReply) return;
    if (work.rockReply->outcome == CrusherRockOutcome::Consumed && settings().processingStats) {
        stats.rock += work.rockReply->material.volume;
        stats.active = true;
    }
    ownMaterial(work.rockReply->material, work.rockName);
}

} // namespace

const CrusherBackend& gameBackend() noexcept {
    static constexpr CrusherBackend backend{session, name, open, material, ask, grains, belt};
    return backend;
}

void serviceCrusherBackend(void* site, void* L) noexcept {
    if (!L) return;
    if (runtime.callVm == L) runtime.callVm = nullptr;
    if (!game || !usableSite({CrusherSession::SinglePlayer, site})) {
        if (auto* machine = findVm(L)) expireRequest(*machine);
        return;
    }
    // The first verified post-step can precede any call from the newly registered script.
    auto* machine = observeVm(L);
    if (!machine) return;
    if (machine->step == Step::Refreshed && machine->opened) {
        const auto tick = siteTick(site);
        serviceRock(machine->rocks[0], machine->rocks[1], machine->stats, site, tick);
        serviceRock(machine->rocks[1], machine->rocks[0], machine->stats, site, tick);
    }
    expireRequest(*machine);
    machine->step = Step::Serviced;
}

void forgetCrusherVm(void* L) noexcept {
    if (!L) return;
    if (runtime.callVm == L) runtime.callVm = nullptr;
    runtime.machines.erase(L);
    forgetCrusherBindings(L);
}

} // namespace titan
