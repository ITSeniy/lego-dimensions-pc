#include "runtime/crash_popup.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace runtime {

namespace {

constexpr char kIssueUrlUtf8[] = "https://github.com/ITSeniy/lego-dimensions-pc/issues/new";
constexpr char kPortVersion[] = "v4.5.4 Enhanced";

std::atomic<bool> g_popup_enabled{true};

std::string UrlEncodeUtf8(const std::string& utf8) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(utf8.size() * 2);
    for (unsigned char c : utf8) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

#ifdef _WIN32
std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, out.data(), n);
    return out;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, out.data(), n, nullptr, nullptr);
    return out;
}
#endif

std::filesystem::path FindNewestSessionLog(const std::filesystem::path& exe_dir) {
    std::error_code ec;
    const std::filesystem::path logs_dir = exe_dir / "logs";
    if (!std::filesystem::is_directory(logs_dir, ec)) {
        return {};
    }
    std::filesystem::path newest;
    std::filesystem::file_time_type newest_time{};
    for (const auto& entry : std::filesystem::directory_iterator(logs_dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string name = entry.path().filename().string();
        if (name.rfind("sessao_", 0) != 0) continue;
        const auto wt = entry.last_write_time(ec);
        if (!ec && (newest.empty() || wt > newest_time)) {
            newest = entry.path();
            newest_time = wt;
        }
    }
    return newest;
}

std::filesystem::path FindCurrentLogFile(const std::filesystem::path& exe_dir) {
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_DISK) {
        wchar_t buf[32768] = {};
        const DWORD len = GetFinalPathNameByHandleW(h, buf, 32767, FILE_NAME_NORMALIZED);
        if (len > 0 && len < 32767) {
            std::wstring p(buf, len);
            if (p.rfind(L"\\\\?\\UNC\\", 0) == 0) {
                p = L"\\\\" + p.substr(8);
            } else if (p.rfind(L"\\\\?\\", 0) == 0) {
                p = p.substr(4);
            }
            return std::filesystem::path(p);
        }
    }
#else
    char link[PATH_MAX] = {};
    const ssize_t n = readlink("/proc/self/fd/1", link, sizeof(link) - 1);
    if (n > 0) {
        link[n] = '\0';
        std::error_code ec;
        std::filesystem::path p(link);
        if (p.is_absolute() && std::filesystem::is_regular_file(p, ec)) {
            return p;
        }
    }
#endif
    return FindNewestSessionLog(exe_dir);
}

std::string ParseGpuFromLog(const std::filesystem::path& log_path) {
    if (log_path.empty()) return "(unknown)";
    std::ifstream in(log_path);
    if (!in) return "(unknown)";
    std::string line;
    std::string gpu;
    while (std::getline(in, line)) {
        const size_t at = line.find("GPU \"");
        if (at != std::string::npos) {
            const size_t q0 = at + 5;
            const size_t q1 = line.find('"', q0);
            if (q1 != std::string::npos && q1 > q0) {
                gpu = line.substr(q0, q1 - q0);
                const size_t vk = line.find("Vulkan ", q1);
                if (vk != std::string::npos) {
                    const size_t comma = line.find(',', vk);
                    gpu += " (" + line.substr(vk, comma == std::string::npos ? std::string::npos : comma - vk) + ")";
                }
            }
        }
    }
    return gpu.empty() ? "(unknown)" : gpu;
}

std::string ParseCrashExcerpt(const std::filesystem::path& log_path) {
    if (log_path.empty()) return {};
    std::ifstream in(log_path);
    if (!in) return {};
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (lines.size() > 400) {
            lines.erase(lines.begin(), lines.begin() + 200);
        }
    }
    size_t start = lines.size() > 14 ? lines.size() - 14 : 0;
    for (size_t i = lines.size(); i > 0; --i) {
        const auto& s = lines[i - 1];
        if (s.find("CRASH DUMP") != std::string::npos ||
            s.find("======== ABORT") != std::string::npos ||
            s.find("======== TERMINATE") != std::string::npos) {
            start = i - 1;
            break;
        }
    }
    std::string out;
    for (size_t i = start; i < lines.size() && i < start + 14; ++i) {
        if (out.size() + lines[i].size() + 1 > 700) break;
        out += lines[i];
        out += '\n';
    }
    return out;
}

bool IsPortugueseIni(const std::filesystem::path& exe_dir) {
    for (const auto& dir : {exe_dir.parent_path(), exe_dir}) {
        const std::filesystem::path ini = dir / "launcher.ini";
        std::ifstream in(ini);
        if (!in) continue;
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("idioma=", 0) == 0 || line.rfind("idioma =", 0) == 0) {
                const size_t eq = line.find('=');
                std::string val = line.substr(eq + 1);
                while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(val.begin());
                return val.size() >= 2 && (val[0] == 'p' || val[0] == 'P') && (val[1] == 't' || val[1] == 'T');
            }
        }
        return false;
    }
    return false;
}

std::string BuildIssueUrl(const std::filesystem::path& log_fs, const std::string& crash_info) {
    const std::string gpu = ParseGpuFromLog(log_fs);
    const std::string excerpt = ParseCrashExcerpt(log_fs);
#ifdef _WIN32
    const char* os_name = "Windows";
#else
    const char* os_name = "Linux";
#endif
    const std::string title = crash_info.empty()
        ? std::string("Crash in ") + kPortVersion + " (" + os_name + ")"
        : "Crash (" + std::string(os_name) + "): " + crash_info;

    std::string body =
        "### Environment\n"
        "- **Version:** " + std::string(kPortVersion) + " (" + os_name + ")\n"
        "- **GPU:** " + gpu + "\n"
        "- **Crash:** " + (crash_info.empty() ? "(see attached log)" : "`" + crash_info + "`") + "\n\n"
        "### What were you doing when the crash happened?\n"
        "<!-- Describe the world/level, characters on Toy Pad, and steps to reproduce -->\n\n";

    if (!excerpt.empty()) {
        body += "### Crash Excerpt\n```\n" + excerpt + "```\n\n";
    }
    body += "### Session Log\n<!-- Please attach the sessao_*.log file here -->\n";

    return std::string(kIssueUrlUtf8) + "?title=" + UrlEncodeUtf8(title) + "&body=" + UrlEncodeUtf8(body);
}

#ifndef _WIN32
int RunToolSync(const char* prog, const std::vector<const char*>& argv) {
    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        const int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            if (devnull > 2) close(devnull);
        }
        execvp(prog, const_cast<char* const*>(argv.data()));
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void SpawnDetached(const char* prog, const std::vector<const char*>& argv) {
    const pid_t pid = fork();
    if (pid == 0) {
        setsid();
        const int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            if (devnull > 2) close(devnull);
        }
        execvp(prog, const_cast<char* const*>(argv.data()));
        _exit(127);
    }
}
#endif

} // namespace

void SetCrashPopupEnabled(bool enabled) {
    g_popup_enabled.store(enabled, std::memory_order_relaxed);
}

void LaunchCrashPopup(const char* summary) {
    if (!g_popup_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    if (const char* no_pop = std::getenv("LD_NO_CRASH_POPUP"); no_pop && no_pop[0] == '1') {
        return;
    }

#ifdef _WIN32
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        return;
    }
    const std::filesystem::path exe_dir = std::filesystem::path(exe).parent_path();
    const std::filesystem::path log_path = FindCurrentLogFile(exe_dir);

    std::wstring cmd = L"\"";
    cmd += exe;
    cmd += L"\" --crash-report";
    if (!log_path.empty()) {
        cmd += L" --crash-log \"";
        cmd += log_path.wstring();
        cmd += L"\"";
    }
    if (summary && *summary) {
        std::wstring info = Utf8ToWide(summary);
        for (wchar_t& ch : info) {
            if (ch == L'"' || ch == L'\r' || ch == L'\n') ch = L' ';
        }
        cmd += L" --crash-info \"";
        cmd += info;
        cmd += L"\"";
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');
    if (CreateProcessW(exe, cmd_buf.data(), nullptr, nullptr, FALSE,
                       DETACHED_PROCESS | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#else
    char exe[PATH_MAX] = {};
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) return;
    exe[n] = '\0';
    const std::filesystem::path exe_dir = std::filesystem::path(exe).parent_path();
    const std::string log_path = FindCurrentLogFile(exe_dir).string();
    std::string info = (summary && *summary) ? std::string(summary) : std::string();
    for (char& ch : info) {
        if (ch == '\r' || ch == '\n') ch = ' ';
    }
    const pid_t pid = fork();
    if (pid == 0) {
        setsid();
        std::vector<const char*> args = {exe, "--crash-report"};
        if (!log_path.empty()) {
            args.push_back("--crash-log");
            args.push_back(log_path.c_str());
        }
        if (!info.empty()) {
            args.push_back("--crash-info");
            args.push_back(info.c_str());
        }
        args.push_back(nullptr);
        execv(exe, const_cast<char* const*>(args.data()));
        _exit(127);
    }
#endif
}

int MaybeRunCrashReportMode(int argc, char** argv) {
    bool is_report = false;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] && std::strcmp(argv[i], "--crash-report") == 0) {
            is_report = true;
            break;
        }
    }
    if (!is_report) {
        return -1;
    }

#ifdef _WIN32
    std::vector<std::wstring> args;
    int wargc = 0;
    if (LPWSTR* list = CommandLineToArgvW(GetCommandLineW(), &wargc)) {
        args.assign(list, list + wargc);
        LocalFree(list);
    }
    auto arg_after = [&](const wchar_t* flag) -> std::wstring {
        for (size_t i = 1; i + 1 < args.size(); ++i) {
            if (_wcsicmp(args[i].c_str(), flag) == 0) return args[i + 1];
        }
        return {};
    };
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path exe_dir = std::filesystem::path(exe).parent_path();

    std::wstring log_w = arg_after(L"--crash-log");
    const std::filesystem::path log_fs = log_w.empty() ? FindCurrentLogFile(exe_dir) : std::filesystem::path(log_w);
    const std::wstring crash_info_w = arg_after(L"--crash-info");
    const std::string crash_info = WideToUtf8(crash_info_w);
    const std::wstring log_name = log_fs.empty() ? L"" : log_fs.filename().wstring();
    const bool pt = IsPortugueseIni(exe_dir);

    std::wstring text;
    if (pt) {
        text = L"O LEGO Dimensions PC Enhanced fechou inesperadamente.\n\n";
        if (!crash_info_w.empty()) text += L"Erro: " + crash_info_w + L"\n";
        if (!log_name.empty()) text += L"Log da sessão: " + log_name + L"\n";
        text += L"\nDeseja abrir uma página de Issue pré-preenchida no GitHub agora?\n"
                L"(O arquivo de log também será destacado no Explorer para você anexar.)";
    } else {
        text = L"LEGO Dimensions PC Enhanced closed unexpectedly.\n\n";
        if (!crash_info_w.empty()) text += L"Crash: " + crash_info_w + L"\n";
        if (!log_name.empty()) text += L"Session log: " + log_name + L"\n";
        text += L"\nOpen a pre-filled GitHub Issue page now?\n"
                L"(Your log file will also be highlighted in Explorer so you can drag & drop it.)";
    }

    const int answer = MessageBoxW(nullptr, text.c_str(), L"LEGO Dimensions PC Enhanced - Crash Report",
                                   MB_YESNO | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
    if (answer != IDYES) {
        return 0;
    }

    const std::wstring url = Utf8ToWide(BuildIssueUrl(log_fs, crash_info));
    ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);

    std::error_code ec;
    if (!log_fs.empty() && std::filesystem::is_regular_file(log_fs, ec)) {
        const std::wstring sel = L"/select,\"" + log_fs.wstring() + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", sel.c_str(), nullptr, SW_SHOWNORMAL);
    }
    return 0;
#else
    auto arg_after = [&](const char* flag) -> std::string {
        for (int i = 1; i + 1 < argc; ++i) {
            if (argv[i] && std::strcmp(argv[i], flag) == 0 && argv[i + 1]) return argv[i + 1];
        }
        return {};
    };
    char exe[PATH_MAX] = {};
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    const std::filesystem::path exe_dir = (n > 0) ? std::filesystem::path(std::string(exe, static_cast<size_t>(n))).parent_path()
                                                  : std::filesystem::current_path();
    const std::string log_arg = arg_after("--crash-log");
    const std::filesystem::path log_fs = log_arg.empty() ? FindCurrentLogFile(exe_dir) : std::filesystem::path(log_arg);
    const std::string crash_info = arg_after("--crash-info");
    const std::string log_name = log_fs.empty() ? "" : log_fs.filename().string();
    const bool pt = IsPortugueseIni(exe_dir);

    std::string text;
    if (pt) {
        text = "O LEGO Dimensions PC Enhanced fechou inesperadamente.\n\n";
        if (!crash_info.empty()) text += "Erro: " + crash_info + "\n";
        if (!log_name.empty()) text += "Log da sessao: " + log_name + "\n";
        text += "\nAbrir uma pagina de Issue pre-preenchida no GitHub agora?";
    } else {
        text = "LEGO Dimensions PC Enhanced closed unexpectedly.\n\n";
        if (!crash_info.empty()) text += "Crash: " + crash_info + "\n";
        if (!log_name.empty()) text += "Session log: " + log_name + "\n";
        text += "\nOpen a pre-filled GitHub Issue page now?";
    }

    int rc = RunToolSync("zenity", {"zenity", "--question", "--title=LEGO Dimensions PC Enhanced - Crash Report",
                                    "--text", text.c_str(), nullptr});
    if (rc == 127 || rc < 0) {
        rc = RunToolSync("kdialog", {"kdialog", "--title", "LEGO Dimensions PC Enhanced - Crash Report",
                                     "--yesno", text.c_str(), nullptr});
    }
    if (rc != 0) {
        return 0;
    }

    const std::string url = BuildIssueUrl(log_fs, crash_info);
    SpawnDetached("xdg-open", {"xdg-open", url.c_str(), nullptr});
    std::error_code ec;
    if (!log_fs.empty() && std::filesystem::is_regular_file(log_fs, ec)) {
        const std::string dir = log_fs.parent_path().string();
        if (!dir.empty()) {
            SpawnDetached("xdg-open", {"xdg-open", dir.c_str(), nullptr});
        }
    }
    return 0;
#endif
}

} // namespace runtime
