/**
 * \file Log.cpp
 * \ingroup app
 * \brief Sinks of the debug log: debugger output and optional log file.
 *
 * The debugger output is written on the calling thread, so it stays in order
 * with whatever else the debugger shows. The file is written by one
 * background thread: a log statement only captures its call stack and appends
 * the finished line to a queue. Resolving the call stack (dbghelp), the UTF-8
 * conversion and the disk I/O all happen on the writer thread, so neither the
 * UI thread nor the hook thread ever waits for the file system - the hook
 * thread in particular must answer the low-level mouse hook quickly.
 *
 * The approach and the format of the call stack column follow ClipWatch.
 */
#include "Log.h"

#include <dbghelp.h>
#include <shellapi.h>
#include <shlobj.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cwchar>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#if defined(_MSC_VER)
#pragma comment(lib, "dbghelp.lib")
/// Keeps a function out of its callers, so the frames to skip stay countable.
#define MFLY_NOINLINE __declspec(noinline)
#else
#define MFLY_NOINLINE __attribute__((noinline))
#endif

namespace mfly::log {
namespace {

/// Rotate the log file once it grows past this size. The call stacks make the
/// lines several times longer than before, hence more than the former 1 MiB.
constexpr LONGLONG kMaxFileBytes = 8LL << 20;  // 8 MiB

/// Number of stack frames captured per entry.
constexpr USHORT kMaxFrames = 24;

/// Upper bound of queued entries; beyond it new entries are dropped (and counted).
constexpr size_t kMaxQueuedRecords = 20000;

/**
 * First line of every log file. The column names follow the ClipWatch
 * spelling; LogViewer, LogViewPlus and Excel show them as column titles.
 */
constexpr char kHeader[] =
    "Zeit\tProzess\tThread\tLogLevel\tDuration(ms)\tMessage\tFunction\tLogSource\tDetail\tCallstack\r\n";

/// UTF-8 byte order mark.
constexpr char kBom[] = "\xEF\xBB\xBF";

/// One queued log entry: the finished columns plus the raw call stack.
struct Record {
    std::wstring                  line;        ///< Eight columns, without the call stack.
    std::array<void*, kMaxFrames> frames{};    ///< Return addresses, innermost first.
    USHORT                        frameCount = 0;
};

/// Everything shared between the logging threads and the writer.
struct State {
    std::mutex              mutex;          ///< Guards everything below except \c fileLogging.
    std::condition_variable wake;           ///< Signals the writer: queue filled or stop requested.
    std::deque<Record>      queue;          ///< Lines waiting for the writer.
    std::thread             writer;         ///< The background writer, joinable while it runs.
    bool                    running = false;///< Writer accepts records.
    size_t                  dropped = 0;    ///< Records lost to a full queue since the last batch.
    std::wstring            filePath;       ///< Cached path of the log file.
    std::atomic<bool>       fileLogging{false};  ///< Fast check for the callers.
};

/**
 * \brief The logger state, intentionally never destroyed.
 *
 * Log statements can still run while static objects are torn down at the end
 * of the process. A destroyed mutex - or a destroyed, still joinable
 * \c std::thread, which calls \c std::terminate - would turn such a late entry
 * into a crash, so the state is leaked on purpose (as in ClipWatch).
 */
State& GetState() {
    static State* state = new State();
    return *state;
}

/**
 * \brief Widens a narrow literal (\c __FILE__, \c __FUNCTION__).
 * \param text Source text, interpreted as UTF-8.
 * \return The widened text.
 */
std::wstring Widen(const char* text) {
    if (!text || !*text) return std::wstring();

    const int needed = ::MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (needed <= 1) return std::wstring();

    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text, -1, out.data(), needed);
    return out;
}

/**
 * \brief Converts wide text to UTF-8, which is what the file holds.
 * \param text Text to convert.
 * \return The UTF-8 bytes.
 */
std::string ToUtf8(std::wstring_view text) {
    if (text.empty()) return std::string();

    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                             static_cast<int>(text.size()),
                                             nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return std::string();

    std::string out(static_cast<size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                          out.data(), needed, nullptr, nullptr);
    return out;
}

/**
 * \brief The source path for the LogSource column, as \c __FILE__ gives it.
 *
 * Kept in full - LogViewer opens the source file from this column, which
 * needs the absolute path. MSVC is told to produce one with \c /FC
 * (MinFlyout.props, CMakeLists.txt); CMake hands MinGW absolute paths anyway.
 * Forward slashes are turned into backslashes so the column reads like a
 * Windows path whichever compiler built the binary.
 *
 * \param path Path from \c __FILE__.
 * \return The full path.
 */
std::wstring SourcePath(const char* path) {
    std::wstring full = Widen(path);
    for (wchar_t& c : full) {
        if (c == L'/') c = L'\\';
    }
    return full;
}

/// \return Local time as "yyyy-MM-dd HH:mm:ss.fff".
std::wstring Timestamp() {
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    return dformat(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03}",
                   st.wYear, st.wMonth, st.wDay,
                   st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

/**
 * \brief The process column, "1234 (MinFlyout)", as in ClipWatch.
 *
 * Built once; the pid tells the runs in one file apart (an earlier instance's
 * lines stay in the file until it is rotated), the name the programs when
 * logs are merged in LogViewer.
 */
const std::wstring& ProcessColumn() {
    static const std::wstring column = [] {
        wchar_t path[MAX_PATH] = {};
        const DWORD length = ::GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring name = (length > 0 && length < MAX_PATH) ? std::wstring(path, length) : L"MinFlyout";
        if (const size_t slash = name.find_last_of(L"\\/"); slash != std::wstring::npos) name.erase(0, slash + 1);
        if (const size_t dot = name.rfind(L'.'); dot != std::wstring::npos && dot > 0) name.erase(dot);
        return dformat(L"{} ({})", ::GetCurrentProcessId(), name);
    }();
    return column;
}

/**
 * \brief The thread column: "1234", or "1234 (name)" for a named thread.
 *
 * The name comes from \c GetThreadDescription (Windows 10 1607 and later,
 * resolved at run time). Cached per thread, so name a thread before its first
 * log statement.
 */
const std::wstring& ThreadColumn() {
    thread_local std::wstring column;
    if (!column.empty()) return column;

    column = std::to_wstring(::GetCurrentThreadId());
    using GetThreadDescriptionFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static const auto getDescription = reinterpret_cast<GetThreadDescriptionFn>(
        reinterpret_cast<void*>(::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"),
                                                 "GetThreadDescription")));
    PWSTR description = nullptr;
    if (getDescription && SUCCEEDED(getDescription(::GetCurrentThread(), &description)) && description) {
        if (*description) column += dformat(L" ({})", description);
        ::LocalFree(description);
    }
    return column;
}

/**
 * \brief Determines the path of the log file (next to the configuration).
 * \return Full path, or empty when \c %APPDATA% cannot be resolved.
 */
std::wstring ResolveFilePath() {
    PWSTR appData = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) {
        return std::wstring();
    }
    std::wstring path(appData);
    ::CoTaskMemFree(appData);

    path += L"\\MinFlyout";
    ::CreateDirectoryW(path.c_str(), nullptr);

    // Named after the running EXE, spelled as on disk, like ClipWatch:
    // "MinFlyout.exe-Debug.log". A renamed copy therefore gets its own file.
    wchar_t exe[MAX_PATH] = {};
    const DWORD length = ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring name = (length > 0 && length < MAX_PATH) ? std::wstring(exe, length) : L"MinFlyout.exe";
    if (const size_t slash = name.find_last_of(L"\\/"); slash != std::wstring::npos) name.erase(0, slash + 1);

    path += L"\\" + name + L"-Debug.log";
    return path;
}

/**
 * \brief Path of the previous log: "...-Debug.log" becomes "...-Debug1.log",
 *        the spelling ClipWatch uses for its older runs.
 * \param path Path of the current log file.
 */
std::wstring PreviousFilePath(const std::wstring& path) {
    constexpr std::wstring_view kExtension = L".log";
    if (path.size() > kExtension.size() &&
        std::wstring_view(path).substr(path.size() - kExtension.size()) == kExtension) {
        return path.substr(0, path.size() - kExtension.size()) + L"1" + std::wstring(kExtension);
    }
    return path + L".1";
}

/**
 * \brief Moves a log file with a different header out of the way.
 *
 * The viewers take the first line as column names. A file written before the
 * header existed, or with fewer columns (before the call stack and the process),
 * would show the new lines under the wrong titles. It is renamed to "...-Debug1.log" like
 * a rotated file and stays available there.
 *
 * Runs before the writer thread starts, so nothing else touches the file.
 *
 * \param path Path of the log file.
 * \return \c false when the file has another header but could not be moved
 *         (a viewer holding it without FILE_SHARE_DELETE); appending to it
 *         would put the lines under the wrong column titles.
 */
bool RetireFileWithOtherHeader(const std::wstring& path) {
    HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return true;  // no file yet

    constexpr size_t kBomSize = sizeof(kBom) - 1;
    constexpr size_t kHeaderSize = sizeof(kHeader) - 1;
    char start[kBomSize + kHeaderSize] = {};
    DWORD read = 0;
    const BOOL ok = ::ReadFile(file, start, sizeof(start), &read, nullptr);
    ::CloseHandle(file);
    if (!ok || read == 0) return true;  // empty: the writer adds the header

    const std::string_view actual(start, read);
    const std::string_view expected = std::string_view(kBom, kBomSize);
    if (actual.size() == sizeof(start) &&
        actual.substr(0, kBomSize) == expected &&
        actual.substr(kBomSize) == std::string_view(kHeader, kHeaderSize)) {
        return true;
    }

    const std::wstring previous = PreviousFilePath(path);
    ::DeleteFileW(previous.c_str());
    return ::MoveFileW(path.c_str(), previous.c_str()) != FALSE;
}

// ---------------------------------------------------------------------------
// Call stack
// ---------------------------------------------------------------------------

/**
 * \brief Turns captured addresses into "N  # Module  Symbol  File(Line)".
 *
 * The same layout as ClipWatch, which is what LogViewer splits into module,
 * function and source location. Frames are separated by a bare carriage
 * return; the caller puts the whole field in quotes, so the CR does not end
 * the record. dbghelp is not thread safe, so this runs on the writer thread
 * only (MinFlyout uses dbghelp nowhere else).
 *
 * \param record Entry with the captured frames.
 * \return The call stack column, without quotes; empty when there are no frames.
 */
std::wstring ResolveStack(const Record& record) {
    const HANDLE process = ::GetCurrentProcess();
    std::wstring result;

    // SYMBOL_INFOW needs room for the name behind the structure.
    alignas(SYMBOL_INFOW) std::array<unsigned char,
        sizeof(SYMBOL_INFOW) + MAX_SYM_NAME * sizeof(wchar_t)> symbolBuffer{};
    auto* symbol = reinterpret_cast<SYMBOL_INFOW*>(symbolBuffer.data());

    for (USHORT i = 0; i < record.frameCount; ++i) {
        if (record.frames[i] == nullptr) break;  // end of the usable part of the stack
        const DWORD64 address = reinterpret_cast<DWORD64>(record.frames[i]);

        std::wstring module = L"?";
        IMAGEHLP_MODULEW64 moduleInfo{};
        moduleInfo.SizeOfStruct = sizeof(moduleInfo);
        if (::SymGetModuleInfoW64(process, address, &moduleInfo)) {
            const std::wstring image = moduleInfo.LoadedImageName;
            const size_t slash = image.find_last_of(L"\\/");
            module = image.empty() ? std::wstring(moduleInfo.ModuleName)
                                   : image.substr(slash == std::wstring::npos ? 0 : slash + 1);
        }

        symbol->SizeOfStruct = sizeof(SYMBOL_INFOW);
        symbol->MaxNameLen = MAX_SYM_NAME;

        std::wstring name;
        DWORD64 displacement = 0;
        if (::SymFromAddrW(process, address, &displacement, symbol)) {
            name = symbol->Name;
        } else {
            name = dformat(L"0x{:X}", static_cast<unsigned long long>(address));
        }

        std::wstring location;
        IMAGEHLP_LINEW64 lineInfo{};
        lineInfo.SizeOfStruct = sizeof(lineInfo);
        DWORD lineDisplacement = 0;
        if (::SymGetLineFromAddrW64(process, address, &lineDisplacement, &lineInfo) &&
            lineInfo.FileName != nullptr) {
            location = dformat(L"  {}({})", lineInfo.FileName, lineInfo.LineNumber);
        }

        if (!result.empty()) result.push_back(L'\r');
        result += dformat(L"{}  # {}  {}{}", i + 1, module, name, location);
    }

    // A quote in a symbol would end the quoted field early; double it.
    for (size_t pos = result.find(L'"'); pos != std::wstring::npos;
         pos = result.find(L'"', pos + 2)) {
        result.insert(pos, 1, L'"');
    }
    return result;
}

// ---------------------------------------------------------------------------
// Writer thread
// ---------------------------------------------------------------------------

/**
 * \brief The open log file, owned by the writer thread alone.
 *
 * Stays open between batches. FILE_SHARE_DELETE lets a viewer that tails the
 * file keep running while the file is rotated.
 */
class LogFile {
public:
    explicit LogFile(std::wstring path) : path_(std::move(path)) {}
    ~LogFile() { Close(); }

    LogFile(const LogFile&) = delete;
    LogFile& operator=(const LogFile&) = delete;

    /**
     * \brief Appends a batch of UTF-8 lines in one write.
     *
     * Rotates first when the file has grown too large, and starts a fresh
     * file with BOM and header. A failed open is retried with the next batch.
     */
    void Append(const std::string& bytes) {
        if (bytes.empty()) return;
        if (file_ != INVALID_HANDLE_VALUE && Size() >= kMaxFileBytes) {
            Close();
            const std::wstring previous = PreviousFilePath(path_);
            ::DeleteFileW(previous.c_str());
            ::MoveFileW(path_.c_str(), previous.c_str());
        }
        if (file_ == INVALID_HANDLE_VALUE && !Open()) return;
        Write(bytes.data(), bytes.size());
    }

    /// Closes the handle; the next \ref Append opens the file again.
    void Close() {
        if (file_ != INVALID_HANDLE_VALUE) ::CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }

private:
    /// Opens for appending; a fresh (empty) file gets BOM and header.
    bool Open() {
        // FILE_APPEND_DATA without FILE_WRITE_DATA: every write goes to the end.
        file_ = ::CreateFileW(path_.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) return false;

        // A BOM in a fresh file makes Notepad and Excel pick UTF-8 by themselves;
        // the header names the columns for the viewers.
        if (Size() == 0) {
            Write(kBom, sizeof(kBom) - 1);
            Write(kHeader, sizeof(kHeader) - 1);
        }
        return true;
    }

    /// \return Current size of the open file, 0 on failure.
    LONGLONG Size() const {
        LARGE_INTEGER size{};
        return ::GetFileSizeEx(file_, &size) ? size.QuadPart : 0;
    }

    /// Writes all of \p data, in chunks a single WriteFile accepts.
    void Write(const char* data, size_t size) {
        while (size > 0) {
            const DWORD chunk = static_cast<DWORD>(size < (1u << 30) ? size : (1u << 30));
            DWORD written = 0;
            if (!::WriteFile(file_, data, chunk, &written, nullptr) || written == 0) return;
            data += written;
            size -= written;
        }
    }

    std::wstring path_;                         ///< Full path of the log file.
    HANDLE       file_ = INVALID_HANDLE_VALUE;  ///< Open handle, or invalid.
};

/**
 * \brief Body of the background writer thread.
 *
 * Takes the whole queue at once, formats it into one UTF-8 block and writes
 * that in a single call. Leaves only when stopping was requested \e and the
 * queue is empty, so \ref Shutdown and \ref SetFileLogging (off) flush
 * everything that was logged before.
 *
 * \param path Path of the log file.
 */
void WriterThread(std::wstring path) {
    State& state = GetState();

    NameCurrentThread(L"Log writer");

    ::SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    const bool symbols = ::SymInitializeW(::GetCurrentProcess(), nullptr, TRUE) != FALSE;

    LogFile file(std::move(path));
    std::deque<Record> batch;
    std::string bytes;

    for (;;) {
        size_t dropped = 0;
        {
            std::unique_lock<std::mutex> lock(state.mutex);
            state.wake.wait(lock, [&state] { return !state.queue.empty() || !state.running; });
            if (state.queue.empty() && !state.running) break;
            batch.swap(state.queue);
            dropped = std::exchange(state.dropped, 0);
        }

        bytes.clear();
        if (dropped > 0) {
            bytes += ToUtf8(dformat(L"{}\t{}\t{}\tWARNING\t-\t{} log entries dropped, queue full\t"
                                    L"mfly::log::WriterThread\t{}\t-\t-\r\n",
                                    Timestamp(), ProcessColumn(), ThreadColumn(), dropped,
                                    SourcePath(__FILE__) + L"(0)"));
        }
        for (const Record& record : batch) {
            std::wstring line = record.line;
            line += L'\t';
            const std::wstring stack = symbols ? ResolveStack(record) : std::wstring();
            if (stack.empty()) {
                line += L'-';
            } else {
                // Quoted: the carriage returns between the frames must not end the record.
                line += L'"';
                line += stack;
                line += L'"';
            }
            line += L"\r\n";
            bytes += ToUtf8(line);
        }
        batch.clear();
        file.Append(bytes);
    }

    file.Close();
    if (symbols) ::SymCleanup(::GetCurrentProcess());
}

/// Starts the writer thread. \pre The writer is not running.
void StartWriter(State& state) {
    {
        std::lock_guard<std::mutex> guard(state.mutex);
        state.running = true;
        state.dropped = 0;
    }
    state.writer = std::thread(WriterThread, state.filePath);
    state.fileLogging.store(true, std::memory_order_release);
}

/// Lets the writer flush the queue and waits for it. Does nothing when it is not running.
void StopWriter(State& state) {
    state.fileLogging.store(false, std::memory_order_release);
    if (!state.writer.joinable()) return;
    {
        std::lock_guard<std::mutex> guard(state.mutex);
        state.running = false;
    }
    state.wake.notify_one();
    state.writer.join();
}

/// Serializes SetFileLogging and Shutdown, which start and join the writer.
std::mutex g_controlMutex;

/**
 * \brief Writes one line to the debugger and queues it for the file.
 *
 * The call stack is captured here, on the logging thread - it cannot be
 * taken anywhere else - but only resolved later by the writer.
 *
 * \param line Line without call stack and without a trailing newline.
 * \param skip Frames of the logging machinery above this function to leave
 *             out, so that the first frame is the log statement itself.
 */
MFLY_NOINLINE void Submit(const std::wstring& line, USHORT skip) {
    ::OutputDebugStringW((line + L"\r\n").c_str());

    State& state = GetState();
    if (!state.fileLogging.load(std::memory_order_acquire)) return;

    Record record;
    record.line = line;
    record.frameCount = ::RtlCaptureStackBackTrace(static_cast<DWORD>(skip) + 1, kMaxFrames,
                                                   record.frames.data(), nullptr);
    {
        std::lock_guard<std::mutex> guard(state.mutex);
        if (!state.running) return;
        if (state.queue.size() >= kMaxQueuedRecords) {
            ++state.dropped;
            return;
        }
        state.queue.push_back(std::move(record));
    }
    state.wake.notify_one();
}

}  // namespace

MFLY_NOINLINE void writeDebugLog(const std::wstring& line) {
    Submit(line, 1);  // skip writeDebugLog itself
}

void SetFileLogging(bool enabled) {
    std::lock_guard<std::mutex> control(g_controlMutex);
    State& state = GetState();

    if (!enabled) {
        StopWriter(state);
        return;
    }
    if (state.writer.joinable()) return;  // already on

    {
        std::lock_guard<std::mutex> guard(state.mutex);
        if (state.filePath.empty()) state.filePath = ResolveFilePath();
        if (state.filePath.empty()) return;
    }
    if (!RetireFileWithOtherHeader(state.filePath)) {
        // Still there with the old header: write this run to a file of its own
        // ("...-Debug-1234.log"), so the columns match their titles.
        std::lock_guard<std::mutex> guard(state.mutex);
        const size_t dot = state.filePath.rfind(L".log");
        state.filePath = (dot == std::wstring::npos ? state.filePath : state.filePath.substr(0, dot)) +
                         dformat(L"-{}.log", ::GetCurrentProcessId());
    }
    StartWriter(state);
}

void NameCurrentThread(const wchar_t* name) {
    if (!name) return;
    using SetThreadDescriptionFn = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static const auto setDescription = reinterpret_cast<SetThreadDescriptionFn>(
        reinterpret_cast<void*>(::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"),
                                                 "SetThreadDescription")));
    if (setDescription) setDescription(::GetCurrentThread(), name);
}

void Shutdown() {
    std::lock_guard<std::mutex> control(g_controlMutex);
    StopWriter(GetState());
}

std::wstring FilePath() {
    State& state = GetState();
    std::lock_guard<std::mutex> guard(state.mutex);
    return state.filePath.empty() ? ResolveFilePath() : state.filePath;
}
// ---------------------------------------------------------------------------
// Opening the log (tray menu). Same lookup order as ClipWatch.
// ---------------------------------------------------------------------------
namespace {

/// \return \c true when \p path names an existing file (not a directory).
bool IsFile(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

/// \return Everything before the last backslash, or empty.
std::wstring ParentFolder(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? std::wstring() : path.substr(0, slash);
}

/// \return \p path in double quotes, for a command line.
std::wstring Quote(const std::wstring& path) {
    return L"\"" + path + L"\"";
}

/**
 * \brief Reads a REG_SZ value, without surrounding quotes.
 * \param value Value name, \c nullptr for the default value.
 * \return The string, or empty when the value is missing.
 */
std::wstring ReadRegistryString(HKEY root, const wchar_t* key, const wchar_t* value) {
    DWORD bytes = 0;
    if (::RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS) {
        return std::wstring();
    }

    std::wstring result(bytes / sizeof(wchar_t), L'\0');
    if (::RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, result.data(), &bytes) != ERROR_SUCCESS) {
        return std::wstring();
    }

    result.resize(std::wcslen(result.c_str()));
    if (result.size() >= 2 && result.front() == L'"' && result.back() == L'"') {
        result = result.substr(1, result.size() - 2);
    }
    return result;
}

/**
 * \brief Looks an executable up in the registry's App Paths.
 * \return Full path, or empty when the program is not installed.
 */
std::wstring FindInstalledProgram(const wchar_t* executable) {
    const std::wstring key =
        std::wstring(LR"(Software\Microsoft\Windows\CurrentVersion\App Paths\)") + executable;

    for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        const std::wstring path = ReadRegistryString(root, key.c_str(), nullptr);
        if (IsFile(path)) return path;
    }
    return std::wstring();
}

/**
 * \brief Looks a program up in the uninstall entries of the registry.
 *
 * Every installer registers there, wherever it puts the files, so this also
 * finds per-user installations below \c %LOCALAPPDATA%. The executable is
 * taken from \c InstallLocation, or else from \c DisplayIcon, which usually
 * points at it ("C:\...\App.exe,0").
 *
 * \param displayName Start of the entry's DisplayName, case-insensitive.
 * \param executable  File name of the program.
 * \return Full path, or empty.
 */
std::wstring FindUninstallEntry(std::wstring_view displayName, const wchar_t* executable) {
    struct Root {
        HKEY           key;
        const wchar_t* path;
    };
    static const Root kRoots[] = {
        {HKEY_CURRENT_USER,  LR"(Software\Microsoft\Windows\CurrentVersion\Uninstall)"},
        {HKEY_LOCAL_MACHINE, LR"(Software\Microsoft\Windows\CurrentVersion\Uninstall)"},
        {HKEY_LOCAL_MACHINE, LR"(Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall)"},
    };

    for (const Root& root : kRoots) {
        HKEY uninstall = nullptr;
        if (::RegOpenKeyExW(root.key, root.path, 0, KEY_READ, &uninstall) != ERROR_SUCCESS) continue;

        std::wstring found;
        wchar_t name[256];
        for (DWORD index = 0; found.empty(); ++index) {
            DWORD length = ARRAYSIZE(name);
            const LSTATUS status = ::RegEnumKeyExW(uninstall, index, name, &length,
                                                   nullptr, nullptr, nullptr, nullptr);
            if (status == ERROR_NO_MORE_ITEMS) break;
            if (status != ERROR_SUCCESS) continue;

            const std::wstring entry = std::wstring(root.path) + L"\\" + name;
            const std::wstring title = ReadRegistryString(root.key, entry.c_str(), L"DisplayName");
            if (title.size() < displayName.size() ||
                ::CompareStringOrdinal(title.c_str(), static_cast<int>(displayName.size()),
                                       displayName.data(), static_cast<int>(displayName.size()),
                                       TRUE) != CSTR_EQUAL) {
                continue;
            }

            std::wstring location = ReadRegistryString(root.key, entry.c_str(), L"InstallLocation");
            if (!location.empty()) {
                if (location.back() != L'\\') location += L'\\';
                if (IsFile(location + executable)) found = location + executable;
            }
            if (found.empty()) {
                std::wstring icon = ReadRegistryString(root.key, entry.c_str(), L"DisplayIcon");
                const size_t comma = icon.rfind(L',');
                if (comma != std::wstring::npos &&
                    icon.find_first_not_of(L"-0123456789", comma + 1) == std::wstring::npos) {
                    icon.erase(comma);  // icon index
                }
                if (icon.size() >= 2 && icon.front() == L'"' && icon.back() == L'"') {
                    icon = icon.substr(1, icon.size() - 2);
                }
                const size_t slash = icon.find_last_of(L"\\/");
                const wchar_t* file = icon.c_str() + (slash == std::wstring::npos ? 0 : slash + 1);
                if (::_wcsicmp(file, executable) == 0 && IsFile(icon)) found = icon;
            }
        }

        ::RegCloseKey(uninstall);
        if (!found.empty()) return found;
    }
    return std::wstring();
}

/// \return A known folder, or empty.
std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR folder = nullptr;
    if (FAILED(::SHGetKnownFolderPath(id, 0, nullptr, &folder))) return std::wstring();
    std::wstring path(folder);
    ::CoTaskMemFree(folder);
    return path;
}

/**
 * \brief LogViewPlus, which often installs outside the App Paths key.
 *
 * Tried in turn: App Paths, the uninstall entries, then the folders the
 * per-user and per-machine installers use.
 */
std::wstring FindLogViewPlus() {
    constexpr wchar_t kExecutable[] = L"LogViewPlus.exe";

    if (std::wstring path = FindInstalledProgram(kExecutable); !path.empty()) return path;
    if (std::wstring path = FindUninstallEntry(L"LogViewPlus", kExecutable); !path.empty()) return path;

    const std::wstring localAppData = KnownFolder(FOLDERID_LocalAppData);
    const std::wstring programFiles = KnownFolder(FOLDERID_ProgramFiles);
    const std::wstring programFilesX86 = KnownFolder(FOLDERID_ProgramFilesX86);
    const std::wstring candidates[] = {
        localAppData.empty()    ? std::wstring() : localAppData + L"\\LogViewPlus",
        localAppData.empty()    ? std::wstring() : localAppData + L"\\Programs\\LogViewPlus",
        programFiles.empty()    ? std::wstring() : programFiles + L"\\LogViewPlus",
        programFilesX86.empty() ? std::wstring() : programFilesX86 + L"\\LogViewPlus",
    };
    for (const std::wstring& folder : candidates) {
        if (folder.empty()) continue;
        const std::wstring path = folder + L"\\" + kExecutable;
        if (IsFile(path)) return path;
    }
    return std::wstring();
}

/**
 * \brief Environment block for a child process with the PATH read afresh.
 *
 * A process keeps the PATH it was started with (under the debugger that is
 * the one of Visual Studio), so directories added to the machine or user
 * PATH since then would be missing. They are appended from the registry.
 */
std::wstring FreshEnvironment() {
    std::wstring path;
    if (const DWORD size = ::GetEnvironmentVariableW(L"PATH", nullptr, 0); size > 0) {
        path.resize(size);
        path.resize(::GetEnvironmentVariableW(L"PATH", path.data(), size));
    }

    const std::pair<HKEY, const wchar_t*> sources[] = {
        {HKEY_LOCAL_MACHINE, LR"(SYSTEM\CurrentControlSet\Control\Session Manager\Environment)"},
        {HKEY_CURRENT_USER,  L"Environment"},
    };
    for (const auto& [root, key] : sources) {
        // RegGetValue expands REG_EXPAND_SZ and checks the type afterwards, so
        // RRF_RT_REG_SZ admits both. RRF_RT_REG_EXPAND_SZ without RRF_NOEXPAND
        // would fail with ERROR_INVALID_PARAMETER.
        constexpr DWORD kTypes = RRF_RT_REG_SZ;
        DWORD bytes = 0;
        if (::RegGetValueW(root, key, L"Path", kTypes, nullptr, nullptr, &bytes) != ERROR_SUCCESS) {
            continue;
        }
        std::wstring value(bytes / sizeof(wchar_t), L'\0');
        if (::RegGetValueW(root, key, L"Path", kTypes, nullptr, value.data(), &bytes) != ERROR_SUCCESS) {
            continue;
        }
        value.resize(std::wcslen(value.c_str()));
        if (value.empty()) continue;
        if (!path.empty() && path.back() != L';') path += L';';
        path += value;
    }

    std::wstring block;
    if (wchar_t* variables = ::GetEnvironmentStringsW(); variables != nullptr) {
        for (const wchar_t* entry = variables; *entry != L'\0'; entry += std::wcslen(entry) + 1) {
            if (::_wcsnicmp(entry, L"PATH=", 5) != 0) {
                block += entry;
                block += L'\0';
            }
        }
        ::FreeEnvironmentStringsW(variables);
    }
    block += L"PATH=" + path;
    block += L'\0';
    block += L'\0';
    return block;
}

/**
 * \brief Looks a program up on the PATH with \c where.exe.
 *
 * \c where also honours \c PATHEXT, so \c LogViewer finds \c LogViewer.exe,
 * \c .cmd or \c .bat alike.
 *
 * \param name Program name, without extension.
 * \return The first hit, or empty when nothing was found.
 */
std::wstring FindWithWhere(const wchar_t* name) {
    SECURITY_ATTRIBUTES inheritable = {sizeof(inheritable), nullptr, TRUE};
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    if (!::CreatePipe(&read, &write, &inheritable, 0)) return std::wstring();
    ::SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);

    // A GUI process may have no usable stdin, so give "where" an empty one.
    HANDLE input = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    wchar_t systemDirectory[MAX_PATH] = {};
    const UINT length = ::GetSystemDirectoryW(systemDirectory,
                                             static_cast<UINT>(ARRAYSIZE(systemDirectory)));
    std::wstring commandLine = L"\"";
    if (length > 0 && length < ARRAYSIZE(systemDirectory)) {
        commandLine += std::wstring(systemDirectory) + L"\\";
    }
    commandLine += L"where.exe\" ";
    commandLine += name;

    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = (input != INVALID_HANDLE_VALUE) ? input : nullptr;
    startup.hStdOutput = write;
    startup.hStdError = write;

    std::wstring environment = FreshEnvironment();
    PROCESS_INFORMATION process = {};
    const BOOL started = ::CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE,
                                          CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                          environment.data(), nullptr, &startup, &process);
    ::CloseHandle(write);  // otherwise ReadFile never ends
    if (input != INVALID_HANDLE_VALUE) ::CloseHandle(input);
    if (!started) {
        ::CloseHandle(read);
        return std::wstring();
    }

    std::string output;
    char buffer[512];
    DWORD count = 0;
    while (::ReadFile(read, buffer, static_cast<DWORD>(sizeof(buffer)), &count, nullptr) && count > 0) {
        output.append(buffer, count);
    }
    ::WaitForSingleObject(process.hProcess, 5000);
    DWORD exitCode = 1;
    ::GetExitCodeProcess(process.hProcess, &exitCode);
    ::CloseHandle(process.hProcess);
    ::CloseHandle(process.hThread);
    ::CloseHandle(read);

    if (const size_t end = output.find_first_of("\r\n"); end != std::string::npos) {
        output.resize(end);  // first hit only
    }
    if (exitCode != 0 || output.empty()) return std::wstring();

    const int wide = ::MultiByteToWideChar(CP_OEMCP, 0, output.data(),
                                           static_cast<int>(output.size()), nullptr, 0);
    if (wide <= 0) return std::wstring();
    std::wstring path(static_cast<size_t>(wide), L'\0');
    ::MultiByteToWideChar(CP_OEMCP, 0, output.data(), static_cast<int>(output.size()),
                          path.data(), wide);
    return IsFile(path) ? path : std::wstring();
}

/// Starts \p application with \p arguments; \return \c true on success.
bool Launch(HWND owner, const std::wstring& application, const std::wstring& arguments,
            const std::wstring& workingDirectory) {
    const HINSTANCE result = ::ShellExecuteW(
        owner, L"open", application.c_str(),
        arguments.empty() ? nullptr : arguments.c_str(),
        workingDirectory.empty() ? nullptr : workingDirectory.c_str(), SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

}  // namespace

bool OpenLog(HWND owner) {
    const std::wstring path = FilePath();
    if (!IsFile(path)) return false;

    const std::wstring folder = ParentFolder(path);

    if (const std::wstring viewer = FindWithWhere(L"LogViewer"); !viewer.empty()) {
        return Launch(owner, viewer, Quote(path), folder);
    }
    if (const std::wstring viewer = FindLogViewPlus(); !viewer.empty()) {
        return Launch(owner, viewer, Quote(path), folder);
    }
    if (const std::wstring excel = FindInstalledProgram(L"excel.exe"); !excel.empty()) {
        return Launch(owner, excel, Quote(path), folder);
    }
    // Neither is installed: hand the file to whatever is associated with it.
    return Launch(owner, path, std::wstring(), folder);
}

bool OpenLogFolder(HWND owner) {
    const std::wstring path = FilePath();
    if (IsFile(path)) {
        return Launch(owner, L"explorer.exe", L"/select," + Quote(path), std::wstring());
    }

    // No file yet: the folder itself (ResolveFilePath has created it).
    const std::wstring folder = ParentFolder(path);
    return !folder.empty() && Launch(owner, folder, std::wstring(), std::wstring());
}

namespace {

/**
 * \brief File name of the program behind a process, e.g. "notepad.exe".
 *
 * PROCESS_QUERY_LIMITED_INFORMATION is granted for elevated processes too;
 * only protected ones (and a pid that has just ended) answer "?".
 *
 * \param pid Process id.
 * \return The EXE's file name, or "?".
 */
std::wstring ProcessName(DWORD pid) {
    if (pid == 0) return L"?";
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return L"?";

    wchar_t path[MAX_PATH] = {};
    DWORD size = MAX_PATH;
    const BOOL ok = ::QueryFullProcessImageNameW(process, 0, path, &size);
    ::CloseHandle(process);
    if (!ok) return L"?";

    const std::wstring full(path, size);
    const size_t slash = full.find_last_of(L"\\/");
    return slash == std::wstring::npos ? full : full.substr(slash + 1);
}

}  // namespace

WindowDescription Describe(HWND window) {
    if (!window || !::IsWindow(window)) return {L"(invalid window)", std::wstring()};

    wchar_t title[128] = {};
    wchar_t cls[64] = {};
    // GetWindowText would block on a hung window - the timeout variant does not.
    DWORD_PTR result = 0;
    ::SendMessageTimeoutW(window, WM_GETTEXT, ARRAYSIZE(title),
                          reinterpret_cast<LPARAM>(title),
                          SMTO_ABORTIFHUNG, kSendTimeoutMs, &result);
    ::GetClassNameW(window, cls, ARRAYSIZE(cls));

    DWORD pid = 0;
    ::GetWindowThreadProcessId(window, &pid);
    // "7744 (notepad)": the same form as MinFlyout's own process column
    std::wstring name = ProcessName(pid);
    if (const size_t dot = name.rfind(L'.'); dot != std::wstring::npos && dot > 0) name.erase(dot);
    return {dformat(L"'{}' [{}]", title, cls), dformat(L"{} ({})", pid, name)};
}

Stopwatch::Stopwatch() {
    LARGE_INTEGER now{};
    ::QueryPerformanceCounter(&now);
    start_ = now.QuadPart;
}

int Stopwatch::ElapsedMs() const {
    LARGE_INTEGER now{}, frequency{};
    ::QueryPerformanceCounter(&now);
    ::QueryPerformanceFrequency(&frequency);
    if (frequency.QuadPart == 0) return 0;

    const double ms = static_cast<double>(now.QuadPart - start_) * 1000.0 /
                      static_cast<double>(frequency.QuadPart);
    return static_cast<int>(ms + 0.5);
}

namespace {

/// Placeholder for a column that has no value in this call.
constexpr const wchar_t* kEmpty = L"-";

/**
 * \brief Assembles one log line.
 *
 * Column order: time, process, thread, level, duration, message, function,
 * file(line), detail. The writer thread appends the call stack as the tenth
 * column.
 * Every column is always filled - a log viewer parsing this as a
 * delimiter separated file would otherwise have to cope with empty fields.
 *
 * \param w          Call site.
 * \param duration   Duration column, already formatted.
 * \param msg        Message.
 * \param detail     Detail column.
 * \param process    Process column; empty for MinFlyout's own process.
 */
std::wstring Compose(const Writer& w, std::wstring_view duration,
                     std::wstring_view msg, std::wstring_view detail,
                     std::wstring_view process = {}) {
    return dformat(L"{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}({})\t{}",
                   Timestamp(), process.empty() ? std::wstring_view(ProcessColumn()) : process,
                   ThreadColumn(), w.level, duration, msg,
                   Widen(w.function), SourcePath(w.file), w.line, detail);
}

}  // namespace

MFLY_NOINLINE void Writer::operator()(std::wstring_view msg) const {
    Submit(Compose(*this, kEmpty, msg, kEmpty), 1);  // skip this operator
}

MFLY_NOINLINE void Writer::operator()(std::wstring_view msg, int durationMs) const {
    Submit(Compose(*this, std::to_wstring(durationMs), msg, kEmpty), 1);
}

MFLY_NOINLINE void Writer::operator()(std::wstring_view msg, std::wstring_view detail) const {
    Submit(Compose(*this, kEmpty, msg, detail.empty() ? kEmpty : detail), 1);
}

MFLY_NOINLINE void Writer::operator()(std::wstring_view msg, std::wstring_view detail,
                        int durationMs) const {
    Submit(Compose(*this, std::to_wstring(durationMs), msg,
                   detail.empty() ? kEmpty : detail), 1);
}

MFLY_NOINLINE void Writer::operator()(std::wstring_view msg, const WindowDescription& window) const {
    Submit(Compose(*this, kEmpty, msg, window.text.empty() ? kEmpty : window.text, window.process), 1);
}

MFLY_NOINLINE void Writer::operator()(std::wstring_view msg, const WindowDescription& window,
                                      int durationMs) const {
    Submit(Compose(*this, std::to_wstring(durationMs), msg,
                   window.text.empty() ? kEmpty : window.text, window.process), 1);
}

}  // namespace mfly::log
