#include "backend.h"

#include "belt.h"
#include "grains.h"
#include "rocks.h"

#include <atomic>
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

enum class Step { Unseen, Serviced, Refreshed };

struct Machine {
    CrusherId id = 0;
    bool opened = false;
    Step step = Step::Unseen;
    RockWork rocks;
    std::unique_ptr<BeltQueue> belt;
};

struct Runtime {
    // shortcut: cap concurrent VM records; increase if a site needs more than 64 Titans.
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
    machine.rocks.rockRequest.reset();
}

bool usableSite(SiteSession live) noexcept {
    if (live.session == CrusherSession::Multiplayer) {
        // Pending work expires online, but the same VM still owns committed material.
        for (auto& entry : runtime.machines) {
            auto& machine = entry.second;
            expireRequest(machine);
            auto& rocks = machine.rocks;
            rocks.candidate.reset();
            rocks.replyCanBeCandidate = false;
            if (rocks.rockReply && rocks.rockReply->outcome == CrusherRockOutcome::Candidate)
                rocks.rockReply.reset();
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
        if (const auto* machine = observeVm(L); machine && machine->step != Step::Unseen) {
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
    const auto step = machine->step;
    // An empty binding identity retires the prior VM even at a recycled address.
    if (!previous) *machine = {};
    else expireRequest(*machine);
    if (step != Step::Serviced) return {};
    if (previous) {
        if (machine->id != previous) return {};
    } else {
        const auto id = nextId.fetch_add(1, std::memory_order_relaxed);
        if (id > std::numeric_limits<CrusherId>::max()) return {};
        machine->id = static_cast<CrusherId>(id);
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
    if (!machine || !machine->opened) return {};
    auto& work = machine->rocks;
    auto reply = std::exchange(work.rockReply, {});
    const bool eat = request.eat && work.candidate == request.eat;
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
    return collectGrains(call.site, request);
}

std::optional<CrusherBeltResult> belt(CrusherId id, const CrusherBelt& request) noexcept {
    const auto call = currentCall();
    auto* machine = machineFor(call, id);
    if (!machine || !machine->opened) return {};
    if (!machine->belt) machine->belt.reset(new (std::nothrow) BeltQueue);
    if (!machine->belt) return {};
    auto offer = request;
    if (offer.material && offer.volume > 0 && !validGrainMaterial(call.site, *offer.material)) {
        offer.material.reset();
        offer.volume = 0;
    }
    return machine->belt->step(offer, call.site, spawnGrain);
}

void ownMaterial(CrusherMaterial& material, std::string& storage) noexcept {
    try {
        storage.assign(material.name);
    } catch (...) {
        storage.clear(); // Preserve the material ID and volume if its name cannot be copied.
    }
    material.name = {};
}

void serviceRock(RockWork& work, void* site) noexcept {
    const auto request = std::exchange(work.rockRequest, {});
    if (!request || work.rockReply || request->tick != siteTick(site)) return;
    work.rockReply = processRockRequest(game, site, request->ask);
    work.replyCanBeCandidate = work.rockReply && work.rockReply->outcome != CrusherRockOutcome::Consumed;
    if (work.rockReply) ownMaterial(work.rockReply->material, work.rockName);
}

} // namespace

const CrusherBackend& gameBackend() noexcept {
    static constexpr CrusherBackend backend{session, name, open, material, ask, grains, belt};
    return backend;
}

void serviceCrusherBackend(void* site, void* L) noexcept {
    if (runtime.callVm == L) runtime.callVm = nullptr;
    auto* machine = L ? findVm(L) : nullptr;
    if (!machine) return;
    if (!site || reinterpret_cast<std::uintptr_t>(site) != runtime.siteKey || !game) {
        expireRequest(*machine);
        return;
    }
    if (machine->step == Step::Refreshed && machine->opened) serviceRock(machine->rocks, site);
    else machine->rocks.rockRequest.reset();
    machine->step = Step::Serviced;
}

void forgetCrusherVm(void* L) noexcept {
    if (!L) return;
    if (runtime.callVm == L) runtime.callVm = nullptr;
    runtime.machines.erase(L);
}

} // namespace titan
