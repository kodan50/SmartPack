// Everything that differs between Linux (and other POSIX systems) and Windows.
// The rest of the source is plain C++17 and uses only what is here for files,
// memory-mapping, temporary folders, the terminal and the command line.
//
// All names of files are UTF-8 strings inside the program: P() makes a path from
// one, U() and G() turn a path back (G() with "/" separators, as stored in archives).
#pragma once
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>
#include "common.hpp"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <winioctl.h>
#  include <shellapi.h>
#  include <fcntl.h>
#  include <io.h>
#  include <share.h>
#  include <sys/stat.h>
#else
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace fs = std::filesystem;

inline fs::path P(const string &utf8) {
#ifdef _WIN32
    // an extended-length path (\\?\...) is used as written, so it must have no "/"
    if (utf8.compare(0, 4, "\\\\?\\") == 0) { string s = utf8; for (char &c : s) if (c == '/') c = '\\'; return fs::u8path(s); }
#endif
    return fs::u8path(utf8);
}
// a stored name (with "/") under a folder, with the separators the system wants
inline fs::path under(const fs::path &root, const string &name) { return (root / P(name)).make_preferred(); }
inline string U(const fs::path &p) { return p.u8string(); }
inline string G(const fs::path &p) { return p.generic_u8string(); }

// ---------------------------------------------------------------- names
// Names that are fine on Linux but cannot be created on Windows. Used when building
// for Windows; SMARTPACK_WINDOWS_NAMES applies it on any system, for testing.
#if defined(_WIN32) || defined(SMARTPACK_WINDOWS_NAMES)
#  define CHECK_WINDOWS_NAMES 1
// empty string = the name is fine, else the reason it is not
inline string windowsNameProblem(const string &name) {
    size_t from = 0;
    while (from <= name.size()) {
        size_t to = name.find('/', from);
        string part = name.substr(from, to == string::npos ? string::npos : to - from);
        from = to == string::npos ? name.size() + 1 : to + 1;
        for (unsigned char c : part)
            if (c < 32 || strchr("<>:\"\\|?*", c)) return "it contains a character Windows does not allow";
        if (!part.empty() && (part.back() == ' ' || part.back() == '.')) return "it ends in a space or a dot";
        string stem = part.substr(0, part.find('.'));
        while (!stem.empty() && stem.back() == ' ') stem.pop_back();
        for (char &c : stem) c = (char)toupper((unsigned char)c);
        bool reserved = stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL";
        if (stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) && stem[3] >= '1' && stem[3] <= '9') reserved = true;
        if (reserved) return "it is a reserved device name";
    }
    return "";
}
inline string lowerAscii(string s) { for (char &c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32); return s; }
#endif

// ---------------------------------------------------------------- memory-mapped files
#ifdef _WIN32
inline string osError(unsigned long code) {
    char buf[256]; DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, buf, sizeof buf, nullptr);
    while (n && (buf[n-1] == '\n' || buf[n-1] == '\r' || buf[n-1] == ' ')) n--;
    return string(buf, n) + " (" + std::to_string(code) + ")";
}
#else
inline string osError(int code) { return strerror(code); }
#endif

// Read-only, or a new file (never an existing one) of `size` bytes that is written
// through the mapping. sparse: only the parts written to are stored.
struct Map {
    u8 *p = nullptr; u64 n = 0;
    Map(const string &path, bool create = false, u64 size = 0, bool sparse = false) {
#ifdef _WIN32
        fs::path pp = P(path);
        HANDLE h = CreateFileW(pp.c_str(), create ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               create ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) fail("cannot open " + path + ": " + osError(GetLastError()));
        auto drop = [&] { CloseHandle(h); if (create) DeleteFileW(pp.c_str()); };
        if (GetFileType(h) != FILE_TYPE_DISK) { drop(); fail("not a regular file: " + path); }
        if (create) {
            n = size;
            DWORD ignored;
            if (sparse) DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ignored, nullptr);
            LARGE_INTEGER at; at.QuadPart = (LONGLONG)n;
            if (n && (!SetFilePointerEx(h, at, nullptr, FILE_BEGIN) || !SetEndOfFile(h))) { drop(); fail("cannot allocate " + path + " (disk full?)"); }
        } else {
            LARGE_INTEGER sz;
            if (!GetFileSizeEx(h, &sz)) { drop(); fail("cannot read the size of " + path); }
            n = (u64)sz.QuadPart;
        }
        if (n) {
            HANDLE m = CreateFileMappingW(h, nullptr, create ? PAGE_READWRITE : PAGE_READONLY, (DWORD)(n >> 32), (DWORD)n, nullptr);
            void *v = m ? MapViewOfFile(m, create ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, 0) : nullptr;
            if (m) CloseHandle(m);
            if (!v) { drop(); fail("mmap failed: " + path); }
            p = (u8 *)v;
        }
        if (create) file = h; else CloseHandle(h);          // a new file's handle stays for flush()
#else
        int fd = open(path.c_str(), create ? O_RDWR | O_CREAT | O_EXCL : O_RDONLY, 0644);
        if (fd < 0) fail("cannot open " + path + ": " + osError(errno));
        if (create) {
            n = size;
            if (n && (sparse ? ftruncate(fd, (off_t)n) != 0 : posix_fallocate(fd, 0, n) != 0)) {
                close(fd); unlink(path.c_str());
                fail("cannot allocate " + path + " (disk full?)");
            }
        }
        else { struct stat st; if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); fail("not a regular file: " + path); } n = st.st_size; }
        if (n) {
            void *m = mmap(nullptr, n, create ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, 0);
            if (m == MAP_FAILED) { close(fd); if (create) unlink(path.c_str()); fail("mmap failed: " + path); }
            p = (u8 *)m;
        }
        close(fd);
#endif
    }
    ~Map() {
#ifdef _WIN32
        if (p) UnmapViewOfFile(p);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
#else
        if (p) munmap(p, n);
#endif
    }
    Map(const Map &) = delete;
    // write what was changed through the mapping out to the file; wait: until it is on disk
    void flush(bool wait) {
        if (!p) return;
#ifdef _WIN32
        if (!FlushViewOfFile(p, 0) || (wait && file != INVALID_HANDLE_VALUE && !FlushFileBuffers(file))) fail("write failed");
#else
        if (msync(p, n, wait ? MS_SYNC : MS_ASYNC)) fail("write failed");
#endif
    }
    // Done with [off, off+len) for now: drop it from this process's memory. The data
    // stays valid (touching it again reads it back from the system's cache or disk).
    void release(u64 off, u64 len) {
        if (!p || !len) return;
        const u64 from = off & ~(u64)0xffff;       // a multiple of every page size in use
#ifdef _WIN32
        VirtualUnlock(p + from, off + len - from);  // on pages that are not locked, this trims them
#else
        madvise(p + from, off + len - from, MADV_DONTNEED);
#endif
    }
    // random: the file will be read in no particular order, so skip read-ahead
    void advise(bool random) {
#ifndef _WIN32
        if (p) madvise(p, n, random ? MADV_RANDOM : MADV_NORMAL);
#else
        (void)random;
#endif
    }
#ifdef _WIN32
private:
    HANDLE file = INVALID_HANDLE_VALUE;
#endif
};

// ---------------------------------------------------------------- other files and folders
// A new file for writing that must not exist yet, or null.
inline FILE *createNew(const fs::path &p) {
#ifdef _WIN32
    int fd;
    if (_wsopen_s(&fd, p.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _SH_DENYNO, _S_IREAD | _S_IWRITE)) return nullptr;
    FILE *f = _fdopen(fd, "wb");
    if (!f) _close(fd);
    return f;
#else
    return fopen(p.c_str(), "wbx");
#endif
}
// flush a file's data to disk
inline bool syncFile(FILE *f) {
#ifdef _WIN32
    return fflush(f) == 0 && _commit(_fileno(f)) == 0;
#else
    return fflush(f) == 0 && fsync(fileno(f)) == 0;
#endif
}
// a new folder that only this user can use; false if it exists or cannot be made
inline bool makePrivateDir(const fs::path &p) {
#ifdef _WIN32
    std::error_code ec; return fs::create_directory(p, ec);
#else
    return mkdir(p.c_str(), 0700) == 0;
#endif
}
// a new, empty, private folder named PREFIX + random letters inside `parent`
inline fs::path makeTempDir(const fs::path &parent, const string &prefix) {
    static std::mt19937_64 rng{std::random_device{}()};
    for (int tries = 0; tries < 100; tries++) {
        string name = prefix;
        for (int i = 0; i < 8; i++) name += "abcdefghijklmnopqrstuvwxyz0123456789"[rng() % 36];
        if (makePrivateDir(parent / P(name))) return parent / P(name);
    }
    fail("cannot create a folder in " + U(parent));
}

// ---------------------------------------------------------------- terminal and command line
// progress lines are for a person at a terminal, or a program that asks for them
inline bool showProgress() {
    if (getenv("SMARTPACK_PROGRESS")) return true;
#ifdef _WIN32
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(2) != 0;
#endif
}
// Output and input carry bytes (UTF-8 names, one per line or NUL-terminated), so
// Windows must not turn "\n" into "\r\n" or stop at Ctrl-Z.
inline void binaryStdio() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
}
// the arguments after the program name, as UTF-8
inline vector<string> commandLine(int argc, char **argv) {
#ifdef _WIN32
    (void)argc; (void)argv;
    int n = 0;
    LPWSTR *w = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!w) fail("cannot read the command line");
    vector<string> out;
    for (int i = 1; i < n; i++) {
        int len = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, nullptr, 0, nullptr, nullptr);
        string s(len > 0 ? len - 1 : 0, '\0');
        if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w[i], -1, &s[0], len, nullptr, nullptr);
        out.push_back(s);
    }
    LocalFree(w);
    return out;
#else
    return vector<string>(argv + 1, argv + argc);
#endif
}
