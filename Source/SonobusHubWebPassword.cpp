// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
// See SonobusHubWebPassword.h
#include "SonobusHubWebPassword.h"
#include "SonobusHubRename.h"
#include "SonobusHubSettings.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <set>
#include <vector>
#include <pwd.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

namespace sb_hub_gui {
namespace hub_webpw {
namespace hs = hub_settings;

namespace {

juce::String realPath(const juce::String& path) {
    char* r = ::realpath(path.toRawUTF8(), nullptr);
    const juce::String out = r ? juce::String::fromUTF8(r) : juce::String();
    ::free(r);
    return out;
}
juce::String ownProgram() { return realPath("/proc/self/exe"); }

// ─── The services that run a hub, from their unit files ───
struct Unit {
    juce::String name, file, user;
    juce::StringArray command;   // the program and its arguments
    bool has(const char* option) const { return command.contains(option); }
    juce::File settings() const {
        const int i = command.indexOf("--settings-file");
        if (i > 0 && i + 1 < command.size() && juce::File::isAbsolutePath(command[i + 1])) return juce::File(command[i + 1]);
        const struct passwd* pw = user.isEmpty() ? ::getpwuid(0)
                                : user.containsOnly("0123456789") ? ::getpwuid((uid_t) user.getIntValue()) : ::getpwnam(user.toRawUTF8());
        if (!pw) return {};
        return juce::File(juce::String::fromUTF8(pw->pw_dir)).getChildFile(".config/SonoBus RP Hub/hub_settings.json");
    }
};
juce::StringArray splitCommand(const juce::String& text) {
    juce::StringArray out;
    juce::String cur;
    juce::juce_wchar quote = 0;
    bool any = false;
    for (auto p = text.getCharPointer(); !p.isEmpty(); ++p) {
        const juce::juce_wchar c = *p;
        if (quote != 0) { if (c == quote) quote = 0; else cur << juce::String::charToString(c); }
        else if (c == '"' || c == '\'') { quote = c; any = true; }
        else if (c == ' ' || c == '\t') { if (any) out.add(cur); cur.clear(); any = false; }
        else { cur << juce::String::charToString(c); any = true; }
    }
    if (any) out.add(cur);
    return out;
}
std::vector<Unit> hubUnits() {
    std::vector<Unit> out;
    std::set<juce::String> seen;
    for (const char* folder : { "/etc/systemd/system", "/usr/lib/systemd/system", "/lib/systemd/system" }) {
        auto files = juce::File(folder).findChildFiles(juce::File::findFiles, false, "*.service");
        files.sort();
        for (const auto& f : files) {
            if (!seen.insert(f.getFileName()).second) continue;   // the first folder wins, as in systemd
            Unit u;
            u.name = f.getFileNameWithoutExtension();
            u.file = f.getFullPathName();
            juce::String text = f.loadFileAsString();
            auto more = juce::File(u.file + ".d").findChildFiles(juce::File::findFiles, false, "*.conf");
            more.sort();
            for (const auto& m : more) text << "\n" << m.loadFileAsString();
            juce::String exec;
            for (auto line : juce::StringArray::fromLines(text.replace("\\\n", " "))) {
                line = line.trim();
                if (line.startsWith("ExecStart=")) exec = line.fromFirstOccurrenceOf("=", false, false).trim();
                else if (line.startsWith("User=")) u.user = line.fromFirstOccurrenceOf("=", false, false).trim();
            }
            u.command = splitCommand(exec.trimCharactersAtStart("-@:+!"));
            if (u.command.size() > 0 && hub_rename::isHubProgram(juce::File::createFileWithoutCheckingPath(u.command[0]).getFileName().toStdString())) out.push_back(u);
        }
    }
    return out;
}

int run(const juce::StringArray& command) {
    juce::ChildProcess p;
    if (!p.start(command)) return -1;
    p.readAllProcessOutput();
    p.waitForProcessToFinish(60000);
    return p.isRunning() ? -1 : (int) p.getExitCode();
}

int refuse(const juce::String& why) { std::cerr << why << "\n"; return 1; }

struct termios gTerminal;
void restoreTerminal(int sig) {   // Ctrl-C while the typing is hidden
    ::tcsetattr(STDIN_FILENO, TCSANOW, &gTerminal);
    ::_exit(128 + sig);
}

}

bool readHidden(const char* prompt, std::string& line) {
    line.clear();
    const bool terminal = ::isatty(STDIN_FILENO) && ::tcgetattr(STDIN_FILENO, &gTerminal) == 0;
    auto oldInt = SIG_DFL, oldTerm = SIG_DFL;
    if (terminal) {
        fputs(prompt, stdout); fflush(stdout);
        oldInt = ::signal(SIGINT, restoreTerminal);
        oldTerm = ::signal(SIGTERM, restoreTerminal);
        struct termios hidden = gTerminal;
        hidden.c_lflag &= ~(tcflag_t) ECHO;
        ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden);
    }
    const bool got = (bool) std::getline(std::cin, line);
    if (terminal) {
        ::tcsetattr(STDIN_FILENO, TCSANOW, &gTerminal);
        ::signal(SIGINT, oldInt);
        ::signal(SIGTERM, oldTerm);
        fputs("\n", stdout); fflush(stdout);
    }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return got || !line.empty();
}

std::string command(bool forWebPage) {
    const juce::String self = ownProgram(), name = juce::File::createFileWithoutCheckingPath(self).getFileName();
    juce::String program = self.containsChar(' ') ? "\"" + self + "\"" : self;
    for (const char* folder : { "/usr/local/bin/", "/usr/bin/" })   // sudo finds it there without its folder
        if (self.isNotEmpty() && realPath(folder + name) == self) program = name;
    if (forWebPage && program != name && !self.startsWith("/opt/sonobus-rp-hub/") && !self.startsWith("/usr/")) program = "./" + name;
    return ("sudo " + program + " --reset-web-password").toStdString();
}

int reset(int argc, char* argv[]) {
    juce::File file;
    int newPort = -1;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--reset-web-password") continue;
        if (arg == "--settings-file" && i + 1 < argc) { file = juce::File::getCurrentWorkingDirectory().getChildFile(juce::String::fromUTF8(argv[++i])); continue; }
        if (arg == "--web-port" && i + 1 < argc) {
            newPort = std::atoi(argv[++i]);
            if (newPort < 1 || newPort > 65535) return refuse("--web-port must be 1..65535.");
            continue;
        }
        return refuse("--reset-web-password goes with --settings-file <path> and --web-port <port> only. The password itself is asked for, never given on the command line.");
    }

    // Which hub: the file given, or the one of the service that runs this program.
    const auto units = hubUnits();
    if (file == juce::File()) {
        std::set<juce::String> own, any;
        const juce::String self = ownProgram();
        for (const auto& u : units) {
            const juce::File f = u.settings();
            if (f == juce::File()) continue;
            any.insert(f.getFullPathName());
            if (realPath(u.command[0]) == self) own.insert(f.getFullPathName());
        }
        const auto& found = own.empty() ? any : own;
        if (found.size() > 1) {
            std::cerr << "More than one hub service runs on this computer. Name the one you mean:\n";
            for (const auto& f : found) std::cerr << "  " << command(false) << " --settings-file \"" << f << "\"\n";
            return 1;
        }
        file = found.empty() ? hs::defaultFile() : juce::File(*found.begin());
    }
    const juce::String path = file.getFullPathName();
    struct stat st;
    if (::stat(path.toRawUTF8(), &st) != 0) {
        if (errno == EACCES) return refuse("No permission to read " + path + ". Run it as an administrator: " + command(false));
        return refuse("There is no hub settings file at " + path + ". Set the hub up first (--setup), or name its file with --settings-file <path>.");
    }
    if (::access(path.toRawUTF8(), R_OK | W_OK) != 0 || ::access(file.getParentDirectory().getFullPathName().toRawUTF8(), W_OK | X_OK) != 0)
        return refuse("No permission to change " + path + ". Run it as an administrator: " + command(false));

    hs::useSettingsFolderAsDataDir(file);
    const bool stage = hs::isStage();
    const juce::File mainFolder = stage ? hs::stageMainFolder() : file.getParentDirectory();
    const Unit* unit = nullptr;
    for (const auto& u : units) {
        const juce::File f = u.settings();
        if (f != juce::File() && (realPath(f.getFullPathName()) == realPath(path) || (stage && f.getParentDirectory() == mainFolder))) { unit = &u; break; }
    }
    if (unit && !stage) {
        if (unit->has("--no-settings")) return refuse("The service " + unit->name + " runs the hub without a settings file (--no-settings in " + unit->file + "). Set --web-password there.");
        if (unit->has("--web-password")) return refuse("The service " + unit->name + " gives the web password on its command line, which wins over the settings file. Change it, or take it out, in " + unit->file + ".");
    }

    HubLaunchArgs a;
    std::string err;
    if (!hs::load(file, a, err)) return refuse(path + " cannot be read: " + err);

    std::cout << "New web page password for the hub \"" << a.groupName << "\" (" << path << ")" << std::endl;
    const bool terminal = ::isatty(STDIN_FILENO) != 0;
    std::string pw, again;
    for (;;) {
        if (!readHidden("New web page password: ", pw)) return refuse("No password was given. Nothing was changed.");
        if (!terminal) { if (pw.empty()) return refuse("The password is empty. Nothing was changed."); break; }
        if (pw.empty()) { std::cout << "The password cannot be empty." << std::endl; continue; }
        if (!readHidden("The same password again: ", again)) return refuse("No password was given. Nothing was changed.");
        if (pw == again) break;
        std::cout << "The two are not the same. Try again." << std::endl;
    }

    a.webPassword = pw;
    if (newPort > 0) a.webPort = newPort;
    if (!hs::save(file, a, err)) return refuse("Nothing was changed: " + err);
    // As it was: same owner, same access, except that nobody else on this computer may read the passwords.
    if ((::geteuid() == 0 && ::chown(path.toRawUTF8(), st.st_uid, st.st_gid) != 0) || ::chmod(path.toRawUTF8(), (st.st_mode & 0770) | 0600) != 0)
        std::cerr << "Warning: the owner or access of " << path << " could not be kept.\n";
    std::cout << "The new web page password is saved.\n";

    if (a.webPort <= 0)
        std::cout << "The web page of this hub is turned off (web_port 0). To turn it on, run this again with --web-port 18080.\n";
    if (stage) {
        std::cout << "It counts after this stage restarts. On the main hub's web page, under Other stages: Stop, then Start.\n";
        if (unit) std::cout << "Or restart the main hub with all its stages: sudo systemctl restart " << unit->name << "\n";
        return 0;
    }
    const auto folders = mainFolder.getChildFile("stages").findChildFiles(juce::File::findDirectories, false);
    for (const auto& d : folders) {
        HubLaunchArgs s;
        std::string ignored;
        const juce::File f = d.getChildFile("hub_settings.json");
        if (hs::load(f, s, ignored) && s.webPassword.empty() && s.webPort > 0)
            std::cout << "The stage \"" << s.groupName << "\" has no web page password yet: " << command(false) << " --settings-file \"" << f.getFullPathName() << "\"\n";
    }

    const juce::String counts = "It counts after the hub restarts";
    if (!unit || !juce::File("/run/systemd/system").isDirectory()) {
        std::cout << counts << ". If it is running, stop it and start it the way you usually do.\n";
        return 0;
    }
    const juce::String restart = "systemctl restart " + unit->name;
    if (::geteuid() != 0) { std::cout << counts << ": sudo " << restart << "\n"; return 0; }
    if (run({ "systemctl", "is-active", "--quiet", unit->name }) != 0) {
        std::cout << "The hub is not running. Start it: sudo systemctl start " << unit->name << "\n";
        return 0;
    }
    if (terminal) {
        std::string answer;
        fputs("Restart the hub now? Players on the stage are away for a few seconds. [Y/n] ", stdout); fflush(stdout);
        if (!std::getline(std::cin, answer) || (!answer.empty() && answer[0] != 'y' && answer[0] != 'Y')) {
            std::cout << counts << ": sudo " << restart << "\n";
            return 0;
        }
    }
    if (run({ "systemctl", "restart", unit->name }) != 0) return refuse("The password is saved, but the hub could not be restarted. Run: sudo " + restart);
    std::cout << "The hub is restarted.";
    if (a.webPort > 0) std::cout << " Sign in on its web page, port " << a.webPort << ", with the new password (any user name).";
    std::cout << "\n";
    return 0;
}

}
}
