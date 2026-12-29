// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
//
// Linux hub: --reset-web-password. The web page is the only way to run such a hub without a terminal, so a lost or
// missing password can always be replaced on the computer itself.
#pragma once
#include <string>

namespace sb_hub_gui {
namespace hub_webpw {

// What the operator types to run the command. For the web page the program's folder is only shown when it is a
// standard one.
std::string command(bool forWebPage);

// Asks for the new password (twice, not shown; one line when it is piped in), writes it to the settings file and
// restarts the hub's service. Returns the exit code.
int reset(int argc, char* argv[]);

// One line from the terminal (not shown while typed) or from a pipe. False at the end of the input.
bool readHidden(const char* prompt, std::string& line);

}
}
