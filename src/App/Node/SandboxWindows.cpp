#include "App/Node/Sandbox.h"

#if PLATFORM_WINDOWS

#include <array>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <aclapi.h>
#include <windows.h>

#include "RmlKit/Core/Utf8Path.h"

namespace Rendavia::Node {

namespace {

using RmlKit::Core::fail;
using RmlKit::Rpc::Result;

constexpr wchar_t containerName[] = L"Rendavia.Render";
constexpr std::array copiedVariables{L"SystemRoot", L"windir", L"SystemDrive", L"NUMBER_OF_PROCESSORS", L"PROCESSOR_ARCHITECTURE", L"OS", L"PATHEXT"};

class Handle final {
public:
    explicit Handle(HANDLE handle = nullptr) : handle(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
    ~Handle() { reset(); }
    Handle(Handle&& other) noexcept : handle(std::exchange(other.handle, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            reset();
            handle = std::exchange(other.handle, nullptr);
        }
        return *this;
    }

    HANDLE get() const { return handle; }
    void reset() {
        if (handle)
            CloseHandle(handle);
        handle = nullptr;
    }

private:
    HANDLE handle;
};

struct SidFree {
    void operator()(void* sid) const { FreeSid(sid); }
};
using Sid = std::unique_ptr<void, SidFree>;

struct LocalMemoryFree {
    void operator()(void* memory) const { ::LocalFree(memory); }
};

struct AttributeListFree {
    void operator()(LPPROC_THREAD_ATTRIBUTE_LIST list) const { DeleteProcThreadAttributeList(list); }
};

std::wstring wide(const std::string& text) {
    return RmlKit::Core::pathFromUtf8(text.c_str()).wstring();
}

Result<void> windowsFailure(std::string code, std::string_view what) {
    return fail(std::move(code), std::format("{} failed with Windows error {}.", what, GetLastError()));
}

using CreateProfile = HRESULT(WINAPI*)(PCWSTR, PCWSTR, PCWSTR, PSID_AND_ATTRIBUTES, DWORD, PSID*);
using DeriveSid = HRESULT(WINAPI*)(PCWSTR, PSID*);

//! Wine has no DeriveAppContainerSidFromAppContainerName, so the app finds both functions at run time and still starts there.
Result<Sid> containerSid() {
    const HMODULE userenv = LoadLibraryW(L"userenv.dll");
    const auto create = userenv ? reinterpret_cast<CreateProfile>(GetProcAddress(userenv, "CreateAppContainerProfile")) : nullptr;
    const auto derive = userenv ? reinterpret_cast<DeriveSid>(GetProcAddress(userenv, "DeriveAppContainerSidFromAppContainerName")) : nullptr;
    if (!create || !derive)
        return fail("sandbox-container", "This Windows has no AppContainer, so it cannot render in a sandbox.");
    PSID sid = nullptr;
    HRESULT result = create(containerName, L"Rendavia render", L"The Blender renders of Rendavia", nullptr, 0, &sid);
    if (result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))
        result = derive(containerName, &sid);
    if (FAILED(result))
        return fail("sandbox-container", std::format("Windows cannot make the AppContainer of the render: HRESULT {:#x}.", static_cast<unsigned long>(result)));
    return Sid(sid);
}

bool alreadyGranted(PACL acl, PSID sid, const DWORD access) {
    if (!acl)
        return false;
    for (DWORD index = 0; index < acl->AceCount; ++index) {
        void* entry = nullptr;
        if (!GetAce(acl, index, &entry))
            continue;
        const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(entry);
        if (allowed->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && (allowed->Mask & access) == access
            && (allowed->Header.AceFlags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)) == (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)
            && EqualSid(const_cast<DWORD*>(&allowed->SidStart), sid))
            return true;
    }
    return false;
}

//! An AppContainer reads only what it is granted, so the folder and the files below it get an inherited entry for it.
Result<void> grant(const std::filesystem::path& folder, PSID sid, const DWORD access) {
    PACL current = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (const DWORD read = GetNamedSecurityInfoW(folder.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &current, nullptr, &descriptor);
        read != ERROR_SUCCESS)
        return fail("sandbox-access", std::format("The access list of {} cannot be read: Windows error {}.", RmlKit::Core::utf8(folder), read));
    const std::unique_ptr<void, LocalMemoryFree> ownedDescriptor(descriptor);
    if (alreadyGranted(current, sid, access))
        return {};
    EXPLICIT_ACCESS_W entry{};
    entry.grfAccessPermissions = access;
    entry.grfAccessMode = GRANT_ACCESS;
    entry.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    entry.Trustee.ptstrName = static_cast<LPWSTR>(sid);
    PACL updated = nullptr;
    if (const DWORD made = SetEntriesInAclW(1, &entry, current, &updated); made != ERROR_SUCCESS)
        return fail("sandbox-access", std::format("The access list of {} cannot be made: Windows error {}.", RmlKit::Core::utf8(folder), made));
    const std::unique_ptr<void, LocalMemoryFree> ownedAcl(updated);
    std::wstring name = folder.wstring();
    if (const DWORD set = SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, updated, nullptr);
        set != ERROR_SUCCESS)
        return fail("sandbox-access", std::format("The access list of {} cannot be set: Windows error {}.", RmlKit::Core::utf8(folder), set));
    return {};
}

//! Quotes an argument the way the C runtime of the program splits the command line again.
void appendQuoted(std::wstring& line, const std::wstring& argument) {
    if (!line.empty())
        line.push_back(L' ');
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        line.append(argument);
        return;
    }
    line.push_back(L'"');
    for (auto character = argument.begin();; ++character) {
        std::size_t backslashes = 0;
        for (; character != argument.end() && *character == L'\\'; ++character)
            ++backslashes;
        if (character == argument.end()) {
            line.append(backslashes * 2, L'\\');
            break;
        }
        if (*character == L'"') {
            line.append(backslashes * 2 + 1, L'\\');
            line.push_back(L'"');
            continue;
        }
        line.append(backslashes, L'\\');
        line.push_back(*character);
    }
    line.push_back(L'"');
}

std::wstring commandLine(const SandboxCommand& command) {
    std::wstring line;
    appendQuoted(line, command.program.wstring());
    for (const std::string& argument : command.arguments)
        appendQuoted(line, wide(argument));
    return line;
}

void appendVariable(std::wstring& block, const std::wstring& name, const std::wstring& value) {
    block.append(name).push_back(L'=');
    block.append(value).push_back(L'\0');
}

std::wstring environmentBlock(const SandboxCommand& command) {
    std::wstring block;
    std::array<wchar_t, 1024> value{};
    for (const wchar_t* name : copiedVariables) {
        const DWORD length = GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size()));
        if (length > 0 && length < value.size())
            appendVariable(block, name, value.data());
    }
    std::array<wchar_t, MAX_PATH> system{};
    const UINT systemLength = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
    appendVariable(block, L"PATH", command.program.parent_path().wstring() + L";" + std::wstring(system.data(), systemLength));
    for (const auto& [name, text] : command.environment)
        appendVariable(block, wide(name), wide(text));
    block.push_back(L'\0');
    return block;
}

Result<void> limitJob(HANDLE job, const std::uint32_t memoryMegabytes) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    if (memoryMegabytes > 0) {
        limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_JOB_MEMORY;
        limits.JobMemoryLimit = static_cast<SIZE_T>(memoryMegabytes) * 1024 * 1024;
    }
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return windowsFailure("sandbox-job", "SetInformationJobObject");
    JOBOBJECT_BASIC_UI_RESTRICTIONS restrictions{};
    restrictions.UIRestrictionsClass = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS | JOB_OBJECT_UILIMIT_EXITWINDOWS
                                       | JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD
                                       | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
    if (!SetInformationJobObject(job, JobObjectBasicUIRestrictions, &restrictions, sizeof(restrictions)))
        return windowsFailure("sandbox-job", "SetInformationJobObject");
    return {};
}

struct Started {
    Handle process;
    Handle output;
};

Result<Started> startProcess(const SandboxCommand& command, PSID sid, HANDLE job) {
    SECURITY_ATTRIBUTES inherited{.nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE};
    HANDLE readEnd = nullptr;
    HANDLE writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &inherited, 0))
        return std::unexpected(windowsFailure("sandbox-pipe", "CreatePipe").error());
    Handle output(readEnd);
    Handle childOutput(writeEnd);
    SetHandleInformation(output.get(), HANDLE_FLAG_INHERIT, 0);
    const Handle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr));
    if (!input.get())
        return std::unexpected(windowsFailure("sandbox-pipe", "CreateFileW NUL").error());
    SIZE_T listSize = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &listSize);
    std::vector<std::byte> listMemory(listSize);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(listMemory.data());
    if (!InitializeProcThreadAttributeList(list, 2, 0, &listSize))
        return std::unexpected(windowsFailure("sandbox-start", "InitializeProcThreadAttributeList").error());
    const std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, AttributeListFree> ownedList(list);
    SECURITY_CAPABILITIES capabilities{.AppContainerSid = sid, .Capabilities = nullptr, .CapabilityCount = 0, .Reserved = 0};
    std::array<HANDLE, 2> handles{childOutput.get(), input.get()};
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &capabilities, sizeof(capabilities), nullptr, nullptr)
        || !UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(), sizeof(handles), nullptr, nullptr))
        return std::unexpected(windowsFailure("sandbox-start", "UpdateProcThreadAttribute").error());
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.get();
    startup.StartupInfo.hStdOutput = childOutput.get();
    startup.StartupInfo.hStdError = childOutput.get();
    startup.lpAttributeList = list;
    std::wstring line = commandLine(command);
    std::wstring environment = environmentBlock(command);
    const std::wstring folder = command.writable.wstring();
    PROCESS_INFORMATION started{};
    if (!CreateProcessW(command.program.c_str(), line.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(), folder.c_str(),
                        &startup.StartupInfo, &started))
        return std::unexpected(windowsFailure("sandbox-start", "CreateProcessW in the AppContainer").error());
    Handle process(started.hProcess);
    const Handle thread(started.hThread);
    if (!AssignProcessToJobObject(job, process.get())) {
        TerminateProcess(process.get(), 1);
        return std::unexpected(windowsFailure("sandbox-job", "AssignProcessToJobObject").error());
    }
    ResumeThread(thread.get());
    Started result;
    result.process = std::move(process);
    result.output = std::move(output);
    return result;
}

}

Result<int> Sandbox::run(const SandboxCommand& command, const LineHandler& lines) {
    {
        const std::scoped_lock lock(mutex);
        if (cancelRequested)
            return RmlKit::Core::cancelled();
    }
    auto sid = containerSid();
    if (!sid)
        return std::unexpected(sid.error());
    if (auto granted = grant(command.readable, sid->get(), GENERIC_READ | GENERIC_EXECUTE); !granted)
        return std::unexpected(granted.error());
    if (auto granted = grant(command.writable, sid->get(), GENERIC_ALL); !granted)
        return std::unexpected(granted.error());
    Handle ownedJob(CreateJobObjectW(nullptr, nullptr));
    if (!ownedJob.get())
        return std::unexpected(windowsFailure("sandbox-job", "CreateJobObjectW").error());
    if (auto limited = limitJob(ownedJob.get(), command.memoryMegabytes); !limited)
        return std::unexpected(limited.error());
    Result<Started> started;
    {
        const std::scoped_lock lock(mutex);
        if (cancelRequested)
            return RmlKit::Core::cancelled();
        started = startProcess(command, sid->get(), ownedJob.get());
        if (!started)
            return std::unexpected(started.error());
        job = ownedJob.get();
    }
    LineSplitter output(lines);
    std::array<char, 16 * 1024> buffer{};
    DWORD read = 0;
    while (ReadFile(started->output.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) && read > 0)
        output.add(std::string_view(buffer.data(), read));
    output.flush();
    WaitForSingleObject(started->process.get(), INFINITE);
    DWORD status = 0;
    const bool exited = GetExitCodeProcess(started->process.get(), &status);
    const std::scoped_lock lock(mutex);
    job = nullptr;
    if (cancelRequested)
        return RmlKit::Core::cancelled();
    if (!exited)
        return std::unexpected(windowsFailure("sandbox-wait", "GetExitCodeProcess").error());
    return static_cast<int>(status);
}

void Sandbox::cancel() {
    const std::scoped_lock lock(mutex);
    cancelRequested = true;
    if (job)
        TerminateJobObject(job, 1);
}

}

#endif
