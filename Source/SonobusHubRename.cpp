// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
// SonobusHubRename: see SonobusHubRename.h

#include "SonobusHubCompat.h"
#include "SonobusHubRename.h"
#include "SonobusHubSettings.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <libproc.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <sys/param.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <objbase.h>
#include <oleauto.h>
#include <netfw.h>
#include <shellapi.h>
#include <shlobj.h>
#else
#include <unistd.h>
#endif

namespace sb_hub_gui {
namespace hub_rename {

static const char* const kFormer = "sonobus-hub";
static const char* const kPresent = "sonobus-rp-hub";

bool isHubProgram(const std::string& fileName) {
    std::string n = fileName;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char) std::tolower(c); });
    for (const char* tail : { " (deleted)", ".exe" })   // Linux marks a replaced program file; Windows has the extension
        if (const size_t len = strlen(tail); n.size() > len && n.compare(n.size() - len, len, tail) == 0) n.erase(n.size() - len);
    return n == kFormer || n == kPresent;
}

#if !defined(__APPLE__)
// One line for the operator: on the console (or the service journal) and in the hub's log.
static void note(const juce::String& text) {
    const juce::String line = "[HUB-RENAME] " + text + "\n";
    std::cout << line << std::flush;
    const juce::File log = hub_settings::defaultLogFile();
    if (log.getParentDirectory().isDirectory()) log.appendText(line, false, false, "\n");
}
#endif

// ─── Mac ──────────────────────────────────────────────────────────────────────
void continueUnderOwnName(char* argv[]) {
#if defined(__APPLE__)
    static const char* const kGuard = "SB_HUB_CONTINUED";
    char started[PATH_MAX] = {0};
    uint32_t size = sizeof(started);
    if (_NSGetExecutablePath(started, &size) != 0) return;
    char shown[2 * MAXCOMLEN + 1] = {0};
    proc_name(getpid(), shown, sizeof(shown));
    const char* slash = strrchr(started, '/');
    const bool former = strcmp(slash ? slash + 1 : started, kFormer) == 0 || strcmp(shown, kFormer) == 0;
    if (!former) { unsetenv(kGuard); return; }
    if (getenv(kGuard)) return;   // tried once already: run as started
    // The former name is a link to the program inside the same bundle.
    char real[PATH_MAX] = {0};
    if (!realpath(started, real)) return;
    std::string program(real);
    const size_t cut = program.rfind('/');
    if (cut == std::string::npos) return;
    program = program.substr(0, cut + 1) + kPresent;
    if (access(program.c_str(), X_OK) != 0) return;
    setenv(kGuard, "1", 1);
    argv[0] = program.data();
    execv(program.c_str(), argv);
    unsetenv(kGuard);   // could not: run as started
#else
    (void) argv;
#endif
}

// ─── Linux ────────────────────────────────────────────────────────────────────
#if !defined(__APPLE__) && !defined(_WIN32)

// Stops the former service, copies the install to the present names, starts the present service, and removes the
// former one only after the hub has stayed up. Any failed step puts the former service back. Runs outside the
// hub's own service, which it stops.
static const char* const kMoveScript = R"SH(#!/bin/sh
R='@ROOT@'; LOG='@LOG@'; MARK='@MARK@'
O=sonobus-hub; N=sonobus-rp-hub; U="$R/etc/systemd/system"
say() { echo "[HUB-RENAME] $*" >> "$LOG"; }
undo() {
  say "the move to $N did not work ($1): this hub keeps running as $O"
  systemctl disable --now $N.service >/dev/null 2>&1
  rm -rf "$U/$N.service" "$U/$N.service.d" "$R/opt/$N"
  echo "$1" > "$MARK"
  systemctl daemon-reload
  systemctl enable $O.service >/dev/null 2>&1
  systemctl start $O.service
  rm -f "$0"
  exit 1
}
systemctl stop $O.service
mkdir "$R/opt/$N" || undo "could not make /opt/$N"
cp -a "$R/opt/$O/." "$R/opt/$N/" || undo "could not copy /opt/$O"
rm -rf "$R/opt/$N/.sbrp-hub-update"
mv "$R/opt/$N/$O" "$R/opt/$N/$N" || undo "could not name the program"
[ -f "$R/opt/$N/$O.previous" ] && mv "$R/opt/$N/$O.previous" "$R/opt/$N/$N.previous"
sed -e "s#/opt/$O/$O#/opt/$N/$N#g" -e "s#/opt/$O#/opt/$N#g" "$U/$O.service" > "$U/$N.service" || undo "could not write the service"
if [ -d "$U/$O.service.d" ]; then cp -a "$U/$O.service.d" "$U/$N.service.d" || undo "could not copy the service's own settings"; fi
systemctl daemon-reload
systemctl disable $O.service >/dev/null 2>&1
systemctl enable $N.service >/dev/null 2>&1 || undo "could not enable the service"
systemctl start $N.service || undo "the service did not start"
sleep 5
systemctl is-active --quiet $N.service || undo "the hub did not stay up"
rm -f "$U/$O.service"; rm -rf "$U/$O.service.d"
for w in "$U"/?*.wants; do rm -f "$w/$O.service"; done
rm -rf "$R/opt/$O/.sbrp-hub-update"; rm -f "$R/opt/$O/$O" "$R/opt/$O/$O.previous" "$R/opt/$O/LICENSES-HUB.txt"
rmdir "$R/opt/$O" 2>/dev/null || say "other files are still in /opt/$O: that folder was left"
systemctl daemon-reload
say "this hub is now the service $N in /opt/$N (it was $O); settings and log are where they were"
rm -f "$0"
)SH";

// Why this install is not the standard one (empty = it is). `root` is empty outside tests.
static juce::String whyNotStandard(const juce::String& root, const juce::File& exe, const juce::File& marker) {
    const juce::String oldDir = "/opt/" + juce::String(kFormer);
    const juce::File units(root + "/etc/systemd/system");
    const juce::File unit = units.getChildFile(juce::String(kFormer) + ".service");
    if (geteuid() != 0 && root.isEmpty()) return "it does not run as root";
    if (exe != juce::File(root + oldDir + "/" + kFormer)) return "it is not installed in " + oldDir;
    bool ownService = false;
    for (const auto& line : juce::StringArray::fromLines(juce::File(root + "/proc/self/cgroup").loadFileAsString()))
        if (line.trim().endsWith("/" + juce::String(kFormer) + ".service")) ownService = true;
    if (!ownService) return "it was not started by the service " + juce::String(kFormer);
    if (marker.existsAsFile())
        return "an earlier try did not work (" + marker.loadFileAsString().trim() + "); delete \"" + marker.getFullPathName() + "\" to try again";
    if (!unit.existsAsFile()) return "its service file is not " + unit.getFullPathName();
    bool starts = false;
    for (const auto& raw : juce::StringArray::fromLines(unit.loadFileAsString())) {
        const juce::String line = raw.trim();
        if (line == "ExecStart=" + oldDir + "/" + kFormer + " --nogui") { starts = true; continue; }
        if (line.contains(oldDir) && line != "WorkingDirectory=" + oldDir) return "its service file was changed by hand";
    }
    if (!starts) return "its service file starts the hub another way";
    // The service's own extra settings come along, unless they name the folder or the program.
    for (const auto& f : units.getChildFile(juce::String(kFormer) + ".service.d").findChildFiles(juce::File::findFiles, false))
        if (const juce::String text = f.loadFileAsString(); text.contains(kFormer) || text.contains("ExecStart"))
            return "its service has extra settings that name the program (" + f.getFileName() + ")";
    // Another service that runs the same program would lose it.
    for (const auto& f : units.findChildFiles(juce::File::findFiles, true, "*")) {
        if (f.getFileName() == unit.getFileName() || f.getParentDirectory().getFileName() == juce::String(kFormer) + ".service.d") continue;
        if (!f.hasFileExtension("service;conf") || f.getSize() > 64 * 1024) continue;
        if (f.loadFileAsString().contains(oldDir + "/")) return "another service uses " + oldDir + " (" + f.getFileName() + ")";
    }
    if (juce::File(root + "/opt/" + kPresent).exists() || units.getChildFile(juce::String(kPresent) + ".service").exists())
        return "/opt/" + juce::String(kPresent) + " or its service is already there";
    if (hub_settings::dataDir().isAChildOf(juce::File(root + oldDir))) return "its settings are inside " + oldDir;
    return {};
}

static void moveStandardInstall(int argc, char* argv[]) {
    const juce::File exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    if (exe.getFileName() != kFormer) return;
    for (int i = 1; i < argc; ++i)   // a stage, or a hub somebody set up their own way
        if (const std::string a = argv[i]; a == "--settings-file" || a == "--no-settings") return;
    const char* test = std::getenv("SB_HUB_RENAME_TEST_ROOT");   // test only: a folder that stands for /
    const juce::String root = test ? test : "";
    const juce::File marker = hub_settings::dataDir().getChildFile("RENAME_FAILED");
    const juce::File log = hub_settings::defaultLogFile();
    juce::String why = whyNotStandard(root, exe, marker);
    if (why.isEmpty() && (root + log.getFullPathName() + marker.getFullPathName()).containsChar('\'')) why = "a folder name has a quote in it";
    if (why.isNotEmpty()) {
        note("the program and the service keep the name " + juce::String(kFormer) + ": " + why
             + ". It runs as before. (The present name is " + kPresent + "; a hub set up by hand is renamed by hand.)");
        return;
    }
    const juce::File script(root + "/run/" + kPresent + "-rename.sh");
    const juce::String text = juce::String(kMoveScript).replace("@ROOT@", root).replace("@LOG@", log.getFullPathName()).replace("@MARK@", marker.getFullPathName());
    if (!script.replaceWithText(text, false, false, "\n")) { note("could not write " + script.getFullPathName() + ": this hub keeps running as " + kFormer); return; }
    note("moving this hub to the service " + juce::String(kPresent) + " in /opt/" + kPresent + " (it restarts once more)");
    juce::ChildProcess run;
    const bool started = run.start(juce::StringArray { "systemd-run", "--unit=" + juce::String(kPresent) + "-rename", "--collect", "--quiet", "/bin/sh", script.getFullPathName() })
                         && run.waitForProcessToFinish(20000) && run.getExitCode() == 0;
    if (!started) { note("systemd-run did not start the move: this hub keeps running as " + juce::String(kFormer)); return; }
    // The move stops this service; nothing has been opened yet.
    for (int i = 0; i < 900; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    note("the move did not stop this hub in 90 s: it runs on as " + juce::String(kFormer));
}
#endif

// ─── Windows ──────────────────────────────────────────────────────────────────
#if defined(_WIN32)

static std::wstring ownPath() {
    wchar_t p[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}

static juce::String quoted(const juce::String& arg) {
    if (arg.isNotEmpty() && !arg.containsAnyOf(" \t\"")) return arg;
    juce::String out = "\"";
    int slashes = 0;
    for (auto c : arg) {
        if (c == '\\') { ++slashes; continue; }
        if (c == '"') out << juce::String::repeatedString("\\", slashes * 2 + 1) << "\"";
        else out << juce::String::repeatedString("\\", slashes) << juce::String::charToString(c);
        slashes = 0;
    }
    return out + juce::String::repeatedString("\\", slashes * 2) + "\"";
}

// The package's batch files name the program: they follow it. Never while one of them may be running the hub.
static void renameInBatchFiles(const juce::File& folder) {
    const std::string from = std::string(kFormer) + ".exe", to = std::string(kPresent) + ".exe";
    for (const auto& f : folder.findChildFiles(juce::File::findFiles, false, "*.bat")) {
        juce::MemoryBlock data;
        if (f.getSize() > 64 * 1024 || !f.loadFileAsData(data)) continue;
        std::string text((const char*) data.getData(), data.getSize());
        bool changed = false;
        for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size()) { text.replace(at, from.size(), to); changed = true; }
        if (changed) f.replaceWithData(text.data(), text.size());
    }
}

// Shortcuts on the desktop, in the Start menu (Startup included) and on the taskbar that start the former program.
static void retargetShortcuts(const juce::File& from, const juce::File& to) {
    std::thread([from, to] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
        std::vector<juce::File> links;
        auto add = [&links](const juce::File& dir, bool deep) {
            if (dir.isDirectory()) for (const auto& f : dir.findChildFiles(juce::File::findFiles, deep, "*.lnk")) links.push_back(f);
        };
        const juce::File roaming = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
        add(juce::File::getSpecialLocation(juce::File::userDesktopDirectory), false);
        add(roaming.getChildFile("Microsoft/Windows/Start Menu"), true);
        add(roaming.getChildFile("Microsoft/Internet Explorer/Quick Launch"), true);
        add(juce::File::getSpecialLocation(juce::File::commonApplicationDataDirectory).getChildFile("Microsoft/Windows/Start Menu"), true);
        for (const auto& link : links) {
            IShellLinkW* shell = nullptr;
            if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**) &shell)) || !shell) continue;
            IPersistFile* file = nullptr;
            if (SUCCEEDED(shell->QueryInterface(IID_IPersistFile, (void**) &file)) && file) {
                wchar_t target[MAX_PATH] = {0};
                if (SUCCEEDED(file->Load(link.getFullPathName().toWideCharPointer(), STGM_READWRITE))
                    && SUCCEEDED(shell->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH))
                    && juce::String(target).equalsIgnoreCase(from.getFullPathName())
                    && SUCCEEDED(shell->SetPath(to.getFullPathName().toWideCharPointer())))
                    file->Save(nullptr, TRUE);
                file->Release();
            }
            shell->Release();
        }
        CoUninitialize();
    }).join();
}

static HANDLE gPassedOn = nullptr;
static BOOL WINAPI waitForPassedOn(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT && gPassedOn) WaitForSingleObject(gPassedOn, 4500);   // the hub gets the same event and stops itself
    return TRUE;
}

static void passOnToPresentProgram(int argc, char* argv[]) {
    const juce::File exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    if (!exe.getFileName().equalsIgnoreCase(juce::String(kFormer) + ".exe")) return;
    const juce::File target = exe.getSiblingFile(juce::String(kPresent) + ".exe");
    bool console = false;
    juce::String cmd = quoted(target.getFullPathName());
    for (int i = 1; i < argc; ++i) {
        const juce::String arg = juce::String::fromUTF8(argv[i]);
        if (arg == "--wait-for-pid") { ++i; continue; }   // waited for already
        if (arg == "--nogui") console = true;
        cmd << " " << quoted(arg);
    }
    // This file is the newer one after an update by a hub with the former name.
    if (!target.existsAsFile() || exe.getLastModificationTime() > target.getLastModificationTime()) {
        const juce::File fresh = target.getSiblingFile(target.getFileName() + ".new");
        fresh.deleteFile();
        const bool copied = exe.copyFileTo(fresh) && (target.deleteFile() || !target.exists()) && fresh.moveFileTo(target);
        fresh.deleteFile();
        if (copied) note("the hub's program is now " + target.getFileName() + " (it was " + exe.getFileName() + "); " + exe.getFileName() + " stays and starts it");
        else if (!target.existsAsFile()) { note("could not write " + target.getFullPathName() + ": this hub keeps running as " + exe.getFileName()); return; }
    }
    if (!console) renameInBatchFiles(exe.getParentDirectory());   // with --nogui a batch file is running this hub
    retargetShortcuts(exe, target);

    std::wstring wcmd(cmd.toWideCharPointer());
    STARTUPINFOW si; memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    PROCESS_INFORMATION pi; memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(target.getFullPathName().toWideCharPointer(), &wcmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        note("could not start " + target.getFullPathName() + " (error " + juce::String((int) GetLastError()) + "): this hub keeps running as " + exe.getFileName());
        return;
    }
    CloseHandle(pi.hThread);
    DWORD code = 0;
    if (console) {   // whatever started this hub waits for it and reads its exit code
        gPassedOn = pi.hProcess;
        SetConsoleCtrlHandler(waitForPassedOn, TRUE);
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
    }
    std::cout.flush();
    ExitProcess(code);
}

// ── Windows Firewall ──
enum class Firewall { unknown, off, allowed, missing, blocked };

static Firewall inspectFirewallHere(const std::wstring& path) {
    Firewall result = Firewall::unknown;
    INetFwPolicy2* policy = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, __uuidof(INetFwPolicy2), (void**) &policy)) || !policy) return result;
    long current = 0;
    policy->get_CurrentProfileTypes(&current);
    bool on = false;
    for (const long p : { (long) NET_FW_PROFILE2_DOMAIN, (long) NET_FW_PROFILE2_PRIVATE, (long) NET_FW_PROFILE2_PUBLIC }) {
        VARIANT_BOOL enabled = VARIANT_FALSE;
        if ((current & p) != 0 && SUCCEEDED(policy->get_FirewallEnabled((NET_FW_PROFILE_TYPE2) p, &enabled)) && enabled != VARIANT_FALSE) on = true;
    }
    if (!on) result = Firewall::off;
    else {
        INetFwRules* rules = nullptr;
        IUnknown* unknown = nullptr;
        IEnumVARIANT* each = nullptr;
        if (SUCCEEDED(policy->get_Rules(&rules)) && rules && SUCCEEDED(rules->get__NewEnum(&unknown)) && unknown
            && SUCCEEDED(unknown->QueryInterface(__uuidof(IEnumVARIANT), (void**) &each)) && each) {
            bool allow = false, block = false;
            for (;;) {
                VARIANT v;
                VariantInit(&v);
                ULONG got = 0;
                if (each->Next(1, &v, &got) != S_OK || got == 0) break;
                INetFwRule* rule = nullptr;
                if (v.vt == VT_DISPATCH && v.pdispVal && SUCCEEDED(v.pdispVal->QueryInterface(__uuidof(INetFwRule), (void**) &rule)) && rule) {
                    BSTR app = nullptr;
                    if (SUCCEEDED(rule->get_ApplicationName(&app)) && app) {
                        VARIANT_BOOL enabled = VARIANT_FALSE;
                        NET_FW_RULE_DIRECTION direction = NET_FW_RULE_DIR_OUT;
                        NET_FW_ACTION action = NET_FW_ACTION_BLOCK;
                        long profiles = 0;
                        if (_wcsicmp(app, path.c_str()) == 0
                            && SUCCEEDED(rule->get_Enabled(&enabled)) && enabled != VARIANT_FALSE
                            && SUCCEEDED(rule->get_Direction(&direction)) && direction == NET_FW_RULE_DIR_IN
                            && SUCCEEDED(rule->get_Profiles(&profiles)) && (profiles & current) != 0
                            && SUCCEEDED(rule->get_Action(&action))) {
                            if (action == NET_FW_ACTION_ALLOW) allow = true; else block = true;
                        }
                        SysFreeString(app);
                    }
                    rule->Release();
                }
                VariantClear(&v);
            }
            result = block ? Firewall::blocked : allow ? Firewall::allowed : Firewall::missing;
        }
        if (each) each->Release();
        if (unknown) unknown->Release();
        if (rules) rules->Release();
    }
    policy->Release();
    return result;
}

// On a thread of its own, so the caller's thread keeps whatever COM mode it has.
static Firewall inspectFirewall() {
    Firewall result = Firewall::unknown;
    std::thread([&result] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
        result = inspectFirewallHere(ownPath());
        CoUninitialize();
    }).join();
    return result;
}

static bool isElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e; memset(&e, 0, sizeof(e));
    DWORD n = 0;
    const bool yes = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated != 0;
    CloseHandle(token);
    return yes;
}

static int runHidden(std::wstring cmd) {
    STARTUPINFOW si; memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    PROCESS_INFORMATION pi; memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int) code;
}

// Needs an administrator. Rules Windows made for this path when its own question was cancelled go first.
static bool addFirewallRule() {
    wchar_t sys[MAX_PATH] = {0};
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring netsh = L"\"" + std::wstring(sys) + L"\\netsh.exe\" advfirewall firewall ";
    const std::wstring program = L"program=\"" + ownPath() + L"\"";
    runHidden(netsh + L"delete rule name=all dir=in " + program);
    return runHidden(netsh + L"add rule name=\"SonoBus RP Hub\" dir=in action=allow " + program + L" enable=yes profile=any") == 0;
}

// Starts this program again as administrator for the one command (Windows asks on screen). 0 = rule added.
static int askAdministrator() {
    int result = 1;
    std::thread([&result] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
        const std::wstring self = ownPath();
        SHELLEXECUTEINFOW e; memset(&e, 0, sizeof(e)); e.cbSize = sizeof(e);
        e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        e.lpVerb = L"runas";
        e.lpFile = self.c_str();
        e.lpParameters = L"--allow-firewall";
        e.nShow = SW_HIDE;
        if (ShellExecuteExW(&e) && e.hProcess) {
            WaitForSingleObject(e.hProcess, 60000);
            DWORD code = 1;
            GetExitCodeProcess(e.hProcess, &code);
            CloseHandle(e.hProcess);
            result = (int) code;
        }
        CoUninitialize();
    }).join();
    return result;
}

int allowInFirewall() {
    if (!isElevated()) return askAdministrator();
    return addFirewallRule() ? 0 : 1;
}

static juce::String programName() { return juce::File(juce::String(ownPath().c_str())).getFileName(); }

void checkFirewall(bool mayAsk) {
    Firewall state = inspectFirewall();
    if (state == Firewall::missing || state == Firewall::blocked) {
        if (isElevated()) {
            if (addFirewallRule()) state = inspectFirewall();
        } else if (mayAsk) {
            // Once per program path: a refusal is not asked again at every start.
            const juce::File asked = hub_settings::dataDir().getChildFile("firewall_asked.txt");
            const juce::String path(ownPath().c_str());
            if (asked.loadFileAsString().trim() != path) {
                asked.replaceWithText(path + "\n", false, false, "\n");
                std::cout << "[HUB-FIREWALL] Windows Firewall has no allow rule for " << programName() << ": asking for an administrator to add it\n" << std::flush;
                // Nobody may be at the screen: the hub starts after 20 s either way, and a later Yes still adds the rule.
                auto answer = std::make_shared<std::promise<int>>();
                auto done = answer->get_future();
                std::thread([answer] { answer->set_value(askAdministrator()); }).detach();
                if (done.wait_for(std::chrono::seconds(20)) == std::future_status::ready) state = inspectFirewall();
            }
        }
    }
    switch (state) {
        case Firewall::allowed: std::cout << "[HUB-FIREWALL] Windows Firewall allows " << programName() << "\n"; break;
        case Firewall::off:     std::cout << "[HUB-FIREWALL] Windows Firewall is off\n"; break;
        case Firewall::unknown: std::cout << "[HUB-FIREWALL] Windows Firewall could not be inspected\n"; break;
        default:
            std::cout << "[HUB-FIREWALL] Windows Firewall does NOT allow " << programName() << " (" << (state == Firewall::blocked ? "a block rule" : "no allow rule")
                      << "): players cannot join until it is allowed. Allow it when Windows asks (tick Private AND Public), or run once: "
                      << programName() << " --allow-firewall\n";
            break;
    }
    std::cout << std::flush;
}

std::string firewallText() {
    const std::string name = programName().toStdString();
    switch (inspectFirewall()) {
        case Firewall::allowed: return "Windows Firewall allows this hub";
        case Firewall::off:     return "Windows Firewall off";
        case Firewall::missing: return "Windows Firewall has NO allow rule for " + name + " (players cannot join): run once \"" + name + " --allow-firewall\"";
        case Firewall::blocked: return "Windows Firewall BLOCKS " + name + " (players cannot join): run once \"" + name + " --allow-firewall\"";
        default:                return "not inspected (allow " + name + " in the Windows firewall when it asks)";
    }
}
#endif

void onStart(int argc, char* argv[]) {
#if defined(_WIN32)
    passOnToPresentProgram(argc, argv);
#elif !defined(__APPLE__)
    moveStandardInstall(argc, argv);
#else
    (void) argc; (void) argv;
#endif
}

} // namespace hub_rename
} // namespace sb_hub_gui
