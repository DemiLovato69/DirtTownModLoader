#include "site.h"

#include <cstddef>
#include <cstring>
#include <crt_externs.h>
#include <mach-o/loader.h>

namespace titan {
namespace {

// Dirt Town public 25c710534b58, macOS ARM64. All code addresses are image-relative.
constexpr std::size_t kUuidCommand = 0xcd0;
constexpr std::uint8_t kUuid[] = {
    0xd2, 0xc6, 0x61, 0x19, 0x98, 0x35, 0x38, 0x51,
    0x8e, 0xde, 0x4b, 0xca, 0x93, 0x54, 0xc1, 0xc6,
};
constexpr std::size_t kScriptInterrupt = 0x2c85e0;
constexpr std::size_t kMachineScriptVtable = 0x1302120;
constexpr std::uintptr_t kWorldInSite = 0x4780;
constexpr std::size_t kSessionInSite = 0x14b70;

template<class T>
T Read(const void* object, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const std::uint8_t*>(object) + offset, sizeof(value));
    return value;
}

bool SupportedImage(const std::uint8_t* base) noexcept {
    if (!base || base != reinterpret_cast<const std::uint8_t*>(_NSGetMachExecuteHeader())) return false;
    const auto header = Read<mach_header_64>(base, 0);
    if (header.magic != MH_MAGIC_64 || header.cputype != CPU_TYPE_ARM64 ||
        header.cpusubtype != CPU_SUBTYPE_ARM64_ALL || header.filetype != MH_EXECUTE ||
        header.sizeofcmds < kUuidCommand + sizeof(uuid_command) - sizeof(header)) return false;
    const auto uuid = Read<uuid_command>(base, kUuidCommand);
    return uuid.cmd == LC_UUID && uuid.cmdsize == sizeof(uuid) &&
           std::memcmp(uuid.uuid, kUuid, sizeof(kUuid)) == 0;
}

} // namespace

SiteSession GetSiteSession(const std::uint8_t* base, void* L) noexcept {
    if (!L || !SupportedImage(base)) return {};

    // lua_callbacks (0x10dfe40) and the machine VM setup (0x2c7bbc) provide the script context.
    const auto global = Read<void*>(L, 0x18);
    if (!global || Read<const void*>(global, 0x670) != base + kScriptInterrupt) return {};
    const auto script = Read<void*>(global, 0x668);
    if (!script || Read<void*>(script, 0x130) != L || Read<std::uint8_t>(script, 0x18) != 2) return {};

    // The game's step-only bindings require phase 2 and both live context pointers (0x2cba34).
    const auto frame = Read<void*>(script, 0);
    if (!frame || !Read<void*>(script, 8) || Read<const void*>(frame, 0) != base + kMachineScriptVtable) return {};
    const auto machine = Read<void*>(frame, 8);
    if (!machine || Read<void*>(machine, 0x15a0) != script) return {};

    // The site tick passes site+0x4780 into machine step (0xb8430c); the adapter saves it at frame+0x10 (0x14bf54).
    const auto world = Read<std::uintptr_t>(frame, 0x10);
    if (world <= kWorldInSite) return {};
    const auto site = reinterpret_cast<void*>(world - kWorldInSite);

    // The site constructor clears this byte (0x9eb70c); network setup sets it for host and guest (0x7d00a0).
    switch (Read<std::uint8_t>(site, kSessionInSite)) {
    case 0: return {CrusherSession::SinglePlayer, site};
    case 1: return {CrusherSession::Multiplayer, nullptr};
    default: return {};
    }
}

std::uint32_t siteTick(const void* site) noexcept {
    // The machine-step and post-physics paths share this counter; the site finalizer advances it at 0xb89754.
    return Read<std::uint32_t>(site, 0x15bd4);
}

} // namespace titan
