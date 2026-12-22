// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
//
// The hub as a Windows service: it starts with the computer, with nobody signed in, and is started again when it
// stops. The service process only supervises: it runs the hub as a child without a window, in the data folder
// the service was installed with, and the hub is managed on its web page.

#pragma once

#if defined(_WIN32)

#include "JuceHeader.h"

namespace sb_hub_gui {
namespace hub_service {

// --install-service: creates and starts the service for the hub whose settings file is given. Asks for an
// administrator when needed. Returns the process exit code.
// The service runs as its own account without rights ("NT SERVICE\SonoBusRPHub"). While it is installed, the
// program folder is for administrators and the service to change, the data folder for `forUser` (a SID; empty =
// the caller), administrators and the service. --remove-service puts both folders' rights back.
int install(const juce::File& settingsFile, bool elevatedAlready, const juce::String& forUser);
// --remove-service: stops and deletes the service. The firewall rule stays (the hub with a window uses it too).
int remove(bool elevatedAlready);
// --service: the entry point Windows starts. Returns when the service has stopped.
int run(int argc, char* argv[]);
// True while the service runs the hub of this data folder.
bool runsFolder(const juce::File& dataFolder);
// A hub started with a window while the service runs the same hub: says so, offers the web page.
void tellWindowUser(int webPort);

} // namespace hub_service
} // namespace sb_hub_gui

#endif
