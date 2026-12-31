#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// android: COOPERATIVE LAN, two players, each on its own device and its own full screen.
// The Select Mode popup's third option opens the window (graphics.cpp); the session itself
// is the game's own system link, driven by online_session_probe.cpp.
namespace darkwatch::lan {
// where logs go: the Darkwatch folder on shared storage when it is writable, so an
// ftp or file manager can reach them (Android/data is closed to both on Android 11+)
std::filesystem::path LogDir();
// this device's Wi-Fi address, for the joining player to type; empty without one
std::string LocalIp();
// the lobby beacon, apart from the game's own system link: the host announces its profile name
// once a second on UDP 9157 and the joining window lists who answers, so a player picks a name
void Advertise(bool on);
void SetAdvertisedName(const std::string& name);
struct Host { std::string ip, name; };
void Search(bool on);
std::vector<Host> Hosts();
// the other device, for direct signals (the joiner's chosen host; the host learns it from the search)
void SetPeer(const std::string& ip);
// signals beside the game's own link (UDP 9158): a movie skipped on one device skips it on the other
void Signals(bool on);
void SendSkip();
bool TakeRemoteSkip();
}

// role 1 hosts, 2 joins (at app::Settings::join_ip, or by broadcast when it is empty)
bool DarkwatchLanStart(int role);
// android debug (autolan.txt): the chapter, and the area inside it, the next session opens; both devices must ask for
// the same. False for a pair the game does not have. Without it, chapter 1 from its start.
bool DarkwatchLanSetChapter(const std::string& level, const std::string& slot);
void DarkwatchLanStatus(int& phase, unsigned& members, bool& loading, bool& failed);
void DarkwatchLanCancel();
// the lobby once both are in: the characters page (open, on both), READY of each, then the host choosing the chapter
struct DarkwatchLanLobby { bool open = false, choosing = false, ready = false, peer_ready = false; int character = 0, peer_character = 0; };
DarkwatchLanLobby DarkwatchLanGetLobby();
void DarkwatchLanLobbyOpen(bool open);          // host
void DarkwatchLanLobbyChoosing(bool choosing);  // host
void DarkwatchLanLobbyReady(bool ready);
void DarkwatchLanLobbyCharacter(int character);
// the host has chosen and both phones hold the choice: the level is about to load, nothing left to cancel
bool DarkwatchLanStarting();
// profile names: this device's and the other player's, once the session knows them
void DarkwatchLanNames(std::string& local, std::string& peer);
// host only: begin the campaign once the client is in (the INICIAR button)
void DarkwatchLanRequestStart();
bool DarkwatchLanStartRequested();
// an agreement between the two devices broke where the game cannot go on: back to the launcher, which says so
[[noreturn]] void DarkwatchLanStopped(const char* where, unsigned reason);
// once: the session ended after both players were in (the other device failed or left)
bool DarkwatchLanTakePeerLost();
