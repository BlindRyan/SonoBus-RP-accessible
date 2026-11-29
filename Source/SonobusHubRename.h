// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
//
// The hub's program is "sonobus-rp-hub" (it was "sonobus-hub"). A hub that updates itself from a version with the
// former name is started under that name once more; this is where it moves on to the present one.

#pragma once

#include <string>

namespace sb_hub_gui {
namespace hub_rename {

// True for the file name of the hub's program, present or former ("sonobus-rp-hub", "sonobus-hub.exe", ...).
bool isHubProgram(const std::string& fileName);

// First call in main(). Mac: a hub started through the former name continues as the present program.
void continueUnderOwnName(char* argv[]);

// A start that will run the hub (not --version, --setup or --help). Linux: a standard install under the former
// names moves to /opt/sonobus-rp-hub and the service sonobus-rp-hub; any other setup is left as it is. Windows: a
// start of sonobus-hub.exe is passed on to sonobus-rp-hub.exe. May not return.
void onStart(int argc, char* argv[]);

#if defined(_WIN32)
// Windows Firewall allows a program by its path. Looked at before the ports open; with `mayAsk` an administrator
// is asked once to allow this program.
void checkFirewall(bool mayAsk);
// The firewall part of the port check's local line.
std::string firewallText();
// The --allow-firewall command: adds the allow rule for this program, asking for an administrator when needed.
int allowInFirewall();
#endif

} // namespace hub_rename
} // namespace sb_hub_gui
