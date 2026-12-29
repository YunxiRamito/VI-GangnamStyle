#include "common/game_locator.hpp"
#include "common/fault_guard.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace vidance {

namespace {

constexpr size_t kMinGameImageSize = 64u * 1024u * 1024u; // 64 MB

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool matches_game_pdb_name(const std::string& raw_path) {
    if (raw_path.empty())
        return false;
    // Extract basename after last '/' or '\\'
    size_t slash = raw_path.find_last_of("\\/");
    std::string base = (slash == std::string::npos) ? raw_path : raw_path.substr(slash + 1);
    base = to_lower_ascii(std::move(base));
    // Expect "game_*_master.pdb"
    const std::string prefix = "game_";
    const std::string suffix = "_master.pdb";
    if (base.size() <= prefix.size() + suffix.size())
        return false;
    return base.compare(0, prefix.size(), prefix) == 0 &&
           base.compare(base.size() - suffix.size(), suffix.size(), suffix) == 0;
}

struct ModuleProbe {
    uintptr_t base = 0;
    size_t size = 0;
    std::string pdb_name;
    bool pdb_match = false;
};

bool probe_pe_module(HMODULE mod, ModuleProbe& out) {
    out = ModuleProbe{};
    const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
    if (base < 0x10000u)
        return false;

    IMAGE_DOS_HEADER dos{};
    if (!safe_read(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE)
        return false;
    if (dos.e_lfanew <= 0 || dos.e_lfanew > 0x400000)
        return false;

    IMAGE_NT_HEADERS64 nt{};
    if (!safe_read(base + static_cast<uintptr_t>(dos.e_lfanew), nt))
        return false;
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return false;

    const size_t img_size = nt.OptionalHeader.SizeOfImage;
    if (img_size < kMinGameImageSize)
        return false;

    out.base = base;
    out.size = img_size;

    // Inspect CodeView RSDS debug directory for PDB filename
    const IMAGE_DATA_DIRECTORY& dbg_dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    if (dbg_dir.VirtualAddress != 0 && dbg_dir.Size >= sizeof(IMAGE_DEBUG_DIRECTORY) &&
        static_cast<size_t>(dbg_dir.VirtualAddress) + dbg_dir.Size <= img_size) {
        const size_t count = std::min<size_t>(dbg_dir.Size / sizeof(IMAGE_DEBUG_DIRECTORY), 32u);
        for (size_t i = 0; i < count; ++i) {
            IMAGE_DEBUG_DIRECTORY entry{};
            const uintptr_t entry_addr = base + dbg_dir.VirtualAddress + i * sizeof(IMAGE_DEBUG_DIRECTORY);
            if (!safe_read(entry_addr, entry))
                break;
            if (entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry.AddressOfRawData == 0 || entry.SizeOfData < 25)
                continue;
            if (static_cast<size_t>(entry.AddressOfRawData) + 25u > img_size)
                continue;

            uint32_t sig = 0;
            if (!safe_read(base + entry.AddressOfRawData, sig) || sig != 0x53445352u) // "RSDS"
                continue;

            // RSDS header is 4 (sig) + 16 (GUID) + 4 (Age) = 24 bytes, followed by NUL-terminated UTF-8 path
            const size_t max_name = std::min<size_t>(entry.SizeOfData - 24u, 260u);
            char pdb_buf[264]{};
            if (!safe_read_bytes(base + entry.AddressOfRawData + 24u, pdb_buf, max_name))
                continue;
            pdb_buf[max_name] = '\0';
            out.pdb_name = pdb_buf;
            if (matches_game_pdb_name(out.pdb_name)) {
                out.pdb_match = true;
                break;
            }
        }
    }

    return true;
}

} // namespace

bool verify_signature(uintptr_t base, uint64_t rva, const uint8_t* expected, size_t len) {
    if (!base || !expected || len == 0 || len > 64)
        return false;
    uint8_t actual[64]{};
    if (!safe_read_bytes(base + static_cast<uintptr_t>(rva), actual, len))
        return false;
    return std::memcmp(actual, expected, len) == 0;
}

GameImageInfo locate_game_image() {
    GameImageInfo info{};
    fault_guard_install();

    HANDLE proc = GetCurrentProcess();
    DWORD needed = 0;
    std::vector<HMODULE> mods(256);
    if (!EnumProcessModules(proc, mods.data(), static_cast<DWORD>(mods.size() * sizeof(HMODULE)), &needed))
        return info;
    if (needed > mods.size() * sizeof(HMODULE)) {
        mods.resize(needed / sizeof(HMODULE) + 16);
        if (!EnumProcessModules(proc, mods.data(), static_cast<DWORD>(mods.size() * sizeof(HMODULE)), &needed))
            return info;
    }
    const size_t mod_count = needed / sizeof(HMODULE);

    std::vector<ModuleProbe> candidates;
    candidates.reserve(8);
    for (size_t i = 0; i < mod_count; ++i) {
        ModuleProbe p{};
        if (probe_pe_module(mods[i], p))
            candidates.push_back(std::move(p));
    }

    // Pass 1: prefer module with matching `game_*_master.pdb` AND valid `kEvalPoseStart` signature
    for (const auto& c : candidates) {
        if (c.pdb_match && c.size > kEvalPoseRva + sizeof(kEvalPoseStart) &&
            verify_signature(c.base, kEvalPoseRva, kEvalPoseStart, sizeof(kEvalPoseStart))) {
            info.base = c.base;
            info.size = c.size;
            info.pdb_name = c.pdb_name;
            info.found = true;
            return info;
        }
    }

    // Pass 2: fallback to largest module >= 64 MB whose RVA 0x04DA5740 matches kEvalPoseStart
    std::sort(candidates.begin(), candidates.end(),
              [](const ModuleProbe& a, const ModuleProbe& b) { return a.size > b.size; });
    for (const auto& c : candidates) {
        if (c.size > kEvalPoseRva + sizeof(kEvalPoseStart) &&
            verify_signature(c.base, kEvalPoseRva, kEvalPoseStart, sizeof(kEvalPoseStart))) {
            info.base = c.base;
            info.size = c.size;
            info.pdb_name = c.pdb_name;
            info.found = true;
            return info;
        }
    }

    return info;
}

} // namespace vidance
