#include "backend.h"
#include "luau.h"
#include "physics.h"
#include "settings.h"
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <CommonCrypto/CommonDigest.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace titan {
const uint8_t* game = nullptr;
}

static bool supportedGame() {
    std::vector<char> path(1024);
    uint32_t size = static_cast<uint32_t>(path.size());
    if (_NSGetExecutablePath(path.data(), &size) != 0) {
        path.resize(size);
        if (_NSGetExecutablePath(path.data(), &size) != 0) return false;
    }
    const char* name = std::strrchr(path.data(), '/');
    if (std::strcmp(name ? name + 1 : path.data(), "Dirt Town") != 0) return false;

    const auto* header = reinterpret_cast<const mach_header_64*>(_NSGetMachExecuteHeader());
    if (!header || header->magic != MH_MAGIC_64 || header->cputype != CPU_TYPE_ARM64 ||
        header->filetype != MH_EXECUTE) return false;

    static constexpr uint8_t expected[] = {
        0xd0, 0xf3, 0x51, 0x4e, 0xac, 0xdf, 0x82, 0xb1,
        0xf1, 0x8f, 0x39, 0x6d, 0xaf, 0xa2, 0x27, 0x9f,
        0x67, 0x60, 0x96, 0xb3, 0x60, 0xfa, 0x75, 0x9e,
        0x8c, 0x6e, 0x7d, 0x73, 0x67, 0xd9, 0x3a, 0x00
    };
    std::FILE* file = std::fopen(path.data(), "rb");
    if (!file) return false;
    CC_SHA256_CTX context;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH], buffer[65536];
    bool ok = CC_SHA256_Init(&context) == 1;
    size_t count;
    while (ok && (count = std::fread(buffer, 1, sizeof(buffer), file)) != 0)
        ok = CC_SHA256_Update(&context, buffer, static_cast<CC_LONG>(count)) == 1;
    ok = ok && std::feof(file) && !std::ferror(file) && CC_SHA256_Final(digest, &context) == 1;
    if (std::fclose(file) != 0) ok = false;
    if (!ok || std::memcmp(digest, expected, sizeof(expected)) != 0) return false;
    titan::game = reinterpret_cast<const uint8_t*>(header);
    return true;
}

static void smokeAtExit() {
    if (!titan::smokeLuau()) {
        titan::installCrusherBackend(nullptr, "embedded Luau VM check failed");
        std::fprintf(stderr, "Titan: embedded Luau VM failed; bootstrap not ready\n");
    } else {
        std::fprintf(stderr, "Titan: embedded Luau VM passed\n");
        std::fprintf(stderr, "Titan: ready for Dirt Town 25c710534b58 (bootstrap only)\n");
    }
}

__attribute__((constructor)) static void start() {
    if (!supportedGame()) {
        std::fprintf(stderr, "Titan: unsupported executable; bootstrap disabled\n");
        return;
    } else if (!titan::installLuau(titan::game)) {
        std::fprintf(stderr, "Titan: Luau installation failed; bootstrap not ready\n");
        return;
    }
    titan::installCrusherBackend(&titan::gameBackend());
    if (!titan::installPhysics(titan::game)) {
        titan::installCrusherBackend(nullptr, "physics installation failed");
        std::fprintf(stderr, "Titan: physics installation failed; bootstrap not ready\n");
        return;
    }
    std::fprintf(stderr, "Titan: ARM64 callbacks installed\n");
    const bool smoke = *_NSGetArgc() == 2 && std::strcmp((*_NSGetArgv())[1], "--version") == 0;
    if (smoke && std::atexit(smokeAtExit) != 0) {
        titan::installCrusherBackend(nullptr, "could not register Luau VM check");
        std::fprintf(stderr, "Titan: could not register Luau VM check; bootstrap not ready\n");
    }
    if (!smoke) {
        const auto& config = titan::settings();
        if (config.trackedEnabled) {
            std::fprintf(stderr,
                "Titan: configured targets: Titan speed=%.3g conveyor=%.3g yield=%.3g; "
                "Tracked speed=%.3g yield=%.3g; stats=%s\n",
                config.titanSpeed, config.titanConveyor, config.titanYield,
                config.trackedSpeed, config.trackedYield, config.processingStats ? "on" : "off");
        } else {
            std::fprintf(stderr,
                "Titan: configured targets: Titan speed=%.3g conveyor=%.3g yield=%.3g; "
                "Tracked=off; stats=%s\n",
                config.titanSpeed, config.titanConveyor, config.titanYield,
                config.processingStats ? "on" : "off");
        }
    }
}
