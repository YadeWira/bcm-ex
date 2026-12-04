/*

BCM - A BWT-based file compressor

Copyright (C) 2008-2021 Ilya Muravyov

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

*/

/*

Operating-system layer of the command line (bcm-ex 2.2).

This file is new in bcm-ex, Copyright (C) 2026 Yade Wira Bravo, and is
distributed under the same Apache License, Version 2.0, as the rest of the
work. It is included by cli.h after platform.h.

Every path handed to these functions is UTF-8. On Windows they convert it to
UTF-16 and use the wide API, so any file name works whatever the console code
page is; elsewhere the bytes go to the system unchanged.

  Files     Open, OpenRead, CreateExclusive, Stat, IsDir, Remove, Rename,
            SyncFile, SyncDir, SameFile, CopyTimes, ListDir, TempDir
  Process   Pid, PidAlive, InstallCancel, SetTempToRemove
  Console   IsTty, ConsoleColor, ConsoleUtf8, Write (UTF-8 even on a legacy
            Windows console), TermWidth
  System    SystemName, Args (UTF-8 argv on Windows)

*/

#ifndef BCM_SYS_H
#define BCM_SYS_H

#include <errno.h>
#include <signal.h>
#include <string>
#include <vector>
#include <algorithm>

#if defined(_WIN32)
#  include <direct.h>
#else
#  include <dirent.h>
#  include <fcntl.h>
#  include <sys/ioctl.h>
#  include <sys/utsname.h>
#  include <unistd.h>
#endif

namespace sys
{

#if defined(_WIN32)

static std::wstring Wide(const std::string& s)
{
    if (s.empty())
        return std::wstring();
    const int n=MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), NULL, 0);
    std::wstring w(size_t(n>0? n: 0), L'\0');
    if (n>0)
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), &w[0], n);
    return w;
}

// A path for the wide file API. A full path of MAX_PATH (260) characters or
// more gets the \\?\ prefix, which lifts the limit to about 32767; shorter
// paths, and device names such as NUL, are passed unchanged.
static std::wstring WPath(const std::string& s)
{
    const std::wstring w=Wide(s);
    if (w.empty() || w.compare(0, 4, L"\\\\?\\")==0 || w.compare(0, 4, L"\\\\.\\")==0)
        return w;
    const DWORD n=GetFullPathNameW(w.c_str(), 0, NULL, NULL);
    if (n==0 || n<MAX_PATH-12) // 248: the limit for a directory
        return w;
    std::wstring full(n, L'\0');
    const DWORD m=GetFullPathNameW(w.c_str(), n, &full[0], NULL);
    if (m==0 || m>=n)
        return w;
    full.resize(m);
    if (full.compare(0, 2, L"\\\\")==0)
        return L"\\\\?\\UNC\\"+full.substr(2); // \\server\share\...
    return L"\\\\?\\"+full;
}

static std::string Utf8(const wchar_t* w)
{
    const int n=WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n<=1)
        return std::string();
    std::string s(size_t(n-1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, NULL, NULL);
    return s;
}

static void SetErrno(DWORD e)
{
    switch (e)
    {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_BAD_PATHNAME:
    case ERROR_INVALID_DRIVE: case ERROR_BAD_NETPATH: case ERROR_BAD_NET_NAME: errno=ENOENT; break;
    case ERROR_INVALID_NAME: errno=EINVAL; break;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION:
    case ERROR_CANNOT_MAKE: errno=EACCES; break;
    case ERROR_WRITE_PROTECT: errno=EROFS; break;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: errno=EEXIST; break;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: errno=ENOSPC; break;
    case ERROR_NOT_SAME_DEVICE: errno=EXDEV; break;
    case ERROR_DIRECTORY: errno=ENOTDIR; break;
    case ERROR_FILENAME_EXCED_RANGE: errno=ENAMETOOLONG; break;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: errno=ENOMEM; break;
    case ERROR_BROKEN_PIPE: case ERROR_NO_DATA: errno=EPIPE; break;
    default: errno=EIO; break;
    }
}

// The command line as UTF-8, whatever the code page.
static std::vector<std::string> Args(int argc, char** argv)
{
    std::vector<std::string> v;
    int n=0;
    LPWSTR* w=NULL;
    typedef LPWSTR* (WINAPI* ToArgv)(LPCWSTR, int*);
    // shell32 is loaded on demand so the executable keeps importing only
    // KERNEL32 and msvcrt.
    HMODULE sh=LoadLibraryA("shell32.dll");
    ToArgv f=sh? (ToArgv)(void*)GetProcAddress(sh, "CommandLineToArgvW"): NULL;
    if (f)
        w=f(GetCommandLineW(), &n);
    if (w && n==argc)
    {
        // cmd.exe passes wildcards through; expand them here, on the UTF-16
        // arguments, as a POSIX shell would. Options, and patterns that match
        // nothing, are kept as typed.
        bool only_files=false;
        for (int i=0; i<n; ++i)
        {
            const std::wstring a=w[i];
            if (i>0 && !only_files && a==L"--")
                only_files=true;
            const bool option=!only_files && !a.empty() && a[0]==L'-';
            if (i==0 || option || a.find_first_of(L"*?")==std::wstring::npos)
            {
                v.push_back(Utf8(a.c_str()));
                continue;
            }
            const size_t slash=a.find_last_of(L"/\\:");
            const std::wstring dir= slash==std::wstring::npos? std::wstring(): a.substr(0, slash+1);
            std::vector<std::string> found;
            WIN32_FIND_DATAW fd;
            HANDLE fh=FindFirstFileW(a.c_str(), &fd);
            if (fh!=INVALID_HANDLE_VALUE)
            {
                do
                {
                    const std::wstring name=fd.cFileName;
                    if (name==L"." || name==L"..")
                        continue;
                    const size_t base= slash==std::wstring::npos? 0: slash+1;
                    if (name[0]==L'.' && (base>=a.size() || a[base]!=L'.'))
                        continue; // like a shell: * does not match .names
                    found.push_back(Utf8((dir+name).c_str()));
                } while (FindNextFileW(fh, &fd));
                FindClose(fh);
            }
            if (found.empty())
                v.push_back(Utf8(a.c_str()));
            else
            {
                std::sort(found.begin(), found.end());
                v.insert(v.end(), found.begin(), found.end());
            }
        }
    }
    else
    {
        for (int i=0; i<argc; ++i)
            v.push_back(argv[i]);
    }
    if (w)
        LocalFree(w);
    return v;
}

// Opened with FILE_SHARE_DELETE, so the cancel handler can delete it while it
// is open.
static FILE* OpenHandle(const std::string& path, DWORD access, DWORD disp, const char* mode)
{
    HANDLE h=CreateFileW(WPath(path).c_str(), access,
                         FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h==INVALID_HANDLE_VALUE)
    {
        SetErrno(GetLastError());
        return NULL;
    }
    const int fd=_open_osfhandle((intptr_t)h, access==GENERIC_READ? _O_RDONLY|_O_BINARY: _O_WRONLY|_O_BINARY);
    if (fd<0)
    {
        CloseHandle(h);
        return NULL;
    }
    FILE* f=_fdopen(fd, mode);
    if (!f)
        _close(fd);
    return f;
}

static FILE* OpenRead(const std::string& path)
{
    return OpenHandle(path, GENERIC_READ, OPEN_EXISTING, "rb");
}

// A new file that must not exist yet (the temporary).
static FILE* CreateExclusive(const std::string& path)
{
    return OpenHandle(path, GENERIC_WRITE, CREATE_NEW, "wb");
}

static time_t FileTimeToTime(const FILETIME& ft)
{
    ULARGE_INTEGER t;
    t.LowPart=ft.dwLowDateTime;
    t.HighPart=ft.dwHighDateTime;
    return time_t((t.QuadPart-116444736000000000ULL)/10000000ULL);
}

static int Stat(const std::string& path, bcm_stat_t* st)
{
    const std::wstring w=WPath(path);
    if (w.compare(0, 4, L"\\\\?\\")!=0)
        return _wstati64(w.c_str(), st);
    // msvcrt's stat does not take \\?\ paths: fill in what bcm uses.
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(w.c_str(), GetFileExInfoStandard, &d))
    {
        SetErrno(GetLastError());
        return -1;
    }
    memset(st, 0, sizeof *st);
    st->st_mode=(d.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)? _S_IFDIR|_S_IREAD|_S_IEXEC:
                _S_IFREG|_S_IREAD|((d.dwFileAttributes&FILE_ATTRIBUTE_READONLY)? 0: _S_IWRITE);
    st->st_nlink=1;
    st->st_size=(S64(d.nFileSizeHigh)<<32)|S64(d.nFileSizeLow);
    st->st_atime=FileTimeToTime(d.ftLastAccessTime);
    st->st_mtime=FileTimeToTime(d.ftLastWriteTime);
    st->st_ctime=FileTimeToTime(d.ftCreationTime);
    return 0;
}

static int FStat(FILE* f, bcm_stat_t* st)
{
    return _fstati64(_fileno(f), st);
}

// A file on disk, not a pipe, console or device.
static bool IsRegularFile(FILE* f)
{
    const HANDLE h=(HANDLE)_get_osfhandle(_fileno(f));
    return h!=INVALID_HANDLE_VALUE && GetFileType(h)==FILE_TYPE_DISK;
}

// NUL, CON, COM1... (with any extension or directory): written directly.
static bool IsDeviceName(const std::string& path)
{
    std::string b=path.substr(path.find_last_of("/\\:")==std::string::npos? 0:
                              path.find_last_of("/\\:")+1);
    b=b.substr(0, b.find('.'));
    while (!b.empty() && (b[b.size()-1]==' '))
        b.erase(b.size()-1);
    for (size_t i=0; i<b.size(); ++i)
        if (b[i]>='a' && b[i]<='z')
            b[i]=char(b[i]-32);
    if (b=="NUL" || b=="CON" || b=="PRN" || b=="AUX" || b=="CONOUT$")
        return true;
    return b.size()==4 && (b.compare(0, 3, "COM")==0 || b.compare(0, 3, "LPT")==0) &&
           b[3]>='1' && b[3]<='9';
}

// An existing output that is not a regular file (a device): no temporary,
// no rename.
static bool IsSpecialOutput(const std::string& path)
{
    if (IsDeviceName(path))
        return true;
    const DWORD a=GetFileAttributesW(WPath(path).c_str());
    return a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_DEVICE);
}

static FILE* OpenDirect(const std::string& path)
{
    return OpenHandle(path, GENERIC_WRITE, OPEN_EXISTING, "wb");
}

static bool IsDir(const std::string& path)
{
    const DWORD a=GetFileAttributesW(WPath(path).c_str());
    return a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_DIRECTORY);
}

static bool Exists(const std::string& path)
{
    return GetFileAttributesW(WPath(path).c_str())!=INVALID_FILE_ATTRIBUTES;
}

static int Remove(const std::string& path)
{
    if (DeleteFileW(WPath(path).c_str()))
        return 0;
    SetErrno(GetLastError());
    return -1;
}

// Moves the temporary to its final name. Without replace, an existing file is
// never overwritten: -1 with errno EEXIST.
static int Rename(const std::string& from, const std::string& to, bool replace)
{
    DWORD fl=MOVEFILE_WRITE_THROUGH;
    if (replace)
        fl|=MOVEFILE_REPLACE_EXISTING;
    if (MoveFileExW(WPath(from).c_str(), WPath(to).c_str(), fl))
        return 0;
    SetErrno(GetLastError());
    return -1;
}

static int SyncFile(FILE* f)
{
    return _commit(_fileno(f));
}

static int SyncDir(const std::string&)
{
    return 0; // MOVEFILE_WRITE_THROUGH already waited for the rename
}

static bool SameFile(FILE* f, const std::string& path)
{
    BY_HANDLE_FILE_INFORMATION a, b;
    HANDLE h=(HANDLE)_get_osfhandle(_fileno(f));
    if (h==INVALID_HANDLE_VALUE || !GetFileInformationByHandle(h, &a))
        return false; // a pipe or a console: it cannot be a file
    HANDLE o=CreateFileW(WPath(path).c_str(), 0, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (o==INVALID_HANDLE_VALUE)
        return false;
    const BOOL got=GetFileInformationByHandle(o, &b);
    CloseHandle(o);
    return got && a.dwVolumeSerialNumber==b.dwVolumeSerialNumber
        && a.nFileIndexHigh==b.nFileIndexHigh && a.nFileIndexLow==b.nFileIndexLow;
}

// Through handles, so long paths work too, and to 100 ns.
static void CopyTimes(const std::string& from, const std::string& to)
{
    FILETIME a, m;
    HANDLE h=CreateFileW(WPath(from).c_str(), FILE_READ_ATTRIBUTES,
                         FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h==INVALID_HANDLE_VALUE)
        return;
    const BOOL got=GetFileTime(h, NULL, &a, &m);
    CloseHandle(h);
    if (!got)
        return;
    h=CreateFileW(WPath(to).c_str(), FILE_WRITE_ATTRIBUTES,
                  FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                  NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h==INVALID_HANDLE_VALUE)
        return;
    SetFileTime(h, NULL, &a, &m);
    CloseHandle(h);
}

// Calls f(name, mtime) for each regular file in dir.
template<class F>
static void ListDir(const std::string& dir, F f)
{
    WIN32_FIND_DATAW d;
    HANDLE h=FindFirstFileW(WPath(dir+"\\*").c_str(), &d);
    if (h==INVALID_HANDLE_VALUE)
        return;
    do
    {
        if (!(d.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))
        {
            ULARGE_INTEGER t;
            t.LowPart=d.ftLastWriteTime.dwLowDateTime;
            t.HighPart=d.ftLastWriteTime.dwHighDateTime;
            const time_t mt=time_t((t.QuadPart-116444736000000000ULL)/10000000ULL);
            f(Utf8(d.cFileName), mt);
        }
    } while (FindNextFileW(h, &d));
    FindClose(h);
}

static std::string TempDir()
{
    wchar_t w[MAX_PATH+1];
    const DWORD n=GetTempPathW(MAX_PATH+1, w);
    if (n==0 || n>MAX_PATH)
        return ".";
    std::string s=Utf8(w);
    while (s.size()>3 && (s[s.size()-1]=='\\' || s[s.size()-1]=='/'))
        s.erase(s.size()-1);
    return s;
}

static unsigned long Pid()
{
    return GetCurrentProcessId();
}

static bool PidAlive(unsigned long pid)
{
    HANDLE h=OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
    if (!h)
        return GetLastError()==ERROR_ACCESS_DENIED; // exists, not ours
    const DWORD r=WaitForSingleObject(h, 0);
    CloseHandle(h);
    return r==WAIT_TIMEOUT;
}

// The temporary the cancel handler deletes. The handler runs on its own
// thread; the path is set before the file exists and cleared after it is
// renamed or deleted.
static wchar_t g_cancel_tmp[32768];
static volatile LONG g_cancel_set=0;

static void SetTempToRemove(const std::string& path)
{
    InterlockedExchange(&g_cancel_set, 0);
    if (!path.empty())
    {
        const std::wstring w=WPath(path);
        if (w.size()<32767)
        {
            memcpy(g_cancel_tmp, w.c_str(), (w.size()+1)*sizeof(wchar_t));
            InterlockedExchange(&g_cancel_set, 1); // a full barrier
        }
    }
}

static BOOL WINAPI CancelHandler(DWORD)
{
    if (g_cancel_set)
        DeleteFileW(g_cancel_tmp); // shared for delete: gone at exit
    return FALSE; // the default handler ends the process (STATUS_CONTROL_C_EXIT)
}

static void InstallCancel()
{
    SetConsoleCtrlHandler(CancelHandler, TRUE);
}

static bool IsTty(FILE* f)
{
    return _isatty(_fileno(f))!=0;
}

static bool IsConsole(FILE* f, HANDLE* out)
{
    HANDLE h=(HANDLE)_get_osfhandle(_fileno(f));
    DWORD mode;
    if (h==INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode))
        return false;
    if (out)
        *out=h;
    return true;
}

// ANSI colour on this stream: a native console that accepts virtual terminal
// processing (Windows 10 and newer), or a terminal emulator's pty (mintty)
// that says so in TERM. Windows 7 and XP consoles get no escape codes.
static bool ConsoleColor(FILE* f)
{
    HANDLE h;
    if (IsConsole(f, &h))
    {
        DWORD mode=0;
        GetConsoleMode(h, &mode);
        if (mode&0x0004)
            return true;
        return SetConsoleMode(h, mode|0x0004)!=0; // ENABLE_VIRTUAL_TERMINAL_PROCESSING
    }
    const char* t=getenv("TERM");
    return IsTty(f) && t && *t && strcmp(t, "dumb")!=0;
}

static bool ConsoleUtf8(FILE* f)
{
    if (IsConsole(f, NULL))
        return GetConsoleOutputCP()==65001;
    const char* l=getenv("LC_ALL");
    if (!l || !*l) l=getenv("LC_CTYPE");
    if (!l || !*l) l=getenv("LANG");
    return l && (strstr(l, "UTF-8") || strstr(l, "utf8") || strstr(l, "UTF8") || strstr(l, "utf-8"));
}

// Writes UTF-8 text. A native console gets it through WriteConsoleW, so names
// show correctly whatever its code page; a file or a pipe gets the bytes.
static void Write(FILE* f, const std::string& s)
{
    HANDLE h;
    if (IsConsole(f, &h))
    {
        fflush(f);
        const std::wstring w=Wide(s);
        DWORD done;
        WriteConsoleW(h, w.c_str(), DWORD(w.size()), &done, NULL);
        return;
    }
    fwrite(s.data(), 1, s.size(), f);
}

static int TermWidth(FILE* f)
{
    HANDLE h;
    CONSOLE_SCREEN_BUFFER_INFO ci;
    if (IsConsole(f, &h) && GetConsoleScreenBufferInfo(h, &ci))
        return ci.srWindow.Right-ci.srWindow.Left+1;
    return 80;
}

static std::string SystemName()
{
    // GetVersionEx lies to programs without a manifest; ntdll does not.
    typedef LONG (WINAPI* RtlGetVersionFn)(OSVERSIONINFOW*);
    OSVERSIONINFOW vi;
    memset(&vi, 0, sizeof(vi));
    vi.dwOSVersionInfoSize=sizeof(vi);
    HMODULE nt=GetModuleHandleA("ntdll.dll");
    RtlGetVersionFn f=nt? (RtlGetVersionFn)(void*)GetProcAddress(nt, "RtlGetVersion"): NULL;
    char b[96];
    if (f && f(&vi)==0)
        snprintf(b, sizeof(b), "Windows %lu.%lu build %lu", (unsigned long)vi.dwMajorVersion,
                 (unsigned long)vi.dwMinorVersion, (unsigned long)vi.dwBuildNumber);
    else
        snprintf(b, sizeof(b), "Windows");
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    const char* a=si.wProcessorArchitecture==PROCESSOR_ARCHITECTURE_AMD64? "x64":
                  si.wProcessorArchitecture==PROCESSOR_ARCHITECTURE_INTEL? "x86":
                  si.wProcessorArchitecture==12? "arm64": "other";
    return std::string(b)+", "+a;
}

#else // POSIX

static std::vector<std::string> Args(int argc, char** argv)
{
    return std::vector<std::string>(argv, argv+argc);
}

static FILE* OpenRead(const std::string& path)
{
    return fopen(path.c_str(), "rb");
}

static FILE* CreateExclusive(const std::string& path)
{
    const int fd=open(path.c_str(), O_WRONLY|O_CREAT|O_EXCL, 0666);
    if (fd<0)
        return NULL;
    FILE* f=fdopen(fd, "wb");
    if (!f)
        close(fd);
    return f;
}

static int Stat(const std::string& path, bcm_stat_t* st)
{
    return stat(path.c_str(), st);
}

static int FStat(FILE* f, bcm_stat_t* st)
{
    return fstat(fileno(f), st);
}

static bool IsRegularFile(FILE* f)
{
    struct stat st;
    return fstat(fileno(f), &st)==0 && S_ISREG(st.st_mode);
}

// An existing output that is not a regular file or a directory (a device, a
// FIFO, a socket), followed through symlinks: written directly, never
// replaced by a rename.
static bool IsSpecialOutput(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st)==0 && !S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode);
}

static FILE* OpenDirect(const std::string& path)
{
    return fopen(path.c_str(), "wb");
}

static bool IsDir(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st)==0 && S_ISDIR(st.st_mode);
}

static bool Exists(const std::string& path)
{
    struct stat st;
    return lstat(path.c_str(), &st)==0;
}

static int Remove(const std::string& path)
{
    return unlink(path.c_str());
}

// Without replace, link() + unlink() never overwrites an existing name. File
// systems without hard links (FAT, some network shares) fall back to a check
// and rename().
static int Rename(const std::string& from, const std::string& to, bool replace)
{
    if (replace)
        return rename(from.c_str(), to.c_str());
    if (link(from.c_str(), to.c_str())==0)
    {
        unlink(from.c_str());
        return 0;
    }
    if (errno==EEXIST)
        return -1;
    if (Exists(to))
    {
        errno=EEXIST;
        return -1;
    }
    return rename(from.c_str(), to.c_str());
}

static int SyncFile(FILE* f)
{
    return fsync(fileno(f));
}

static int SyncDir(const std::string& dir)
{
    const int fd=open(dir.c_str(), O_RDONLY);
    if (fd<0)
        return -1;
    const int r=fsync(fd);
    close(fd);
    return r;
}

static bool SameFile(FILE* f, const std::string& path)
{
    struct stat a, b;
    if (fstat(fileno(f), &a)!=0 || stat(path.c_str(), &b)!=0)
        return false;
    return a.st_dev==b.st_dev && a.st_ino==b.st_ino;
}

static void CopyTimes(const std::string& from, const std::string& to)
{
    struct stat st;
    if (stat(from.c_str(), &st)==0)
    {
        struct utimbuf ub;
        ub.actime=st.st_atime;
        ub.modtime=st.st_mtime;
        utime(to.c_str(), &ub);
    }
}

template<class F>
static void ListDir(const std::string& dir, F f)
{
    DIR* d=opendir(dir.c_str());
    if (!d)
        return;
    while (struct dirent* e=readdir(d))
    {
        struct stat st;
        const std::string p=dir+"/"+e->d_name;
        if (lstat(p.c_str(), &st)==0 && S_ISREG(st.st_mode))
            f(std::string(e->d_name), st.st_mtime);
    }
    closedir(d);
}

static std::string TempDir()
{
    const char* t=getenv("TMPDIR");
    return t && *t? std::string(t): std::string("/tmp");
}

static unsigned long Pid()
{
    return (unsigned long)getpid();
}

static bool PidAlive(unsigned long pid)
{
    return kill(pid_t(pid), 0)==0 || errno==EPERM;
}

static char g_cancel_tmp[4096];
static volatile sig_atomic_t g_cancel_set=0;

static void SetTempToRemove(const std::string& path)
{
    g_cancel_set=0;
    if (!path.empty() && path.size()<sizeof(g_cancel_tmp))
    {
        memcpy(g_cancel_tmp, path.c_str(), path.size()+1);
        __sync_synchronize(); // the name is complete before the flag is seen
        g_cancel_set=1;
    }
}

// SIGINT, SIGTERM, SIGHUP, SIGPIPE: delete the temporary, then die of the same signal
// (exit status 128 + the signal). unlink() is async-signal-safe.
static void CancelHandler(int sig)
{
    if (g_cancel_set)
        unlink(g_cancel_tmp);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void InstallCancel()
{
    signal(SIGINT, CancelHandler);
    signal(SIGTERM, CancelHandler);
    signal(SIGHUP, CancelHandler);
    signal(SIGPIPE, CancelHandler);
}

static bool IsTty(FILE* f)
{
    return isatty(fileno(f))!=0;
}

static bool ConsoleColor(FILE* f)
{
    const char* t=getenv("TERM");
    return IsTty(f) && t && *t && strcmp(t, "dumb")!=0;
}

static bool ConsoleUtf8(FILE*)
{
    const char* l=getenv("LC_ALL");
    if (!l || !*l) l=getenv("LC_CTYPE");
    if (!l || !*l) l=getenv("LANG");
    return l && (strstr(l, "UTF-8") || strstr(l, "utf8") || strstr(l, "UTF8") || strstr(l, "utf-8"));
}

static void Write(FILE* f, const std::string& s)
{
    fwrite(s.data(), 1, s.size(), f);
}

static int TermWidth(FILE* f)
{
#if defined(TIOCGWINSZ)
    struct winsize ws;
    if (ioctl(fileno(f), TIOCGWINSZ, &ws)==0 && ws.ws_col>0)
        return ws.ws_col;
#endif
    (void)f;
    return 80;
}

static std::string SystemName()
{
    struct utsname u;
    if (uname(&u)!=0)
        return "unknown";
    return std::string(u.sysname)+" "+u.release+", "+u.machine;
}

#endif

} // namespace sys

#endif // BCM_SYS_H
