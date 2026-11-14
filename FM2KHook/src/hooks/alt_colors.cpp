#include "alt_colors.h"

#include <MinHook.h>
#include <SDL3/SDL.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <windows.h>

#include "../core/globals.h"
#include "alt_colors_math.h"

namespace {

// void __cdecl AssignPlayerColor(int slot, int input)
//   arg1 = char-slot index, arg2 = engine input word. Confirmed by
//   disassembly: `mov eax,[esp+8]` reads the input BEFORE the three pushes,
//   and `mov edi,[esp+0x10]` reads the slot AFTER them.
using AssignPlayerColorFn = void(__cdecl*)(int, int);
AssignPlayerColorFn original_AssignPlayerColor = nullptr;

using fm2k::altcolor::kColours;
using fm2k::altcolor::kFn1;
using fm2k::altcolor::kFn2;

inline uint32_t* SlotColour(int slot) {
    return (uint32_t*)(FM2K::ADDR_CHARSLOT0_COLOR_PICK +
                       FM2K::CHARSLOT_STRIDE * (size_t)slot);
}

// Which character a slot picked, or -1 when we cannot say. 1v1 VS pins
// slot[0]=P1 and slot[1]=P2; team modes spread 0..3 / 4..7 across slots the
// 1v1 character grid does not describe, so we answer -1 and the rule falls
// back to the engine's stricter behaviour.
// Which character each slot is on, remembered as the slot confirms.
//
// Measured at confirm time on 2026-09-05: the team history arrays
// (0x47006C / 0x47007C) and the lock counts (0x4700EC / 0x4700F0) are all
// still ZERO, so they cannot answer this yet -- but the 1v1 character grid
// is live and correct, and slots confirm one at a time. So read the grid for
// the slot being confirmed and keep it. That works for 1v1, team modes and
// any extended team count, without needing the slot-to-player layout for
// anything except which half of the grid to read.
int g_slot_char[kColours] = {-1, -1, -1, -1, -1, -1, -1, -1};

inline bool SlotBelongsToP1(int slot) {
    // 1v1 pins slot0=P1, slot1=P2. Team modes use 0..3 for P1 and 4..7 for
    // P2 (globals.h). g_game_mode_flag: 1 = VS, 2 = team.
    const uint32_t mode_flag = *(const uint32_t*)FM2K::ADDR_GAME_MODE_FLAG;
    return (mode_flag == 2u) ? (slot < 4) : (slot == 0);
}

inline void RememberSlotChar(int slot) {
    if (slot < 0 || slot >= kColours) return;
    g_slot_char[slot] = (int)*(const uint32_t*)(
        SlotBelongsToP1(slot) ? FM2K::ADDR_P1_SELECTED_CHAR
                              : FM2K::ADDR_P2_SELECTED_CHAR);
}

inline int SlotChar(int slot) {
    return (slot >= 0 && slot < kColours) ? g_slot_char[slot] : -1;
}

void AssignWithCollisionRule(int slot, int desired) {
    RememberSlotChar(slot);
    int colours[kColours], chars[kColours];
    for (int i = 0; i < kColours; ++i) {
        colours[i] = (int)*SlotColour(i);
        chars[i]   = SlotChar(i);
    }
    const int got = fm2k::altcolor::Resolve(slot, desired, colours, chars,
                                            kColours);
    if (got < 0) return;                       // no free colour -- leave it
    if (*SlotColour(slot) == (uint32_t)got) return;
    // Log only on a CHANGE: this can be called on several frames while a
    // confirm is held, and hook logging is synchronous.
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
        "[ALTCOLOR] slot=%d char=%d asked=%d got=%d%s",
        slot, chars[slot], desired, got,
        (got != desired) ? " (bumped -- same char had it)" : "");
    *SlotColour(slot) = (uint32_t)got;
}

void __cdecl Hook_AssignPlayerColor(int slot, int input) {
    if (slot < 0 || slot >= kColours || !original_AssignPlayerColor) {
        if (original_AssignPlayerColor) original_AssignPlayerColor(slot, input);
        return;
    }
    // We take over the whole assignment rather than post-correcting the
    // engine's: it is a short, fully understood function (ladder, collision
    // scan, one store, nothing else), and letting it write first then
    // overwriting would make two different colours briefly visible to
    // anything reading the slot in between.
    AssignWithCollisionRule(slot,
        fm2k::altcolor::LadderColour((uint16_t)input));
}

// THE BATTLE-SPAWN COLOUR DEDUPE (tester 2026-11-14: "it's fixed in menus but
// not in-game"). The player-spawn script op runs its own "pick a colour nobody
// else uses" loop at battle start (decomp sim/vm/vm.c:185, stock exe
// 0x41206D..0x4120BC), comparing ONLY the colour. So after the CSS rule above
// let two different characters share a palette, the spawn bumped the second
// one anyway. The loop body at 0x412082 is `mov edi,1` (= taken) reached when
// slot ecx != the spawning player and slot ecx holds the same colour; we jump
// to a stub that sets it only when slot ecx also holds the SAME character file
// (giPlayerFileIndices @ 0x4CF9E0, one int per slot), the CSS rule's
// condition. Registers at the site: esi = the spawning object (+0x156 its
// player slot), ecx = the slot scanned, edi = the taken flag. Deterministic
// and identical on both peers (same build), so rollback and replays agree;
// games that already patched this byte (MLP: mov edi,0) are left alone.
constexpr uintptr_t kSpawnTakenSite = 0x412082;
constexpr uintptr_t kSpawnTakenNext = 0x412087;
constexpr uint8_t   kSpawnTakenBytes[5] = {0xBF, 0x01, 0x00, 0x00, 0x00};

}  // namespace

extern "C" void AltColors_SpawnDedupeStub();
__asm__(
    ".text\n"
    ".globl _AltColors_SpawnDedupeStub\n"
    "_AltColors_SpawnDedupeStub:\n"
    "    pushl %ebx\n"
    "    movl  0x156(%esi), %ebx\n"          // the spawning player's slot
    "    movl  0x4CF9E0(,%ebx,4), %ebx\n"    // its character file
    "    cmpl  0x4CF9E0(,%ecx,4), %ebx\n"    // the scanned slot's file
    "    popl  %ebx\n"
    "    jne   1f\n"
    "    movl  $1, %edi\n"                   // same character, same colour: taken
    "1:\n"
    "    pushl $0x412087\n"
    "    ret\n");

namespace {
bool g_spawn_patched = false;

bool PatchSpawnDedupe() {
    uint8_t* p = reinterpret_cast<uint8_t*>(kSpawnTakenSite);
    if (std::memcmp(p, kSpawnTakenBytes, sizeof(kSpawnTakenBytes)) != 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
            "AltColors: spawn colour dedupe @0x%08X is not stock (%02X %02X %02X %02X %02X), left alone",
            (unsigned)kSpawnTakenSite, p[0], p[1], p[2], p[3], p[4]);
        return false;
    }
    static_assert(kSpawnTakenNext == kSpawnTakenSite + 5, "stub returns past the patched insn");
    const intptr_t rel = reinterpret_cast<intptr_t>(&AltColors_SpawnDedupeStub)
                       - static_cast<intptr_t>(kSpawnTakenSite + 5);
    DWORD old = 0;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) return false;
    p[0] = 0xE9;
    std::memcpy(p + 1, &rel, 4);
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    g_spawn_patched = true;
    return true;
}

void UnpatchSpawnDedupe() {
    if (!g_spawn_patched) return;
    uint8_t* p = reinterpret_cast<uint8_t*>(kSpawnTakenSite);
    DWORD old = 0;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    std::memcpy(p, kSpawnTakenBytes, sizeof(kSpawnTakenBytes));
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    g_spawn_patched = false;
}
}  // namespace

namespace AltColors {

bool Install() {
    if constexpr (FM2K::kIsFM95 || FM2K::ADDR_CHARSLOT0_COLOR_PICK == 0) {
        return true;  // FM95 has its own palette select -- not wired here.
    } else {
        void* target = (void*)0x406F20;
        if (MH_CreateHook(target, (void*)&Hook_AssignPlayerColor,
                          (void**)&original_AssignPlayerColor) != MH_OK) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                "AltColors: MH_CreateHook(AssignPlayerColor @ 0x406F20) failed");
            return false;
        }
        if (MH_EnableHook(target) != MH_OK) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                "AltColors: MH_EnableHook failed");
            return false;
        }
        const bool spawn = std::getenv("FM2K_SPAWN_COLOR_SAME_CHAR_ONLY") == nullptr ||
                           std::getenv("FM2K_SPAWN_COLOR_SAME_CHAR_ONLY")[0] != '0';
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
            "AltColors: FN1/FN2 now select palettes 6 and 7; battle-spawn colour dedupe %s",
            !spawn ? "stock (FM2K_SPAWN_COLOR_SAME_CHAR_ONLY=0)"
                   : PatchSpawnDedupe() ? "same character only (patched 0x412082)" : "stock (site not patched)");
        return true;
    }
}

void Uninstall() {
    if constexpr (!FM2K::kIsFM95 && FM2K::ADDR_CHARSLOT0_COLOR_PICK != 0) {
        MH_DisableHook((void*)0x406F20);
        MH_RemoveHook((void*)0x406F20);
        UnpatchSpawnDedupe();
        original_AssignPlayerColor = nullptr;
    }
}

}  // namespace AltColors
