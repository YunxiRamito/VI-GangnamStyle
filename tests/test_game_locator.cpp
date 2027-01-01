#include "common/game_locator.hpp"
#include "common/fault_guard.hpp"

#include <windows.h>
#include <cstdio>
#include <cstring>

namespace {

constexpr DWORD image_size = 184995840;

// A sparse PE fixture has only two committed pages. No executable game code
// or game installation is required, and the test never calls these bytes.
struct Fixture {
    unsigned char* base = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, image_size, MEM_RESERVE, PAGE_NOACCESS));
    IMAGE_NT_HEADERS64* nt = nullptr;
    unsigned char* pose = nullptr;

    ~Fixture() {
        if (base)
            VirtualFree(base, 0, MEM_RELEASE);
    }

    bool setup() {
        if (!base || !VirtualAlloc(base, 4096, MEM_COMMIT, PAGE_READWRITE))
            return false;
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 0x100;
        nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
        nt->FileHeader.TimeDateStamp = 0x6AF783D4;
        nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
        nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt->OptionalHeader.SizeOfImage = image_size;

        pose = base + vidance::kEvalPoseRva;
        if (!VirtualAlloc(pose, sizeof(vidance::kEvalPoseStart), MEM_COMMIT, PAGE_READWRITE))
            return false;
        std::memcpy(pose, vidance::kEvalPoseStart, sizeof(vidance::kEvalPoseStart));
        return true;
    }

    bool protect(DWORD protection) const {
        DWORD old = 0;
        return VirtualProtect(pose, sizeof(vidance::kEvalPoseStart), protection, &old) != 0;
    }
};

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (false)

int run() {
    Fixture data, wrong_build, wrong_signature, guarded;
    CHECK(data.setup() && wrong_build.setup() && wrong_signature.setup() && guarded.setup());
    wrong_build.nt->FileHeader.TimeDateStamp++;
    wrong_signature.pose[0] ^= 1;
    CHECK(wrong_build.protect(PAGE_EXECUTE_READ));
    CHECK(wrong_signature.protect(PAGE_EXECUTE_READ));
    CHECK(guarded.protect(PAGE_EXECUTE_READ | PAGE_GUARD));

    // Correct bytes in a data page, wrong build, wrong prologue and a guard
    // page must all be ignored. The guard must remain intact.
    CHECK(!vidance::locate_game_image().found);
    MEMORY_BASIC_INFORMATION region{};
    CHECK(VirtualQuery(guarded.pose, &region, sizeof(region)) == sizeof(region));
    CHECK((region.Protect & PAGE_GUARD) != 0);
    CHECK(data.protect(PAGE_EXECUTE_READ));
    Sleep(1100);
    const auto result = vidance::locate_game_image();
    CHECK(result.found && result.manually_mapped);
    CHECK(result.base == reinterpret_cast<uintptr_t>(data.base));
    CHECK(result.size == image_size);
    return 0;
}

} // namespace

int main() {
    vidance::fault_guard_install();
    const int status = run();
    vidance::fault_guard_uninstall();
    if (vidance::detail::g_veh_refs.load() != 0)
        return 1;
    return status;
}
