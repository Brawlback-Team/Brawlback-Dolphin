// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/CrashHandler.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <typeinfo>

#include "Common/Logging/HideIpAddresses.h"

#if defined(_WIN32)
#include <windows.h>
// windows.h has to come first.
#include <DbgHelp.h>
#include <csignal>
#include <cwchar>
#include <intrin.h>
#include <iterator>

#include "Common/StringUtil.h"
#elif !defined(ANDROID)
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#if __has_include(<execinfo.h>)
#include <execinfo.h>
#define DOLPHIN_HAS_BACKTRACE
#endif
#endif

#if defined(_MSC_VER)
#include <ehdata.h>

// The C++ runtime exports this, but none of its public headers declare it.
extern "C" void** __cdecl __current_exception();
#else
#include <cxxabi.h>
#endif

namespace Common::CrashHandler
{
#if defined(ANDROID)
void Install()
{
}

void SetLogPaths(const std::string&, const std::string&)
{
}
#else
namespace
{
// Only the first crash is written down. A crash inside the handler, or a second thread crashing at
// the same time, goes straight to the system.
std::atomic<bool> s_crashing{false};
// Set once the terminate handler has described the exception, so abort() doesn't describe it again.
std::atomic<bool> s_terminating{false};

// Signal handlers can't allocate, so the paths and the line being written live in fixed buffers.
char s_log_file[4096];
#ifdef _WIN32
wchar_t s_log_file_wide[4096];
wchar_t s_dump_directory[4096];
#endif

class Line
{
public:
  Line& Add(const char* text)
  {
    while (*text && m_length < sizeof(m_text) - 1)
      m_text[m_length++] = *text++;
    m_text[m_length] = '\0';
    return *this;
  }

  Line& AddHex(std::uintptr_t value)
  {
    char digits[2 + 2 * sizeof(value) + 1];
    std::size_t start = sizeof(digits) - 1;
    digits[start] = '\0';
    do
    {
      digits[--start] = "0123456789abcdef"[value & 0xf];
      value >>= 4;
    } while (value != 0);
    digits[--start] = 'x';
    digits[--start] = '0';
    return Add(digits + start);
  }

  Line& AddNumber(unsigned long long value)
  {
    char digits[24];
    std::size_t start = sizeof(digits) - 1;
    digits[start] = '\0';
    do
    {
      digits[--start] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value != 0);
    return Add(digits + start);
  }

  void HideIpAddresses()
  {
    m_length = Common::Log::HideIpAddresses(m_text, m_length);
    m_text[m_length] = '\0';
  }

  const char* Text() const { return m_text; }
  std::size_t Length() const { return m_length; }

private:
  char m_text[2048]{};
  std::size_t m_length = 0;
};

// One static line, since a stack overflow leaves little stack to put it on.
Line s_line;

#ifdef _WIN32
void WriteTo(HANDLE file, const char* text, std::size_t length)
{
  DWORD written;
  if (file != nullptr && file != INVALID_HANDLE_VALUE)
    WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
}

// Appends to dolphin.log next to Dolphin's own handle on it, which allows that, and to stderr.
void Write(const char* text, std::size_t length)
{
  WriteTo(GetStdHandle(STD_ERROR_HANDLE), text, length);
  if (!s_log_file_wide[0])
    return;
  const HANDLE file = CreateFileW(s_log_file_wide, FILE_APPEND_DATA,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  WriteTo(file, text, length);
  if (file != INVALID_HANDLE_VALUE)
    CloseHandle(file);
}
#else
void WriteTo(int fd, const char* text, std::size_t length)
{
  while (fd >= 0 && length > 0)
  {
    const ssize_t written = write(fd, text, length);
    if (written <= 0)
      return;
    text += written;
    length -= static_cast<std::size_t>(written);
  }
}

int OpenLog()
{
  return s_log_file[0] ? open(s_log_file, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644) : -1;
}

void Write(const char* text, std::size_t length)
{
  WriteTo(STDERR_FILENO, text, length);
  const int fd = OpenLog();
  WriteTo(fd, text, length);
  if (fd >= 0)
    close(fd);
}
#endif

void WriteLine(Line& line)
{
  // This doesn't go through the log manager, and an exception's message can say anything.
  line.HideIpAddresses();
  line.Add("\n");
  Write(line.Text(), line.Length());
}

std::string TypeName(const std::type_info& type)
{
#ifdef _MSC_VER
  return type.name();
#else
  int status = 0;
  char* demangled = abi::__cxa_demangle(type.name(), nullptr, nullptr, &status);
  std::string name = status == 0 && demangled ? demangled : type.name();
  std::free(demangled);
  return name;
#endif
}

#ifdef _MSC_VER
// We can't use typeid here, because our Windows builds turn RTTI off with /GR-. Turning it back on
// for just this file isn't enough, since an exception thrown from any other file still wouldn't
// have the type info typeid looks for. The compiler does always record the type next to the throw
// itself so catch can match it, so we read it from there. Only call this from inside a catch.
const std::type_info* CurrentExceptionType()
{
  const auto* record = static_cast<const EHExceptionRecord*>(*__current_exception());
  if (!record || !PER_IS_MSVC_EH(record) || !PER_PTHROW(record))
    return nullptr;
  const auto image_base = reinterpret_cast<std::uintptr_t>(PER_PTHROWIB(record));
  // The first type in the list is the one that was thrown. Its base classes come after it.
  const auto* types = THROW_CTARRAY_IB(PER_THROW(record), image_base);
  const auto* thrown =
      reinterpret_cast<const CatchableType*>(image_base + types->arrayOfCatchableTypes[0]);
  return reinterpret_cast<const std::type_info*>(CT_PTD_IB(*thrown, image_base));
}
#endif

// What std::terminate is about to end Dolphin for, if anything: the type and message of the
// exception nothing caught.
void DescribeCurrentException(Line& line)
{
  const std::exception_ptr exception = std::current_exception();
  if (!exception)
    return;
  try
  {
    std::rethrow_exception(exception);
  }
  catch (const std::exception& error)
  {
#ifdef _MSC_VER
    const std::type_info* type = CurrentExceptionType();
    line.Add(": ").Add(type ? TypeName(*type).c_str() : "std::exception");
    line.Add(": ").Add(error.what());
#else
    line.Add(": ").Add(TypeName(typeid(error)).c_str()).Add(": ").Add(error.what());
#endif
  }
  catch (...)
  {
#ifdef _MSC_VER
    line.Add(": an exception that isn't a std::exception");
#else
    const std::type_info* type = abi::__cxa_current_exception_type();
    line.Add(": ").Add(type ? TypeName(*type).c_str() : "an unknown exception");
#endif
  }
}

std::terminate_handler s_previous_terminate = nullptr;

[[noreturn]] void OnTerminate()
{
  Line line;
  line.Add("Dolphin is stopping: std::terminate was called");
  DescribeCurrentException(line);
  WriteLine(line);
  s_terminating = true;
  // Then whatever would have happened anyway, which ends in abort().
  if (s_previous_terminate)
    s_previous_terminate();
  std::abort();
}

#ifdef _WIN32
// The dump goes next to the log. Only its name is logged, so the log doesn't get the user's name.
void WriteDump(EXCEPTION_POINTERS* exception)
{
  if (!s_dump_directory[0])
    return;
  static wchar_t path[4096 + 64];
  const DWORD pid = GetCurrentProcessId();
  swprintf_s(path, L"%sdolphin-crash-%lu.dmp", s_dump_directory, pid);
  const HANDLE file =
      CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return;
  MINIDUMP_EXCEPTION_INFORMATION information{GetCurrentThreadId(), exception, FALSE};
  // The stacks hold the other players' IP addresses while we're sending to them, and players send
  // us these files. MiniDumpFilterTriage takes out what the crashed thread's stack trace doesn't
  // need. MiniDumpFilterMemory sounds like the one to use, but it left the addresses in when we
  // tried it.
  const BOOL written = MiniDumpWriteDump(GetCurrentProcess(), pid, file,
                                         static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo |
                                                                    MiniDumpFilterTriage),
                                         exception ? &information : nullptr, nullptr, nullptr);
  CloseHandle(file);
  s_line = {};
  if (written)
  {
    s_line.Add("Crash dump written to dolphin-crash-").AddNumber(pid).Add(".dmp");
  }
  else
  {
    DeleteFileW(path);
    s_line.Add("Could not write a crash dump: error ").AddNumber(GetLastError());
  }
  WriteLine(s_line);
}

const char* ExceptionName(DWORD code)
{
  switch (code)
  {
  case EXCEPTION_ACCESS_VIOLATION:
    return "access violation";
  case EXCEPTION_STACK_OVERFLOW:
    return "stack overflow";
  case EXCEPTION_ILLEGAL_INSTRUCTION:
    return "illegal instruction";
  case EXCEPTION_INT_DIVIDE_BY_ZERO:
    return "integer divide by zero";
  case EXCEPTION_IN_PAGE_ERROR:
    return "page error";
  case EXCEPTION_PRIV_INSTRUCTION:
    return "privileged instruction";
  case EXCEPTION_BREAKPOINT:
    return "breakpoint";
  case 0xC0000374:
    return "heap corruption";
  case 0xE06D7363:
    return "uncaught C++ exception";
  default:
    return "exception";
  }
}

LPTOP_LEVEL_EXCEPTION_FILTER s_previous_filter = nullptr;

LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* exception)
{
  if (!s_crashing.exchange(true))
  {
    const DWORD code = exception->ExceptionRecord->ExceptionCode;
    const auto address =
        reinterpret_cast<std::uintptr_t>(exception->ExceptionRecord->ExceptionAddress);
    s_line = {};
    s_line.Add("Dolphin crashed: ").Add(ExceptionName(code)).Add(" (code ").AddHex(code).Add(")");
    // The module it happened in, and where in it, which is what Event Viewer would show.
    HMODULE module = nullptr;
    static char module_path[MAX_PATH];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &module) &&
        GetModuleFileNameA(module, module_path, MAX_PATH) != 0)
    {
      const char* name = std::strrchr(module_path, '\\');
      s_line.Add(" in ")
          .Add(name ? name + 1 : module_path)
          .Add(" at offset ")
          .AddHex(address - reinterpret_cast<std::uintptr_t>(module));
    }
    else
    {
      s_line.Add(" at ").AddHex(address);
    }
    WriteLine(s_line);
    WriteDump(exception);
  }
  // Windows ends the process with the exception's code, as if nothing had been installed.
  return s_previous_filter ? s_previous_filter(exception) : EXCEPTION_CONTINUE_SEARCH;
}

void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t)
{
  if (!s_crashing.exchange(true))
  {
    s_line = {};
    s_line.Add("Dolphin is stopping: a C runtime function was given an invalid parameter");
    WriteLine(s_line);
    WriteDump(nullptr);
  }
  // What the default handler does, so the exit code is still 0xC0000409.
  __fastfail(FAST_FAIL_INVALID_ARG);
}

// Windows runs this for abort() on any thread. std::terminate keeps a handler per thread there, so
// this is also where an uncaught exception on another thread gets described.
void OnAbort(int)
{
  if (!s_crashing.exchange(true))
  {
    if (!s_terminating)
    {
      s_line = {};
      s_line.Add("Dolphin aborted");
      DescribeCurrentException(s_line);
      WriteLine(s_line);
    }
    WriteDump(nullptr);
  }
  // Returning lets abort() finish the way it would have.
}
#else
const char* SignalName(int signal)
{
  switch (signal)
  {
  case SIGSEGV:
    return "SIGSEGV";
  case SIGBUS:
    return "SIGBUS";
  case SIGILL:
    return "SIGILL";
  case SIGFPE:
    return "SIGFPE";
  case SIGABRT:
    return "SIGABRT";
  default:
    return "a signal";
  }
}

void WriteBacktrace()
{
#ifdef DOLPHIN_HAS_BACKTRACE
  static void* frames[64];
  const int count = backtrace(frames, 64);
  const char heading[] = "Backtrace:\n";
  Write(heading, sizeof(heading) - 1);
  backtrace_symbols_fd(frames, count, STDERR_FILENO);
  const int fd = OpenLog();
  if (fd >= 0)
  {
    backtrace_symbols_fd(frames, count, fd);
    close(fd);
  }
#endif
}

void OnSignal(int signal, siginfo_t* info, void*)
{
  if (!s_crashing.exchange(true))
  {
    s_line = {};
    s_line.Add(signal == SIGABRT ? "Dolphin aborted (" : "Dolphin crashed (")
        .Add(SignalName(signal))
        .Add(")");
    // A signal the kernel raised for a fault has a positive si_code. One that was raised in code,
    // like MemTools passing on a fault it couldn't handle, has the sender's pid there instead.
    if (signal != SIGABRT && info && info->si_code > 0)
      s_line.Add(" at address ").AddHex(reinterpret_cast<std::uintptr_t>(info->si_addr));
    WriteLine(s_line);
    WriteBacktrace();
  }
  // End the process the way the system would have, so the exit still says which signal it was. The
  // signal is blocked while this runs, so it arrives as soon as this returns.
  struct sigaction default_action{};
  default_action.sa_handler = SIG_DFL;
  sigemptyset(&default_action.sa_mask);
  sigaction(signal, &default_action, nullptr);
  raise(signal);
}
#endif
}  // namespace

void Install()
{
  s_previous_terminate = std::set_terminate(OnTerminate);
#ifdef _WIN32
  s_previous_filter = SetUnhandledExceptionFilter(OnUnhandledException);
  _set_invalid_parameter_handler(OnInvalidParameter);
  std::signal(SIGABRT, OnAbort);
#else
#ifdef DOLPHIN_HAS_BACKTRACE
  // The first backtrace() can load libgcc, which allocates. Better here than in a crash.
  void* frame;
  backtrace(&frame, 1);
#endif
  // A stack overflow can only be reported from a separate stack. This covers the main thread; the
  // CPU thread gets its own from MemTools.
  constexpr std::size_t stack_size = 64 * 1024;
  stack_t stack{};
  stack.ss_sp = std::malloc(stack_size);
  stack.ss_size = stack_size;
  if (stack.ss_sp && sigaltstack(&stack, nullptr) != 0)
    std::free(stack.ss_sp);

  // MemTools installs the JIT's fastmem handler for SIGSEGV (and SIGBUS on macOS) later, and passes
  // anything it can't handle back to this one.
  struct sigaction action{};
  action.sa_sigaction = OnSignal;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&action.sa_mask);
  for (const int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
    sigaction(signal, &action, nullptr);
#endif
}

void SetLogPaths(const std::string& log_file, const std::string& dump_directory)
{
  if (log_file.size() < sizeof(s_log_file))
    std::memcpy(s_log_file, log_file.c_str(), log_file.size() + 1);
#ifdef _WIN32
  const std::wstring wide_log = UTF8ToWString(log_file);
  if (wide_log.size() < std::size(s_log_file_wide))
    std::wmemcpy(s_log_file_wide, wide_log.c_str(), wide_log.size() + 1);
  const std::wstring wide_dumps = UTF8ToWString(dump_directory);
  if (wide_dumps.size() < std::size(s_dump_directory))
    std::wmemcpy(s_dump_directory, wide_dumps.c_str(), wide_dumps.size() + 1);
#else
  (void)dump_directory;
#endif
}
#endif
}  // namespace Common::CrashHandler
