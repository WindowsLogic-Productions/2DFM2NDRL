// The RNG seed each netplay battle starts from.
//
// Until 0.2.92 every battle started from the constant 0x12345678
// (Netplay_TestBattleSeed), pinned at battle start so both peers agree. Both
// peers did agree, but so did every match: anything a game draws from the
// gameplay RNG as a battle starts came out the same each time. pkmncc's stage
// scripts pick a random song, and online every stage played one song only
// (Vikerkaar, 2026-11-14: editing the random script in the 2DFM editor only
// changed WHICH song it was stuck on). In-match random moves likewise replayed
// the same sequence from the same inputs.
//
// Now the host mints a fresh seed at battle entry (Netplay_SignalBattleEntry,
// before its HOST_CONFIG push) and the guest adopts it from HOST_CONFIG. The
// seed is part of Netplay_MatchSettingsDigest, so the battle-entry barrier
// holds until both peers announce the same one: a lost packet becomes a wait,
// never a split start. Replays and spectators are unaffected: the battle-start
// PIN_RNG op and the MATCH_START header already record the seed actually used.
//
// FM2K_TEST_BATTLE_SEED=<n> pins every battle to n (harness determinism), and
// FM2K_MATCH_SEED=0 restores the constant (A/B lever).
#include "netplay.h"
#include "netplay_internal.h"
#include "../core/globals.h"   // g_player_index

#include <SDL3/SDL_log.h>
#include <cstdlib>
#include <random>
#include <windows.h>

namespace {

uint32_t s_battle_seed = 0;   // 0 = none agreed yet: the constant applies

bool MatchSeedOn() {
    static int s_on = -1;
    if (s_on < 0) {
        const char* pin = std::getenv("FM2K_TEST_BATTLE_SEED");
        const char* v   = std::getenv("FM2K_MATCH_SEED");
        s_on = ((pin && *pin) || (v && v[0] == '0')) ? 0 : 1;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
            "[MATCH-SEED] per-match battle seed %s", s_on ? "on"
            : (pin && *pin) ? "OFF (FM2K_TEST_BATTLE_SEED pins every battle)"
                            : "OFF (FM2K_MATCH_SEED=0)");
    }
    return s_on == 1;
}

}  // namespace

uint32_t Netplay_BattleSeed() {
    return (MatchSeedOn() && s_battle_seed != 0) ? s_battle_seed
                                                 : Netplay_TestBattleSeed();
}

uint32_t Netplay_AnnouncedBattleSeed() {
    return MatchSeedOn() ? s_battle_seed : 0;
}

void Netplay_MintBattleSeed() {
    if (!MatchSeedOn() || g_player_index != 0) return;
    std::random_device rd;
    uint32_t s = rd() ^ (uint32_t)GetTickCount() ^ (s_battle_seed * 0x9E3779B9u);
    if (s == 0) s = 1;   // 0 = unset on the wire
    s_battle_seed = s;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
        "[MATCH-SEED] host minted battle seed 0x%08X", s);
}

void Netplay_AdoptBattleSeed(uint32_t seed) {
    if (!MatchSeedOn() || seed == 0 || g_player_index == 0) return;
    if (seed == s_battle_seed) return;
    s_battle_seed = seed;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
        "[MATCH-SEED] adopted the host's battle seed 0x%08X", seed);
}
