#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace vidance {

inline constexpr uint64_t kEvalPoseRva = 0x04DA5740u;
inline constexpr uint8_t kEvalPoseStart[12] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53
};

struct GameImageInfo {
    uintptr_t base = 0;
    size_t size = 0;
    std::string pdb_name;
    bool found = false;
    bool manually_mapped = false;
};

// Verifies `expected[0..len)` at `base + rva` safely under VEH fault protection.
bool verify_signature(uintptr_t base, uint64_t rva, const uint8_t* expected, size_t len);

// Port-agnostic GTA VI 1.0.2.1 image locator (zero VISE / zero ViceHook dependency).
// Enumerates loaded process modules, inspects PE headers + CodeView RSDS PDB name
// (`game_*_master.pdb`, case-insensitive, SizeOfImage >= 64 MB), with fallback to the
// largest module >= 64 MB matching `kEvalPoseStart` at RVA `0x04DA5740`.
// If neither path matches, poll for a manually mapped 1.0.2.1 image with the
// same pose signature on an executable page (CNF 2.0, at most once per second).
GameImageInfo locate_game_image();

} // namespace vidance
