#include "VmSupervisor.h"
#include "../core/TextUtil.h"

#include <objbase.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace
{
std::wstring QuoteArg(const std::wstring& arg)
{
    if (arg.find_first_of(L" \t\"") == std::wstring::npos)
    {
        return arg;
    }
    std::wstring out = L"\"";
    for (wchar_t ch : arg)
    {
        if (ch == L'"')
        {
            out += L"\\\"";
        }
        else
        {
            out.push_back(ch);
        }
    }
    out.push_back(L'"');
    return out;
}

HANDLE SendConsoleShutdown(const std::wstring& consolePipe)
{
    if (consolePipe.empty())
    {
        return INVALID_HANDLE_VALUE;
    }
    HANDLE h = ::CreateFileW(
        consolePipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        return INVALID_HANDLE_VALUE;
    }
    const char cmd[] = "\nsu 0 sync; su 0 setprop sys.powerctl shutdown\n";
    DWORD written = 0;
    const BOOL ok = ::WriteFile(h, cmd, static_cast<DWORD>(sizeof(cmd) - 1), &written, nullptr);
    if (!ok || written == 0)
    {
        ::CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    // Keep handle open until crosvm exits so v_console_input does not see BrokenPipe!
    return h;
}
}  // namespace

std::string VmSupervisor::GenerateGuidString()
{
    GUID guid{};
    if (FAILED(::CoCreateGuid(&guid)))
    {
        throw std::runtime_error("CoCreateGuid failed");
    }
    wchar_t buf[64]{};
    const int n = ::StringFromGUID2(guid, buf, static_cast<int>(std::size(buf)));
    if (n <= 2)
    {
        throw std::runtime_error("StringFromGUID2 failed");
    }
    std::wstring s(buf + 1, static_cast<size_t>(n - 3));  // strip { }
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return Narrow(s);
}

std::vector<std::wstring> VmSupervisor::ReadKernelCmdlineTokens(const std::filesystem::path& path)
{
    std::ifstream in(path);
    if (!in)
    {
        throw std::runtime_error("cannot read kernel-cmdline.txt: " + path.string());
    }
    std::vector<std::wstring> tokens;
    std::string tok;
    while (in >> tok)
    {
        tokens.push_back(Widen(tok));
    }
    return tokens;
}

VmSupervisor::VmSupervisor(VmConfig config) : m_config(std::move(config))
{
    if (m_config.diskDir.empty())
    {
        m_config.diskDir = m_config.imageDir;
    }
    m_hostGuid = GenerateGuidString();
    if (m_config.enableConsolePipe)
    {
        m_consolePipe = L"\\\\.\\pipe\\WsaDaemonConsole_" + Widen(m_hostGuid.substr(0, 8));
    }
}

VmSupervisor::~VmSupervisor()
{
    try
    {
        Stop(std::chrono::seconds(15));
    }
    catch (...)
    {
    }
}

std::wstring VmSupervisor::VmControlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\vm-control";
}

std::wstring VmSupervisor::ControlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\vsock-guest-22355";
}

std::wstring VmSupervisor::DisplayCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-display-ctrl";
}

std::wstring VmSupervisor::ZeroCopyPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-zerocopy";
}

std::wstring VmSupervisor::NetCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-net-ctrl";
}

std::wstring VmSupervisor::SlirpCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-slirp-ctrl";
}

std::wstring VmSupervisor::SndCtrlPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\wsa-snd-ctrl";
}

std::wstring VmSupervisor::ProxyVsockPipe() const
{
    return L"\\\\.\\pipe\\" + Widen(m_hostGuid) + L"\\vsock-22357";
}

bool VmSupervisor::IsRunning() const noexcept
{
    std::lock_guard lk(m_mutex);
    if (!m_proc)
    {
        return false;
    }
    DWORD code = 0;
    return ::GetExitCodeProcess(m_proc, &code) && code == STILL_ACTIVE;
}

void VmSupervisor::Start()
{
    std::lock_guard lk(m_mutex);
    if (m_proc)
    {
        DWORD code = 0;
        if (::GetExitCodeProcess(m_proc, &code) && code == STILL_ACTIVE)
        {
            return;
        }
        ::CloseHandle(m_proc);
        m_proc = nullptr;
    }

    std::filesystem::create_directories(m_config.logDir);
    const auto crosvmExe = m_config.runtimeDir / L"crosvm.exe";
    const auto kernelPath = m_config.imageDir / L"kernel";
    const auto initrdPath = m_config.imageDir / L"initrd.img";
    const auto osImg = m_config.diskDir / L"os.img";
    const auto dataImg = m_config.diskDir / L"userdata.img";
    const auto cmdlinePath = m_config.imageDir / L"kernel-cmdline.txt";

    for (const auto& req : {crosvmExe, kernelPath, initrdPath, osImg, dataImg, cmdlinePath})
    {
        if (!std::filesystem::is_regular_file(req))
        {
            throw std::runtime_error("missing required WHP file: " + req.string());
        }
    }

    if (!m_job)
    {
        m_job = ::CreateJobObjectW(nullptr, nullptr);
        if (m_job)
        {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            ::SetInformationJobObject(
                m_job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }
    }

    std::wostringstream cmd;
    cmd << QuoteArg(crosvmExe.wstring())
        << L" run-mp --hypervisor whpx"
        << L" --cpus " << m_config.cpus
        << L" --mem " << m_config.memMb
        << L" --socket " << QuoteArg(VmControlPipe())
        << L" --initrd " << QuoteArg(initrdPath.wstring());
    for (const auto& tok : ReadKernelCmdlineTokens(cmdlinePath))
    {
        cmd << L" --params " << QuoteArg(tok);
    }
    cmd << L" --block " << QuoteArg(L"path=" + osImg.wstring() + L",pci-address=00:01.0")
        << L" --block " << QuoteArg(L"path=" + dataImg.wstring() + L",pci-address=00:02.0")
        << L" --host-guid " << Widen(m_hostGuid)
        << L" --vsock cid=3";
    if (m_config.enableAudio)
    {
        if (m_config.enableAudioCapture)
        {
            cmd << L" --virtio-snd "
                << QuoteArg(
                       L"backend=winaudio,capture=true,num_output_devices=1,num_input_devices=1,"
                       L"num_output_streams=2,num_input_streams=1");
        }
        else
        {
            cmd << L" --virtio-snd "
                << QuoteArg(
                       L"backend=winaudio,capture=false,num_output_devices=1,num_input_devices=0,"
                       L"num_output_streams=2,num_input_streams=0");
        }
    }
    else
    {
        cmd << L" --virtio-snd "
            << QuoteArg(
                   L"backend=null,capture=false,num_output_devices=1,num_input_devices=0,"
                   L"num_output_streams=1,num_input_streams=0");
    }
    cmd << L" --gpu "
        << QuoteArg(
               L"backend=gfxstream,context-types=gfxstream-vulkan:gfxstream-composer,"
               L"egl=false,gles=false,glx=false,surfaceless=false,vulkan=true,wsi=vk,"
               L"displays=[[mode=windowed[256,256],hidden=true,dpi=[160,160],refresh-rate=60]]")
        << L" --serial "
        << QuoteArg(
               L"hardware=serial,num=1,type=file,path="
               + (m_config.logDir / L"earlycon.log").wstring() + L",earlycon=true")
        << L" --serial "
        << QuoteArg(
               L"hardware=virtio-console,num=1,type=file,path="
               + (m_config.logDir / L"kernel_hvc0.log").wstring() + L",console=true");
    if (m_config.enableConsolePipe && !m_consolePipe.empty())
    {
        cmd << L" --serial "
            << QuoteArg(L"hardware=virtio-console,num=2,type=namedpipe,path=" + m_consolePipe);
    }
    cmd << L" --logs-directory " << QuoteArg(m_config.logDir.wstring())
        << L" " << QuoteArg(kernelPath.wstring());

    // Set required WHP environment variables for child crosvm process
    ::SetEnvironmentVariableW(L"WSA_VSOCK_HOST_PORTS", L"22355");
    ::SetEnvironmentVariableW(L"WSA_DISPLAY_CTRL_PIPE", DisplayCtrlPipe().c_str());
    ::SetEnvironmentVariableW(L"WSA_ZEROCOPY_PIPE", ZeroCopyPipe().c_str());
    ::SetEnvironmentVariableW(L"WSA_NET_CTRL_PIPE", NetCtrlPipe().c_str());
    ::SetEnvironmentVariableW(L"WSA_SLIRP_CTRL_PIPE", SlirpCtrlPipe().c_str());
    ::SetEnvironmentVariableW(L"WSA_SND_CTRL_PIPE", SndCtrlPipe().c_str());

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hOut = ::CreateFileW(
        (m_config.logDir / L"crosvm.stdout.log").c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    HANDLE hErr = ::CreateFileW(
        (m_config.logDir / L"crosvm.stderr.log").c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = INVALID_HANDLE_VALUE;
    si.hStdOutput = hOut;
    si.hStdError = hErr;

    std::wstring cmdLine = cmd.str();
    PROCESS_INFORMATION pi{};
    const BOOL created = ::CreateProcessW(
        crosvmExe.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED,
        nullptr,
        m_config.runtimeDir.c_str(),
        &si,
        &pi);
    if (hOut != INVALID_HANDLE_VALUE) ::CloseHandle(hOut);
    if (hErr != INVALID_HANDLE_VALUE) ::CloseHandle(hErr);
    if (!created)
    {
        throw std::runtime_error(
            "CreateProcessW(crosvm.exe) failed err=" + std::to_string(::GetLastError()));
    }
    if (m_job)
    {
        ::AssignProcessToJobObject(m_job, pi.hProcess);
    }
    ::ResumeThread(pi.hThread);
    ::CloseHandle(pi.hThread);

    m_proc = pi.hProcess;
    m_crosvmPid.store(pi.dwProcessId, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    std::cout << "daemon_vm_started crosvm_pid=" << pi.dwProcessId
              << " host_guid=" << m_hostGuid
              << " vm_control_pipe=" << Narrow(VmControlPipe()) << '\n';
}

int VmSupervisor::Stop(std::chrono::seconds timeout)
{
    HANDLE procToWait = nullptr;
    HANDLE jobToClose = nullptr;
    DWORD pid = 0;
    {
        std::lock_guard lk(m_mutex);
        procToWait = m_proc;
        m_proc = nullptr;
        jobToClose = m_job;
        m_job = nullptr;
        pid = m_crosvmPid.exchange(0, std::memory_order_acq_rel);
        m_running.store(false, std::memory_order_release);
    }
    if (!procToWait)
    {
        if (jobToClose) ::CloseHandle(jobToClose);
        return 0;
    }

    DWORD exitCode = 0;
    const bool stillAlive =
        ::GetExitCodeProcess(procToWait, &exitCode) && exitCode == STILL_ACTIVE;
    if (stillAlive)
    {
        // Prefer graceful guest S5 shutdown via hvc1 console (keeping pipe open until VM exits so
        // crosvm's v_console_input never hits BrokenPipe), falling back to `crosvm stop` and Job termination.
        HANDLE consoleHandle = INVALID_HANDLE_VALUE;
        bool signaled = false;
        if (m_config.enableConsolePipe)
        {
            consoleHandle = SendConsoleShutdown(m_consolePipe);
            signaled = (consoleHandle != INVALID_HANDLE_VALUE);
        }
        if (!signaled)
        {
            std::string out;
            if (RunCrosvmSubcommand(L"stop " + QuoteArg(VmControlPipe()), out, std::chrono::seconds(10)) == 0)
            {
                signaled = true;
            }
        }
        const DWORD waitMs = static_cast<DWORD>(
            std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count());
        if (::WaitForSingleObject(procToWait, waitMs) != WAIT_OBJECT_0)
        {
            std::cerr << "daemon_vm_stop timed out waiting for crosvm pid=" << pid
                      << ", terminating job\n";
            if (jobToClose)
            {
                ::TerminateJobObject(jobToClose, 0);
            }
            else
            {
                ::TerminateProcess(procToWait, 0);
            }
            ::WaitForSingleObject(procToWait, 5000);
        }
        ::GetExitCodeProcess(procToWait, &exitCode);
        if (consoleHandle != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(consoleHandle);
        }
    }
    ::CloseHandle(procToWait);
    if (jobToClose)
    {
        ::TerminateJobObject(jobToClose, 0);
        ::CloseHandle(jobToClose);
    }
    // Brief settle so Windows releases sparse disk file locks cleanly
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::cout << "daemon_vm_stopped pid=" << pid << " exit_code=" << exitCode << '\n';
    return static_cast<int>(exitCode);
}

std::vector<DWORD> VmSupervisor::ListCrosvmTreePids() const
{
    const DWORD rootPid = m_crosvmPid.load(std::memory_order_acquire);
    if (rootPid == 0)
    {
        return {};
    }
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
    {
        return {rootPid};
    }
    std::vector<std::pair<DWORD, DWORD>> edges;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (::Process32FirstW(snap, &pe))
    {
        do
        {
            edges.emplace_back(pe.th32ProcessID, pe.th32ParentProcessID);
        } while (::Process32NextW(snap, &pe));
    }
    ::CloseHandle(snap);

    std::unordered_set<DWORD> tree{rootPid};
    bool added = true;
    while (added)
    {
        added = false;
        for (const auto& [pid, ppid] : edges)
        {
            if (tree.count(ppid) && !tree.count(pid))
            {
                tree.insert(pid);
                added = true;
            }
        }
    }
    return std::vector<DWORD>(tree.begin(), tree.end());
}

RamSnapshot VmSupervisor::QueryCrosvmRam() const
{
    RamSnapshot snap{};
    const auto pids = ListCrosvmTreePids();
    for (DWORD pid : pids)
    {
        HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
        if (!h)
        {
            h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        }
        if (!h)
        {
            continue;
        }
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        if (::GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        {
            snap.processCount++;
            snap.workingSetMb += static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
            snap.privateCommitMb += static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
        }
        ::CloseHandle(h);
    }
    return snap;
}

uint32_t VmSupervisor::TrimCrosvmWorkingSets() const
{
    uint32_t trimmed = 0;
    for (DWORD pid : ListCrosvmTreePids())
    {
        HANDLE h = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_SET_QUOTA, FALSE, pid);
        if (h)
        {
            if (::EmptyWorkingSet(h))
            {
                ++trimmed;
            }
            ::CloseHandle(h);
        }
    }
    return trimmed;
}

int VmSupervisor::RunCrosvmSubcommand(
    const std::wstring& args, std::string& stdoutOut, std::chrono::seconds timeout) const
{
    stdoutOut.clear();
    const auto crosvmExe = m_config.runtimeDir / L"crosvm.exe";
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hRead = nullptr;
    HANDLE hWrite = nullptr;
    if (!::CreatePipe(&hRead, &hWrite, &sa, 0))
    {
        return -1;
    }
    ::SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = INVALID_HANDLE_VALUE;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    std::wstring cmdLine = QuoteArg(crosvmExe.wstring()) + L" " + args;
    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(
        crosvmExe.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        m_config.runtimeDir.c_str(),
        &si,
        &pi);
    ::CloseHandle(hWrite);
    if (!ok)
    {
        ::CloseHandle(hRead);
        return -1;
    }

    std::thread reader([hRead, &stdoutOut] {
        char buf[4096];
        DWORD got = 0;
        while (::ReadFile(hRead, buf, sizeof(buf), &got, nullptr) && got > 0)
        {
            stdoutOut.append(buf, got);
        }
    });

    const DWORD waitMs = static_cast<DWORD>(
        std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count());
    if (::WaitForSingleObject(pi.hProcess, waitMs) != WAIT_OBJECT_0)
    {
        ::TerminateProcess(pi.hProcess, 1);
    }
    DWORD exitCode = 1;
    ::GetExitCodeProcess(pi.hProcess, &exitCode);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);
    if (reader.joinable())
    {
        reader.join();
    }
    ::CloseHandle(hRead);
    return static_cast<int>(exitCode);
}
