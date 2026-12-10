// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
// SonobusHubService: see SonobusHubService.h
//
// Latency: nothing here is on an audio path. The service process holds no socket and no audio thread; it waits
// on two handles (stop, the hub's process).

#include "SonobusHubCompat.h"
#include "SonobusHubService.h"

#if defined(_WIN32)

#include "SonobusHubRename.h"
#include "SonobusHubSettings.h"

#include <aclapi.h>
#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <userenv.h>
#include <winsvc.h>

#include <algorithm>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace sb_hub_gui {
namespace hub_service {

namespace {

const wchar_t* const kName = L"SonoBusRPHub";
const wchar_t* const kDisplay = L"SonoBus RP Hub";
const wchar_t* const kFolderEnv = L"SB_HUB_DATA_FOLDER";   // read in hub_settings (the default data folder)

// The service's own account: no password, no rights beyond the two folders below.
const wchar_t* const kAccount = L"NT SERVICE\\SonoBusRPHub";
const wchar_t* const kAccountSid = L"S-1-5-80-1294435011-282866115-3449666240-4132034255-2118716417";   // follows from the service's name, the same on every PC
const wchar_t* const kSavedKey = L"SOFTWARE\\SonoBusRPHubService";   // the folders' rights as they were

enum Code { kOk = 0, kFailed = 1, kNotSetUp = 2, kNoWebPassword = 3, kHubRunning = 4, kNeedsAdmin = 5, kDidNotStart = 6, kNotOwnFolder = 7 };

std::wstring ownPath() {
    std::vector<wchar_t> p(32768, 0);
    GetModuleFileNameW(nullptr, p.data(), (DWORD) p.size() - 1);
    return p.data();
}

std::wstring wide(const juce::String& s) { return std::wstring(s.toWideCharPointer()); }

// One command-line argument with the usual quoting rules (backslashes doubled only in front of a quote).
juce::String quote(const juce::String& arg) {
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

void say(const juce::String& text) { std::cout << text << "\n" << std::flush; }

// Starts this program again as administrator for one command (Windows asks on screen). -1 = could not ask.
int runElevated(const juce::String& params) {
    int result = -1;
    std::thread([&result, &params] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
        const std::wstring self = ownPath(), args = wide(params);
        SHELLEXECUTEINFOW e; memset(&e, 0, sizeof(e)); e.cbSize = sizeof(e);
        e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        e.lpVerb = L"runas";
        e.lpFile = self.c_str();
        e.lpParameters = args.c_str();
        e.nShow = SW_HIDE;
        if (ShellExecuteExW(&e) && e.hProcess) {
            WaitForSingleObject(e.hProcess, 180000);
            DWORD code = (DWORD) kFailed;
            GetExitCodeProcess(e.hProcess, &code);
            CloseHandle(e.hProcess);
            result = (int) code;
        }
        CoUninitialize();
    }).join();
    return result;
}

DWORD stateOf(SC_HANDLE svc) {
    SERVICE_STATUS s; memset(&s, 0, sizeof(s));
    return QueryServiceStatus(svc, &s) ? s.dwCurrentState : 0;
}

bool stopAndWait(SC_HANDLE svc, int seconds) {
    if (stateOf(svc) == SERVICE_STOPPED) return true;
    SERVICE_STATUS s; memset(&s, 0, sizeof(s));
    ControlService(svc, SERVICE_CONTROL_STOP, &s);
    for (int i = 0; i < seconds * 4; ++i) {
        if (stateOf(svc) == SERVICE_STOPPED) return true;
        Sleep(250);
    }
    return false;
}

// Another process of this same program file: a hub with a window, a hub in a console, or one of its stages.
bool sameProgramRunning() {
    const std::wstring self = ownPath();
    const DWORD me = GetCurrentProcessId();
    DWORD parent = 0;
    std::vector<DWORD> pids;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e; memset(&e, 0, sizeof(e)); e.dwSize = sizeof(e);
    if (Process32FirstW(snap, &e)) {
        do {
            if (e.th32ProcessID == me) parent = e.th32ParentProcessID;
            else pids.push_back(e.th32ProcessID);
        } while (Process32NextW(snap, &e));
    }
    CloseHandle(snap);
    for (const DWORD pid : pids) {
        if (pid == parent) continue;   // the copy that asked for the administrator
        const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) continue;
        std::vector<wchar_t> path(32768, 0);
        DWORD n = (DWORD) path.size() - 1;
        const bool same = QueryFullProcessImageNameW(h, 0, path.data(), &n) && _wcsicmp(path.data(), self.c_str()) == 0;
        CloseHandle(h);
        if (same) return true;
    }
    return false;
}

// ── Accounts and folder rights ──

std::wstring sidText(PSID sid) {
    LPWSTR text = nullptr;
    std::wstring out;
    if (ConvertSidToStringSidW(sid, &text)) { out = text; LocalFree(text); }
    return out;
}

std::wstring serviceSid() {
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD n = sizeof(sid), dn = 256;
    wchar_t domain[256] = {0};
    SID_NAME_USE use;
    return LookupAccountNameW(nullptr, kAccount, sid, &n, domain, &dn, &use) ? sidText(sid) : std::wstring();
}

std::wstring ownUserSid() {
    std::wstring out;
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return out;
    BYTE buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD n = 0;
    if (GetTokenInformation(token, TokenUser, buf, sizeof(buf), &n)) out = sidText(((TOKEN_USER*) buf)->User.Sid);
    CloseHandle(token);
    return out;
}

std::wstring ownUserName() {
    wchar_t name[512] = {0};
    DWORD n = 512;
    return GetUserNameW(name, &n) ? std::wstring(name) : std::wstring(L"?");
}

// A folder's access list as text, and back.
std::wstring rightsOf(const std::wstring& path) {
    std::wstring out;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS) return out;
    LPWSTR text = nullptr;
    if (ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr)) { out = text; LocalFree(text); }
    LocalFree(sd);
    return out;
}

bool setRights(const std::wstring& path, const std::wstring& sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return false;
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    bool ok = GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) && present && GetSecurityDescriptorControl(sd, &control, &revision);
    if (ok) {
        const SECURITY_INFORMATION what = DACL_SECURITY_INFORMATION | ((control & SE_DACL_PROTECTED) ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION);
        std::wstring name = path;
        ok = SetNamedSecurityInfoW(&name[0], SE_FILE_OBJECT, what, nullptr, nullptr, dacl, nullptr) == ERROR_SUCCESS;
    }
    LocalFree(sd);
    return ok;
}

std::wstring saved(const wchar_t* name) {
    wchar_t buf[4096] = {0};
    DWORD n = sizeof(buf) - sizeof(wchar_t);
    return RegGetValueW(HKEY_LOCAL_MACHINE, kSavedKey, name, RRF_RT_REG_SZ, nullptr, buf, &n) == ERROR_SUCCESS ? std::wstring(buf) : std::wstring();
}

void save(HKEY key, const wchar_t* name, const std::wstring& value) {
    RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*) value.c_str(), (DWORD) ((value.size() + 1) * sizeof(wchar_t)));
}

// The two folders get the rights back they had before the service was installed.
void restoreFolders() {
    for (const auto& which : { std::pair<const wchar_t*, const wchar_t*>{ L"ProgramFolder", L"ProgramRights" }, { L"DataFolder", L"DataRights" } }) {
        const std::wstring folder = saved(which.first), rights = saved(which.second);
        if (!folder.empty() && !rights.empty() && GetFileAttributesW(folder.c_str()) != INVALID_FILE_ATTRIBUTES) setRights(folder, rights);
    }
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, kSavedKey);
}

// While the service is installed:
//   program folder: administrators and Windows full, the service may change it (it installs updates), users read and run
//   data folder:    the installing user, administrators and Windows full, the service may change it, nobody else
bool lockFolders(const std::wstring& program, const std::wstring& data, const std::wstring& user) {
    const std::wstring service = serviceSid();
    if (service.empty() || user.empty()) return false;
    if (_wcsicmp(saved(L"ProgramFolder").c_str(), program.c_str()) != 0 || _wcsicmp(saved(L"DataFolder").c_str(), data.c_str()) != 0) {
        restoreFolders();   // an earlier install with other folders
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kSavedKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
        save(key, L"ProgramFolder", program); save(key, L"ProgramRights", rightsOf(program));
        save(key, L"DataFolder", data);       save(key, L"DataRights", rightsOf(data));
        RegCloseKey(key);
    }
    const std::wstring change = L"(A;OICI;0x1301bf;;;" + service + L")";   // read, write, delete: no change of rights or owner
    const bool a = setRights(program, L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)" + change + L"(A;OICI;0x1200a9;;;BU)");
    const bool b = setRights(data, L"D:PAI(A;OICI;FA;;;" + user + L")(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)" + change);
    return a && b;
}

juce::File profileFolder() {
    wchar_t win[MAX_PATH] = {0};
    GetWindowsDirectoryW(win, MAX_PATH);
    return juce::File(juce::String(win)).getChildFile("ServiceProfiles").getChildFile("SonoBusRPHub");
}

// Windows makes a small profile folder for the account and keeps it in use until the next restart of Windows.
void deleteProfile() { if (profileFolder().exists()) DeleteProfileW(kAccountSid, nullptr, nullptr); }
void profileNote() {
    if (profileFolder().exists())
        say("Windows still holds the service account's own small folder " + profileFolder().getFullPathName()
            + ". It is harmless. To delete it, run --remove-service once more as administrator after the next restart of Windows.");
}

// The program folder's rights change, so it must hold the hub and nothing else. Returns what does not belong.
juce::String foreignInProgramFolder(const juce::File& folder) {
    if (folder.getParentDirectory() == folder || folder.isRoot()) return "it is a whole drive";
    for (const auto& f : folder.findChildFiles(juce::File::findFilesAndDirectories, false)) {
        const juce::String n = f.getFileName();
        const bool hubs = n.startsWithIgnoreCase("sonobus-") || n.endsWithIgnoreCase(".bat") || n.startsWithIgnoreCase("README") || n.equalsIgnoreCase("LICENSES-HUB.txt")
                          || n.equalsIgnoreCase("update-for-older-hubs") || n.startsWithIgnoreCase(".sbrp-hub-") || n.equalsIgnoreCase("stop.flag");
        if (!hubs) return "\"" + n + "\" is in it";
    }
    return {};
}

bool webPageAnswers(int port, int seconds) {
    for (int i = 0; i < seconds; ++i) {
        juce::StreamingSocket s;
        if (s.connect("127.0.0.1", port, 1000)) return true;
        Sleep(1000);
    }
    return false;
}

int webPortOf(const HubLaunchArgs& a) { return a.webPort > 0 ? a.webPort : 18080; }

int explainInstall(int code, const juce::File& settingsFile, const HubLaunchArgs& a) {
    const juce::String folder = settingsFile.getParentDirectory().getFullPathName();
    switch (code) {
        case kOk: {
            const int port = webPortOf(a);
            say("The service \"SonoBus RP Hub\" is installed and running. It starts with Windows, with nobody signed in.");
            say("  Settings, stages and log: " + folder);
            say("  It runs as the account \"NT SERVICE\\SonoBusRPHub\", which has no rights on this PC except to change that folder and the hub's own folder.");
            say("  While the service is installed, the hub's folder can be changed by administrators only, and the settings folder by you and administrators only.");
            say("  Service lines in the log start with [HUB-SERVICE].");
            if (webPageAnswers(port, 20)) say("  Manage the hub on its web page: http://localhost:" + juce::String(port) + "/  (it answers now)");
            else say("  The web page http://localhost:" + juce::String(port) + "/ does not answer yet: look at hub.log in that folder.");
            say("  Do not start the hub with its window while the service runs. To take the service away: sonobus-rp-hub.exe --remove-service");
            break;
        }
        case kNotSetUp:
            say("This hub is not set up yet (" + settingsFile.getFullPathName() + " has no stage name). Start the hub once with its window, or run: sonobus-rp-hub.exe --setup");
            break;
        case kNoWebPassword:
            say("This hub has no web page password. A hub run as a service has no window: its web page is the only way to manage it. Set a Web password in the hub's Settings (or run sonobus-rp-hub.exe --setup), then install the service again.");
            break;
        case kHubRunning:
            say("The hub is running (sonobus-rp-hub.exe from this folder, or one of its stages). Quit it, then install the service again; the service starts the hub and its stages itself.");
            break;
        case kNeedsAdmin:
            say("This needs an administrator. Open a Command Prompt with \"Run as administrator\" and run the command again.");
            break;
        case kNotOwnFolder: {
            const juce::File program = juce::File(juce::String(ownPath().c_str())).getParentDirectory();
            say("The hub's folder " + program.getFullPathName() + " cannot be used for a service: " + foreignInProgramFolder(program)
                + ". Keep sonobus-rp-hub.exe in a folder of its own (the unzipped hub folder): while the service is installed, only administrators and the service may change that folder.");
            break;
        }
        case kDidNotStart:
            say("The service is installed but did not start. Look at hub.log in " + folder + " and at the Windows event log (System).");
            break;
        default:
            say("The service could not be installed (code " + juce::String(code) + ").");
            break;
    }
    return code;
}

int installHere(SC_HANDLE scm, const juce::File& settingsFile, const std::wstring& user) {
    const juce::File program = juce::File(juce::String(ownPath().c_str())).getParentDirectory();
    if (foreignInProgramFolder(program).isNotEmpty()) return kNotOwnFolder;
    // An installed service is set up again: the program or the data folder may have moved.
    SC_HANDLE svc = OpenServiceW(scm, kName, SERVICE_ALL_ACCESS);
    if (svc) stopAndWait(svc, 90);
    if (sameProgramRunning()) { if (svc) CloseServiceHandle(svc); return kHubRunning; }

    const std::wstring cmd = wide(quote(juce::String(ownPath().c_str())) + " --service --data-folder " + quote(settingsFile.getParentDirectory().getFullPathName()));
    static const wchar_t deps[] = L"Tcpip\0Afd\0";   // the network stack is there first
    if (svc) {
        if (!ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, cmd.c_str(), nullptr, nullptr, deps, kAccount, L"", kDisplay)) {
            CloseServiceHandle(svc);
            return kFailed;
        }
    } else {
        svc = CreateServiceW(scm, kName, kDisplay, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                             cmd.c_str(), nullptr, nullptr, deps, kAccount, nullptr);
        if (!svc) return kFailed;
    }
    if (!lockFolders(wide(program.getFullPathName()), wide(settingsFile.getParentDirectory().getFullPathName()), user)) {
        // Without its rights on the folders the service could not run: nothing half-installed stays.
        restoreFolders();
        DeleteService(svc);
        CloseServiceHandle(svc);
        return kFailed;
    }
    SERVICE_DESCRIPTIONW text; memset(&text, 0, sizeof(text));
    text.lpDescription = (LPWSTR) L"Runs the SonoBus RP Hub (the stage server) without a window and starts it again when it stops. Manage the hub on its web page.";
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &text);
    // Started a little after the other services, when the network has its address.
    SERVICE_DELAYED_AUTO_START_INFO delayed; memset(&delayed, 0, sizeof(delayed));
    delayed.fDelayedAutostart = TRUE;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed);
    // If the service itself ends without being asked: started again after 5 s, 10 s, then every 30 s.
    SC_ACTION actions[3] = { { SC_ACTION_RESTART, 5000 }, { SC_ACTION_RESTART, 10000 }, { SC_ACTION_RESTART, 30000 } };
    SERVICE_FAILURE_ACTIONSW failure; memset(&failure, 0, sizeof(failure));
    failure.dwResetPeriod = 24 * 60 * 60;
    failure.cActions = 3;
    failure.lpsaActions = actions;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &failure);
    SERVICE_FAILURE_ACTIONS_FLAG onExitCode; memset(&onExitCode, 0, sizeof(onExitCode));
    onExitCode.fFailureActionsOnNonCrashFailures = TRUE;   // also when it stops with an exit code (after an update)
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &onExitCode);

    hub_rename::allowInFirewall();   // as --allow-firewall; the hub looks again at each start

    int code = kOk;
    if (!StartServiceW(svc, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) code = kDidNotStart;
    for (int i = 0; code == kOk && i < 80 && stateOf(svc) != SERVICE_RUNNING; ++i) {
        if (i == 79) code = kDidNotStart;
        Sleep(250);
    }
    CloseServiceHandle(svc);
    return code;
}

// ── The service process ──

struct Supervisor {
    SERVICE_STATUS_HANDLE status = nullptr;
    HANDLE stop = nullptr;
    DWORD checkpoint = 0;
    DWORD stopControl = 0;
    DWORD exitCode = 0;
    juce::File folder;
    std::wstring log;
} g;

// One whole line at the end of the hub's log. The hub has the same file open; nothing is kept open here.
void note(const juce::String& text) {
    if (g.log.empty()) return;
    SYSTEMTIME t; GetLocalTime(&t);
    const juce::String line = juce::String::formatted("[HUB-SERVICE] %04d-%02d-%02d %02d:%02d:%02d ", (int) t.wYear, (int) t.wMonth, (int) t.wDay, (int) t.wHour, (int) t.wMinute, (int) t.wSecond)
                              + text + "\r\n";
    const HANDLE f = CreateFileW(g.log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    const std::string utf8 = line.toStdString();
    DWORD written = 0;
    WriteFile(f, utf8.data(), (DWORD) utf8.size(), &written, nullptr);
    CloseHandle(f);
}

void report(DWORD state, DWORD waitHintMs = 0, DWORD specificExit = 0) {
    SERVICE_STATUS s; memset(&s, 0, sizeof(s));
    s.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    s.dwCurrentState = state;
    s.dwControlsAccepted = state == SERVICE_RUNNING ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PRESHUTDOWN) : 0;
    s.dwWin32ExitCode = specificExit != 0 ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    s.dwServiceSpecificExitCode = specificExit;
    s.dwCheckPoint = (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ? 0 : ++g.checkpoint;
    s.dwWaitHint = waitHintMs;
    if (g.status) SetServiceStatus(g.status, &s);
}

DWORD WINAPI onControl(DWORD control, DWORD, LPVOID, LPVOID) {
    switch (control) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_PRESHUTDOWN:
        case SERVICE_CONTROL_SHUTDOWN:
            g.stopControl = control;
            report(SERVICE_STOP_PENDING, 20000);
            SetEvent(g.stop);
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE:
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

// Which file is at the program's path: an update puts another file there.
juce::String fileStamp(const std::wstring& path) {
    const HANDLE f = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION i; memset(&i, 0, sizeof(i));
    const bool ok = GetFileInformationByHandle(f, &i) != 0;
    CloseHandle(f);
    if (!ok) return {};
    return juce::String::formatted("%08lx%08lx-%08lx%08lx-%08lx%08lx", (unsigned long) i.nFileIndexHigh, (unsigned long) i.nFileIndexLow, (unsigned long) i.nFileSizeHigh,
                                   (unsigned long) i.nFileSizeLow, (unsigned long) i.ftLastWriteTime.dwHighDateTime, (unsigned long) i.ftLastWriteTime.dwLowDateTime);
}

juce::String exitText(DWORD code) {
    if (code == 0) return "it ended in order (a restart from the web page, or an update)";
    if (code == 78) return "it is not set up: no stage name in hub_settings.json";
    if (code == 1) return "it could not run (the lines above say why; a port in use?)";
    return "it stopped with an error";
}

// The clean way first: the QUIT file the hub looks for once a second. The hub stops its stages itself.
void stopHub(HANDLE process, HANDLE job) {
    note(juce::String("Windows asked the service to stop (") + (g.stopControl == SERVICE_CONTROL_STOP ? "stop" : "shutdown") + "): asking the hub to quit");
    const juce::File quit = g.folder.getChildFile("QUIT");
    bool gone = false;
    for (int i = 0; i < 60 && !gone; ++i) {
        if (!quit.existsAsFile()) quit.replaceWithText("quit\n", false, false, "\n");   // a hub that is just starting deletes it once
        report(SERVICE_STOP_PENDING, 5000);
        gone = WaitForSingleObject(process, 1000) == WAIT_OBJECT_0;
    }
    if (gone) {
        DWORD code = 0;
        GetExitCodeProcess(process, &code);
        note("the hub stopped in order (exit code " + juce::String((int) code) + ")");
    } else {
        note("the hub did not stop in 60 s: ended");
        if (!job || !TerminateJobObject(job, 1)) TerminateProcess(process, 1);
        WaitForSingleObject(process, 5000);
    }
    quit.deleteFile();
}

void supervise() {
    const std::wstring exe = ownPath();
    const juce::String startStamp = fileStamp(exe);
    const std::wstring dir = wide(juce::File(juce::String(exe.c_str())).getParentDirectory().getFullPathName());
    const juce::String cmdLine = quote(juce::String(exe.c_str())) + " --nogui --service-hub --settings-file " + quote(g.folder.getChildFile("hub_settings.json").getFullPathName());

    // The hub and its stages end with the service, whatever happens to it.
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit; memset(&limit, 0, sizeof(limit));
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
    }

    static const int waits[] = { 2, 5, 10, 30, 60 };   // seconds, for a hub that ends within a minute of its start
    int quick = 0;
    for (;;) {
        int delay = 1;
        std::wstring cmd = wide(cmdLine);
        STARTUPINFOW si; memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
        PROCESS_INFORMATION pi; memset(&pi, 0, sizeof(pi));
        const ULONGLONG t0 = GetTickCount64();
        if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, dir.c_str(), &si, &pi)) {
            delay = waits[std::min(quick++, 4)];
            note("could not start the hub (error " + juce::String((int) GetLastError()) + "): next try in " + juce::String(delay) + " s");
        } else {
            if (job) AssignProcessToJobObject(job, pi.hProcess);
            ResumeThread(pi.hThread);
            CloseHandle(pi.hThread);
            note("hub started (process " + juce::String((int) pi.dwProcessId) + "): " + cmdLine);
            const HANDLE both[2] = { g.stop, pi.hProcess };
            if (WaitForMultipleObjects(2, both, FALSE, INFINITE) == WAIT_OBJECT_0) {
                stopHub(pi.hProcess, job);
                CloseHandle(pi.hProcess);
                break;
            }
            DWORD code = 0;
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess);
            const int ran = (int) ((GetTickCount64() - t0) / 1000);
            const juce::String ended = "the hub ended after " + juce::String(ran) + " s, exit code " + juce::String((int) code) + " (0x" + juce::String::toHexString((int) code) + "): ";
            if (const juce::String now = fileStamp(exe); now.isNotEmpty() && now != startStamp) {
                // This process still runs the old program: Windows starts the service again, on the new one.
                note(ended + "the program file is a new one (an update). The service ends here and Windows starts it again with the new program");
                g.exitCode = 1;
                break;
            }
            if (ran >= 60) quick = 0;
            delay = code == 78 ? 60 : ran >= 60 ? 1 : waits[std::min(quick++, 4)];
            note(ended + exitText(code) + ". Starting it again in " + juce::String(delay) + " s");
        }
        if (WaitForSingleObject(g.stop, (DWORD) delay * 1000) == WAIT_OBJECT_0) {
            note("Windows asked the service to stop while no hub was running");
            break;
        }
    }
    if (job) CloseHandle(job);
}

void WINAPI serviceMain(DWORD, LPWSTR*) {
    g.status = RegisterServiceCtrlHandlerExW(kName, onControl, nullptr);
    if (!g.status) return;
    report(SERVICE_START_PENDING, 5000);
    g.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);   // no error box in a session nobody sees; the hub inherits it
    note("service started as " + juce::String(ownUserName().c_str()) + ": " + juce::String(ownPath().c_str()) + ", data folder " + g.folder.getFullPathName());
    report(SERVICE_RUNNING);
    supervise();
    note(g.exitCode != 0 ? "service ended, to be started again by Windows" : "service stopped");
    report(SERVICE_STOPPED, 0, g.exitCode);
}

} // namespace

int install(const juce::File& settingsFile, bool elevatedAlready, const juce::String& forUser) {
    HubLaunchArgs a;
    std::string err;
    if (!settingsFile.existsAsFile() || !hub_settings::load(settingsFile, a, err) || a.groupName.empty()) return explainInstall(kNotSetUp, settingsFile, a);
    if (a.webPassword.empty()) return explainInstall(kNoWebPassword, settingsFile, a);
    int code = kFailed;
    if (SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE)) {
        code = installHere(scm, settingsFile, forUser.isNotEmpty() ? wide(forUser) : ownUserSid());
        CloseServiceHandle(scm);
    } else if (GetLastError() == ERROR_ACCESS_DENIED) {
        code = kNeedsAdmin;
        if (!elevatedAlready) {
            say("Installing the service needs an administrator: Windows asks now.");
            const int rc = runElevated("--install-service --as-administrator --for-user " + juce::String(ownUserSid().c_str()) + " --settings-file " + quote(settingsFile.getFullPathName()));
            if (rc >= 0) code = rc;
        }
    }
    if (elevatedAlready) return code;   // the copy that asked says how it went
    return explainInstall(code, settingsFile, a);
}

int remove(bool elevatedAlready) {
    int code = kFailed;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) { say("The Windows service manager could not be reached."); return kFailed; }
    if (SC_HANDLE svc = OpenServiceW(scm, kName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE)) {
        const bool stopped = stopAndWait(svc, 90);
        code = DeleteService(svc) || GetLastError() == ERROR_SERVICE_MARKED_FOR_DELETE ? kOk : kFailed;
        CloseServiceHandle(svc);
        if (code == kOk) { restoreFolders(); deleteProfile(); }
        if (code == kOk && !stopped) say("The service did not stop in 90 s; Windows removes it when it has stopped.");
    } else if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) {
        CloseServiceHandle(scm);
        say("The service \"SonoBus RP Hub\" is not installed.");
        deleteProfile();   // left from an earlier removal, free after a restart of Windows
        profileNote();
        return kOk;
    } else if (GetLastError() == ERROR_ACCESS_DENIED) {
        code = kNeedsAdmin;
        if (!elevatedAlready) {
            say("Removing the service needs an administrator: Windows asks now.");
            const int rc = runElevated("--remove-service --as-administrator");
            if (rc >= 0) code = rc;
        }
    }
    CloseServiceHandle(scm);
    if (code == kOk) say("The service \"SonoBus RP Hub\" is stopped and removed. The hub's folder and the settings folder have the rights they had before. Settings, stages and log stay; so does the Windows Firewall rule, which the hub with a window uses too.");
    if (code == kOk) profileNote();
    else if (code == kNeedsAdmin) say("This needs an administrator. Open a Command Prompt with \"Run as administrator\" and run the command again.");
    else say("The service could not be removed (code " + juce::String(code) + ").");
    return code;
}

int run(int argc, char* argv[]) {
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--data-folder") g.folder = juce::File::getCurrentWorkingDirectory().getChildFile(juce::String::fromUTF8(argv[i + 1]));
    if (g.folder == juce::File()) { say("--service is started by Windows. Use --install-service."); return kFailed; }
    // Before the first look at the data folder: the hub's code in this process, the hub and its stages all use it.
    SetEnvironmentVariableW(kFolderEnv, g.folder.getFullPathName().toWideCharPointer());
    {
        HubLaunchArgs a;
        std::string err;
        hub_settings::load(g.folder.getChildFile("hub_settings.json"), a, err);
        hub_settings::applyDefaults(a);   // the log the hub writes: the service's lines go to the same file
        g.log = wide(juce::String::fromUTF8(a.logFile.c_str()));
    }
    SERVICE_TABLE_ENTRYW table[] = { { (LPWSTR) kName, serviceMain }, { nullptr, nullptr } };
    if (!StartServiceCtrlDispatcherW(table)) {
        if (GetLastError() == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) say("--service is started by Windows. Use --install-service.");
        return kFailed;
    }
    return 0;
}

bool runsFolder(const juce::File& dataFolder) {
    bool yes = false;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    if (SC_HANDLE svc = OpenServiceW(scm, kName, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG)) {
        const DWORD state = stateOf(svc);
        std::vector<char> buf(8192, 0);
        DWORD need = 0;
        auto* config = (QUERY_SERVICE_CONFIGW*) buf.data();
        if ((state == SERVICE_RUNNING || state == SERVICE_START_PENDING) && QueryServiceConfigW(svc, config, (DWORD) buf.size(), &need) && config->lpBinaryPathName)
            yes = juce::String(config->lpBinaryPathName).trimCharactersAtEnd("\" ").endsWithIgnoreCase(dataFolder.getFullPathName());
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return yes;
}

void tellWindowUser(int webPort) {
    const juce::String url = "http://localhost:" + juce::String(webPort > 0 ? webPort : 18080) + "/";
    const juce::String text = "SonoBus RP Hub runs as a Windows service on this PC, so it has no window.\n\nManage it on its web page:\n" + url
                              + "\n\nOpen the web page now?";
    if (MessageBoxW(nullptr, text.toWideCharPointer(), L"SonoBus RP Hub", MB_YESNO | MB_ICONINFORMATION | MB_SETFOREGROUND) == IDYES)
        ShellExecuteW(nullptr, L"open", url.toWideCharPointer(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace hub_service
} // namespace sb_hub_gui

#endif
