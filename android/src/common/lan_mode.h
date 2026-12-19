#pragma once
#include <filesystem>
#include <string>

// android: COOPERATIVE LAN, two players, each on its own device and its own full screen.
// The Select Mode popup's third option opens the window (graphics.cpp); the session itself
// is the game's own system link, driven by online_session_probe.cpp.
namespace darkwatch::lan {
// where logs go: the Darkwatch folder on shared storage when it is writable, so an
// ftp or file manager can reach them (Android/data is closed to both on Android 11+)
std::filesystem::path LogDir();
// this device's Wi-Fi address, for the joining player to type; empty without one
std::string LocalIp();
}

// role 1 hosts, 2 joins (at app::Settings::join_ip, or by broadcast when it is empty)
bool DarkwatchLanStart(int role);
void DarkwatchLanStatus(int& phase, unsigned& members, bool& loading, bool& failed);
void DarkwatchLanCancel();
