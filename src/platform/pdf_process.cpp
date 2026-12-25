#include "pdf_process.h"

#include <algorithm>

#include "files.h"

const wchar_t kPdfChild[] = L"--pdf-child";

static void close(HANDLE h)
{
    if (h && h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
}

bool PdfProcess::start(std::wstring* error, int seconds)
{
    // The job ends the child when its last handle closes, so also when this program is killed.
    job_ = CreateJobObjectW(nullptr, nullptr);
    port_ = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    limit.BasicLimitInformation.ActiveProcessLimit = 1;
    limit.ProcessMemoryLimit = (SIZE_T)kPdfMostGigabytes << 30;
    if (seconds) {
        limit.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_TIME;
        limit.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart = seconds * 10000000ll;
    }
    JOBOBJECT_ASSOCIATE_COMPLETION_PORT tell{nullptr, port_};
    bool ok = job_ && port_ && event_ && SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limit, sizeof limit) &&
              SetInformationJobObject(job_, JobObjectAssociateCompletionPortInformation, &tell, sizeof tell);

    // Only a pipe with a name can wait and be stopped at the same time. Nobody can connect to
    // it: its only place is taken here.
    static LONG made = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const std::wstring name = L"\\\\.\\pipe\\LightConvert-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(InterlockedIncrement(&made)) + L"-" + std::to_wstring(now.QuadPart);
    if (ok)
        pipe_ = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 16,
                                 1 << 16, 0, nullptr);
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE end = pipe_ == INVALID_HANDLE_VALUE ? pipe_ : CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, &inherit, OPEN_EXISTING, 0, nullptr);
    ok = ok && end != INVALID_HANDLE_VALUE;

    // It is born inside the job, and gets the end of the pipe and no other handle.
    std::wstring exe(32768, 0);
    wchar_t line[64] = L"LightConvert ";
    lstrcatW(line, kPdfChild);
    alignas(16) char list[256];
    SIZE_T room = sizeof list;
    STARTUPINFOEXW s{};
    s.StartupInfo.cb = sizeof s;
    s.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_FORCEOFFFEEDBACK;
    s.StartupInfo.hStdInput = end;
    s.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list);
    const DWORD_PTR in_job = 0x2000D; // PROC_THREAD_ATTRIBUTE_JOB_LIST, that MinGW does not have
    const DWORD n = GetModuleFileNameW(nullptr, &exe[0], (DWORD)exe.size());
    ok = ok && n && n < exe.size();
    if (ok && InitializeProcThreadAttributeList(s.lpAttributeList, 2, 0, &room)) {
        PROCESS_INFORMATION p{};
        ok = UpdateProcThreadAttribute(s.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &end, sizeof end, nullptr, nullptr) &&
             UpdateProcThreadAttribute(s.lpAttributeList, 0, in_job, &job_, sizeof job_, nullptr, nullptr) &&
             CreateProcessW(exe.c_str(), line, nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &s.StartupInfo, &p);
        const DWORD e = GetLastError();
        DeleteProcThreadAttributeList(s.lpAttributeList);
        close(p.hThread);
        process_ = p.hProcess;
        SetLastError(e);
    } else {
        ok = false;
    }
    if (!ok)
        *error = L"Windows did not let LightConvert start the process that draws this file. If LightConvert.exe was moved, open it again. " + last_error_text();
    close(end); // now the pipe breaks when the child ends
    return ok;
}

HANDLE PdfProcess::give(HANDLE h) const
{
    HANDLE there = nullptr;
    return DuplicateHandle(GetCurrentProcess(), h, process_, &there, FILE_MAP_READ | FILE_MAP_WRITE, FALSE, 0) ? there : nullptr;
}

PdfProcess::~PdfProcess()
{
    if (process_) {
        TerminateJobObject(job_, 1);
        WaitForSingleObject(process_, 1500); // its files must be closed to delete them
    }
    if (reading_) {
        DWORD n = 0;
        CancelIoEx(pipe_, &read_);
        GetOverlappedResult(pipe_, &read_, &n, TRUE);
    }
    close(pipe_);
    close(process_);
    close(job_);
    close(port_);
    close(event_);
}

bool PdfProcess::wait(const Job& job, OVERLAPPED& o, DWORD size)
{
    while (WaitForSingleObject(o.hEvent, 50) == WAIT_TIMEOUT)
        if (job.cancelled()) {
            CancelIoEx(pipe_, &o);
            break;
        }
    DWORD n = 0;
    return GetOverlappedResult(pipe_, &o, &n, TRUE) && n == size && !job.cancelled();
}

bool PdfProcess::send(const Job& job, const void* data, size_t size)
{
    OVERLAPPED o{};
    o.hEvent = event_; // nothing is being read: they talk in turns
    return size < 0x7fffffff && (WriteFile(pipe_, data, (DWORD)size, nullptr, &o) || GetLastError() == ERROR_IO_PENDING) && wait(job, o, (DWORD)size);
}

void PdfProcess::expect()
{
    read_ = OVERLAPPED{};
    read_.hEvent = event_;
    reading_ = ReadFile(pipe_, &reply_, sizeof reply_, nullptr, &read_) || GetLastError() == ERROR_IO_PENDING;
    if (!reading_)
        SetEvent(event_);
}

// A message of another size is an error of the pipe, or is not complete.
bool PdfProcess::take(PdfReply* reply)
{
    DWORD n = 0;
    const bool ok = reading_ && GetOverlappedResult(pipe_, &read_, &n, TRUE) && n == sizeof reply_;
    reading_ = false;
    if (!ok)
        return false;
    *reply = reply_;
    reply->text[sizeof reply->text / sizeof(wchar_t) - 1] = 0;
    for (wchar_t* c = reply->text; *c; c++)
        *c = *c < 32 || *c == 127 ? L' ' : *c; // it can end in a console
    return true;
}

bool PdfProcess::receive(const Job& job, PdfReply* reply)
{
    expect();
    if (reading_ && !wait(job, read_, sizeof reply_))
        reading_ = false;
    return take(reply);
}

bool PdfProcess::too_big()
{
    DWORD what = 0;
    ULONG_PTR key = 0;
    OVERLAPPED* who = nullptr;
    while (port_ && GetQueuedCompletionStatus(port_, &what, &key, &who, 0)) {
        too_big_ = too_big_ || what == JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT;
        too_slow_ = too_slow_ || what == JOB_OBJECT_MSG_END_OF_PROCESS_TIME;
    }
    return too_big_;
}

// ---- For the child ----

bool pipe_read(HANDLE pipe, void* to, size_t size)
{
    char* p = static_cast<char*>(to);
    for (DWORD n = 0; size; p += n, size -= n)
        if (!ReadFile(pipe, p, (DWORD)std::min<size_t>(size, 1 << 20), &n, nullptr) || !n)
            return false;
    return true;
}

void pipe_reply(HANDLE pipe, uint32_t kind, uint32_t number, uint32_t dpi, const std::wstring& text)
{
    PdfReply r{};
    DWORD n = 0;
    r.kind = kind;
    r.number = number;
    r.dpi = dpi;
    lstrcpynW(r.text, text.c_str(), sizeof r.text / sizeof(wchar_t));
    WriteFile(pipe, &r, sizeof r, &n, nullptr); // a whole message each time
}
