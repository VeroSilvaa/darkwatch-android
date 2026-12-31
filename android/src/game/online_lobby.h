#pragma once
#include <cstdint>
struct X86Context;
// The host's choice for the campaign about to start, as one word both phones hold: 0 = none yet.
// host: what was chosen; client: what came from the host. Each sends its own beside the characters.
uint32_t DarkwatchOnlineLobbyWord();
void DarkwatchOnlineLobbyReceive(uint32_t word, unsigned ordinal);
void DarkwatchOnlineLobbyReset();
// the host's word is the client's too: the campaign can start
bool DarkwatchOnlineLobbyAgreed();
// each phone's place in the lobby (characters open, READY, choosing) and the characters, sent the same way
uint32_t DarkwatchOnlineLobbyStatus();
void DarkwatchOnlineLobbyStatusReceive(uint32_t word, unsigned ordinal);
void DarkwatchOnlineLobbyCharacters(uint32_t mine, uint32_t theirs);
int DarkwatchOnlineLobbyWantedCharacter();  // -1, or once the character the player moved to
// host: the difficulty page is loading the level (C58BB from E90A7): taken as the choice for both, nothing loads yet
bool DarkwatchOnlineLobbyTake(const X86Context& ctx, uint8_t* base);
// host, on the guest thread: the game's chapter page opened over Main, the page on top closed, or Main put back once the
// difficulty page has closed them all; false while the frontend is still changing pages
enum class LobbyPage { Chapters, Close, Main };
bool DarkwatchOnlineLobbyPage(uint8_t* base, LobbyPage what);
unsigned DarkwatchOnlineLobbyPages(const uint8_t* base);  // pages open, 0 once a level was chosen
// both phones, just before the level loads: profile and difficulty made ready. The level and area to load
bool DarkwatchOnlineLobbyApply(const X86Context& ctx, uint8_t* base, uint32_t game, uint32_t profile,
                               const char*& level, const char*& slot);
