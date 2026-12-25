/*
 * AMDWoW crash log. The system's own record of a crash names one place in the program, which doesn't say who called it.
 * When the worldserver dies of a bad memory access this writes the whole chain of calls to <LogsDir>/world/crash.txt and to the error output, and
 * then lets it die as before. Each line "0x..." is a place in the binary: addr2line -Cfipe worldserver 0x...
 * After it the processor core, every register, and the 64 bytes it points to, read at once: the system's own dump is made after this file is
 * written, while the other threads go on (so a register can differ from the memory it was just loaded from).
 * Linux with glibc only; elsewhere this file does nothing.
 */
#include "Config.h"
#include "Log.h"
#include "ScriptMgr.h"
#include "WorldScript.h"
#ifdef __GLIBC__
#include <array>
#include <csignal>
#include <ctime>
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <filesystem>
#include <sched.h>
#include <ucontext.h>
#include <unistd.h>

namespace
{
    int file = -1;
    std::array<int, 2> probe = { -1, -1 };   // a pipe: write() refuses a bad address instead of dying on it

    // Only calls that are allowed while the program is broken: no memory is taken, and no lock but dladdr's.
    struct Line
    {
        std::array<char, 128> text;
        size_t used = 0;
        Line& operator<<(char const* s)
        {
            while (*s && used < text.size() - 1)
                text[used++] = *s++;
            return *this;
        }
        Line& Number(uintptr_t n, unsigned base)
        {
            std::array<char, 24> digits;
            size_t i = digits.size();
            digits[--i] = '\0';
            do
                digits[--i] = "0123456789abcdef"[n % base];
            while ((n /= base) && i);
            return *this << (digits.data() + i);
        }
        void Write()
        {
            text[used++] = '\n';
            for (int out : { file, STDERR_FILENO })
                if (out >= 0 && write(out, text.data(), used) < 0)
                    continue;
        }
    };

    void WritePlace(char const* before, void* place)
    {
        Dl_info where;
        Line line;
        line << before;
        if (dladdr(place, &where) && where.dli_fbase)
            line.Number(uintptr_t(place) - uintptr_t(where.dli_fbase) - 1, 16) << " " << (where.dli_fname ? where.dli_fname : "?");
        else
            line.Number(uintptr_t(place), 16);
        line.Write();
    }

#ifdef REG_RSP
    constexpr size_t REGISTERS = 17, WORDS = 8;
    struct Register { char const* name; int index; };
    constexpr std::array<Register, REGISTERS> NAMES = { { { "rip", REG_RIP }, { "rax", REG_RAX }, { "rbx", REG_RBX }, { "rcx", REG_RCX }, { "rdx", REG_RDX }, { "rsi", REG_RSI },
        { "rdi", REG_RDI }, { "rbp", REG_RBP }, { "rsp", REG_RSP }, { "r8", REG_R8 }, { "r9", REG_R9 }, { "r10", REG_R10 }, { "r11", REG_R11 }, { "r12", REG_R12 }, { "r13", REG_R13 },
        { "r14", REG_R14 }, { "r15", REG_R15 } } };
    struct Memory { std::array<uintptr_t, WORDS> words; bool readable; };
    std::array<Memory, REGISTERS> memory;

    void ReadMemory(greg_t const* registers)
    {
        for (size_t i = 0; i < REGISTERS; ++i)
        {
            Memory& m = memory[i];
            size_t const size = sizeof(m.words);
            ssize_t const got = probe[1] >= 0 ? write(probe[1], reinterpret_cast<void const*>(registers[NAMES[i].index]), size) : 0;
            // at the end of the readable memory only a part comes; it is taken out of the pipe all the same
            m.readable = got > 0 && read(probe[0], m.words.data(), size_t(got)) == got && got == ssize_t(size);
        }
    }

    void WriteMemory(greg_t const* registers)
    {
        for (size_t i = 0; i < REGISTERS; ++i)
        {
            Line line;
            line << "  " << NAMES[i].name << " ";
            line.Number(uintptr_t(registers[NAMES[i].index]), 16);
            line << (memory[i].readable ? " ->" : " -> nothing readable");
            line.Write();
            if (!memory[i].readable)
                continue;
            for (size_t half = 0; half < WORDS; half += WORDS / 2)
            {
                Line words;
                words << "     ";
                for (size_t w = half; w < half + WORDS / 2; ++w)
                    (words << " ").Number(memory[i].words[w], 16);
                words.Write();
            }
        }
    }
#endif

    // In a container the worldserver is process 1, and the kernel ignores SIGALRM there unless a handler takes it
    void OnHang(int)
    {
        _exit(128 + SIGSEGV);
    }

    void OnCrash(int signal, siginfo_t* info, void* context)
    {
#ifdef REG_RSP
        greg_t const* const registers = static_cast<ucontext_t*>(context)->uc_mcontext.gregs;
        int const core = sched_getcpu();
        ReadMemory(registers);   // first of all: what it pointed to at that moment
#endif
        alarm(10);   // dladdr takes the loader's lock: should another thread hold it, OnHang ends the program
        Line head;
        head << "CRASH signal ";
        head.Number(uintptr_t(signal), 10) << " at address 0x";
        head.Number(uintptr_t(info->si_addr), 16) << ", unix time ";
        head.Number(uintptr_t(time(nullptr)), 10) << ", worker ";
        head.Number(uintptr_t(gettid()), 10);
        head.Write();
#ifdef REG_RSP
        // a call to a bad address has left its caller on top of the stack; after any other crash this line means nothing
        WritePlace("  top of the stack 0x", *reinterpret_cast<void**>(registers[REG_RSP]));
        Line where;
        where << "  processor core ";
        where.Number(uintptr_t(core), 10);
        where.Write();
        WriteMemory(registers);
#endif
        // last, because a jump to a bad address makes backtrace itself fail
        std::array<void*, 64> calls;
        int const n = backtrace(calls.data(), int(calls.size()));
        for (int i = 0; i < n; ++i)
            WritePlace("  0x", calls[i]);
    }
}

class amdwow_crashlog_world : public WorldScript
{
public:
    amdwow_crashlog_world() : WorldScript("amdwow_crashlog_world", { WORLDHOOK_ON_STARTUP }) { }

    void OnStartup() override
    {
        std::filesystem::path const dir = std::filesystem::path(sConfigMgr->GetOption<std::string>("LogsDir", "")) / "world";
        std::error_code ignored;
        std::filesystem::create_directories(dir, ignored);
        file = open((dir / "crash.txt").c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (pipe2(probe.data(), O_CLOEXEC | O_NONBLOCK))
            probe = { -1, -1 };
        std::array<void*, 1> first;
        backtrace(first.data(), 1);   // the first call loads a library, which must not happen in a crash
        struct sigaction act = {};
        act.sa_sigaction = OnCrash;
        act.sa_flags = SA_SIGINFO | SA_RESETHAND;
        for (int s : { SIGSEGV, SIGBUS, SIGFPE, SIGILL })
            sigaction(s, &act, nullptr);
        signal(SIGALRM, OnHang);
        LOG_INFO("module", "AMDWoW: a crash is written to {}", (dir / "crash.txt").string());
    }
};

void AddAmdwowCrashLogScripts()
{
    new amdwow_crashlog_world();
}
#else
void AddAmdwowCrashLogScripts() { }
#endif
