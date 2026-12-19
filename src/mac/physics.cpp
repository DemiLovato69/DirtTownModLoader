#include "physics.h"
#include "backend.h"
#include "luau.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <crt_externs.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach-o/loader.h>

namespace titan {

namespace {

// Dirt Town public 25c710534b58, macOS ARM64. Code and data addresses are image-relative.
constexpr std::size_t kMachineVtable = 0x1301ca8;
constexpr std::size_t kPostUpdateSlot = kMachineVtable + 0x20;
constexpr std::size_t kOriginalPostUpdate = 0x146130;
constexpr std::size_t kPostUpdateReturn = 0xb85a7c;
constexpr std::size_t kWorldInSite = 0x4780;
constexpr std::size_t kSessionInSite = 0x14b70;

using PostUpdate = void (*)(void* machine, void* world);
PostUpdate originalPostUpdate = nullptr;
const std::uint8_t* gameBase = nullptr;

template<class T>
T read(const void* object, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const std::uint8_t*>(object) + offset, sizeof(value));
    return value;
}

__attribute__((noinline)) void postUpdate(void* machine, void* world) {
    // The game's BLR supplies this address even though the original method tail-branches.
    const auto* resume = __builtin_extract_return_addr(__builtin_return_address(0));
    originalPostUpdate(machine, world);

    const auto* base = gameBase;
    if (!base || resume != base + kPostUpdateReturn || !machine) return;
    if (read<const void*>(machine, 0) != base + kMachineVtable) return;
    const auto address = reinterpret_cast<std::uintptr_t>(world);
    if (address <= kWorldInSite) return;
    auto* site = reinterpret_cast<void*>(address - kWorldInSite);
    if (read<std::uint8_t>(site, kSessionInSite) != 0) return;
    // This site update calls the render driver synchronously at +0xB86210.
    // Its render VM is idle here and is available once the game has run its first render.
    auto* L = registerCrusherScripts(machine);
    if (L && read<std::uint8_t>(site, kSessionInSite) == 0)
        serviceCrusherBackend(site, L);
}

} // namespace

bool installPhysics(const std::uint8_t* base) {
    if (!base || base != reinterpret_cast<const std::uint8_t*>(_NSGetMachExecuteHeader())) return false;
    if (gameBase) return gameBase == base;
    if (read<std::uint32_t>(base, kPostUpdateReturn - 4) != 0xd63f0100) return false; // blr x8

    auto* slot = reinterpret_cast<PostUpdate*>(const_cast<std::uint8_t*>(base) + kPostUpdateSlot);
    const auto address = reinterpret_cast<mach_vm_address_t>(slot);
    const auto page = address - address % vm_page_size;
    const auto task = mach_task_self();
    mach_vm_address_t region = address;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    const auto status = mach_vm_region(task, &region, &size, VM_REGION_BASIC_INFO_64,
                                       reinterpret_cast<vm_region_info_t>(&info), &count, &object);
    if (object != MACH_PORT_NULL) mach_port_deallocate(task, object);
    constexpr auto readWrite = VM_PROT_READ | VM_PROT_WRITE;
    if (status != KERN_SUCCESS || count != VM_REGION_BASIC_INFO_COUNT_64 ||
        region > page || size < vm_page_size || page - region > size - vm_page_size ||
        !(info.protection & VM_PROT_READ) || (info.protection & VM_PROT_EXECUTE) ||
        (info.max_protection & (readWrite | VM_PROT_EXECUTE)) != readWrite) return false;

    const auto original = reinterpret_cast<PostUpdate>(reinterpret_cast<std::uintptr_t>(base) + kOriginalPostUpdate);
    if (*slot != original) return false;
    const bool needsWrite = !(info.protection & VM_PROT_WRITE);
    if (needsWrite && mach_vm_protect(task, page, vm_page_size, false, info.protection | VM_PROT_WRITE) != KERN_SUCCESS)
        return false;

    originalPostUpdate = original;
    *slot = postUpdate;
    if (needsWrite && mach_vm_protect(task, page, vm_page_size, false, info.protection) != KERN_SUCCESS) {
        *slot = original;
        if (mach_vm_protect(task, page, vm_page_size, false, info.protection) != KERN_SUCCESS)
            std::fprintf(stderr, "Titan: could not restore the post-Jolt vtable page protection\n");
        return false;
    }
    gameBase = base;
    return true;
}

} // namespace titan
