#include "App/Node/Sandbox.h"

#if !PLATFORM_WINDOWS

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <reproc++/drain.hpp>
#include <reproc++/reproc.hpp>
#include <sched.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "RmlKit/Core/Utf8Path.h"

#if !defined(__x86_64__)
#error "The seccomp filter of the sandbox knows only the system calls of x86-64."
#endif

namespace Rendavia::Node {

namespace {

using RmlKit::Core::fail;
using RmlKit::Rpc::Result;

//! The build image has kernel headers without Landlock ABI 6; the kernel ABI is stable, so these are its numbers.
namespace Landlock {
constexpr long createRuleset = 444;
constexpr long addRule = 445;
constexpr long restrictSelf = 446;
constexpr unsigned createVersion = 1;
constexpr int rulePathBeneath = 1;
constexpr std::uint64_t execute = 1 << 0;
constexpr std::uint64_t writeFile = 1 << 1;
constexpr std::uint64_t readFile = 1 << 2;
constexpr std::uint64_t readDir = 1 << 3;
constexpr std::uint64_t truncate = 1 << 14;
constexpr std::uint64_t ioctlDevice = 1 << 15;
constexpr std::uint64_t allFiles = (1 << 16) - 1;
constexpr std::uint64_t fileOnly = execute | writeFile | readFile | truncate | ioctlDevice;
constexpr std::uint64_t allNetwork = 1 << 0 | 1 << 1;
constexpr std::uint64_t allScopes = 1 << 0 | 1 << 1;
//! ABI 6 (Linux 6.12) keeps signals inside the sandbox; without it Blender could kill the programs of the user.
constexpr long minimumAbi = 6;

struct RulesetAttributes {
    std::uint64_t handledFiles;
    std::uint64_t handledNetwork;
    std::uint64_t scoped;
};

struct __attribute__((packed)) PathBeneath {
    std::uint64_t allowed;
    std::int32_t parent;
};
}

constexpr std::uint64_t readOnly = Landlock::execute | Landlock::readFile | Landlock::readDir;
constexpr std::uint64_t device = Landlock::readFile | Landlock::writeFile | Landlock::readDir | Landlock::ioctlDevice;
constexpr std::array systemFolders{"/usr", "/lib", "/lib64", "/bin", "/etc", "/proc", "/sys"};
constexpr std::array plainDevices{"/dev/null", "/dev/zero", "/dev/full", "/dev/random", "/dev/urandom", "/dev/nvidia-caps", "/dev/kfd"};
//! The program sees only these folders of the root; the others, with the files of the user and the sockets of the session, get an empty tmpfs.
constexpr std::array shownRootFolders{"usr", "lib", "lib64", "lib32", "bin", "sbin", "etc", "proc", "sys", "dev"};
constexpr unsigned long namespaceFlags = CLONE_NEWNS | CLONE_NEWCGROUP | CLONE_NEWUTS | CLONE_NEWIPC | CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNET;
constexpr std::array deniedCalls{SYS_unshare,
                                 SYS_setns,
                                 SYS_mount,
                                 SYS_umount2,
                                 SYS_pivot_root,
                                 SYS_chroot,
                                 SYS_keyctl,
                                 SYS_add_key,
                                 SYS_request_key,
                                 SYS_bpf,
                                 SYS_perf_event_open,
                                 SYS_userfaultfd,
                                 SYS_ptrace,
                                 SYS_process_vm_readv,
                                 SYS_process_vm_writev,
                                 SYS_kexec_load,
                                 SYS_kexec_file_load,
                                 SYS_init_module,
                                 SYS_finit_module,
                                 SYS_delete_module,
                                 SYS_open_by_handle_at,
                                 SYS_name_to_handle_at,
                                 SYS_fsopen,
                                 SYS_fsconfig,
                                 SYS_fsmount,
                                 SYS_fspick,
                                 SYS_open_tree,
                                 SYS_move_mount,
                                 SYS_mount_setattr,
                                 SYS_io_uring_setup,
                                 SYS_io_uring_enter,
                                 SYS_io_uring_register,
                                 SYS_acct,
                                 SYS_swapon,
                                 SYS_swapoff,
                                 SYS_reboot,
                                 SYS_quotactl,
                                 SYS_syslog,
                                 SYS_vhangup};

struct Rule {
    std::string path;
    std::uint64_t access = 0;
};

//! A folder that the program uses and that a hidden folder covers, with the folders to create above it on the tmpfs.
struct Shown {
    std::string path;
    std::vector<std::string> parents;
};

struct Plan {
    std::string program;
    std::string writable;
    std::vector<std::string> hidden;
    std::vector<Shown> shown;
    std::string uidMap;
    std::string gidMap;
    std::vector<Rule> rules;
    std::vector<std::string> argumentTexts;
    std::vector<std::string> environmentTexts;
    std::vector<char*> arguments;
    std::vector<char*> environment;
    std::vector<sock_filter> filter;
    rlim_t dataLimit = RLIM_INFINITY;
};

sock_filter statement(const std::uint16_t code, const std::uint32_t value) {
    return BPF_STMT(code, value);
}

sock_filter jump(const std::uint16_t code, const std::uint32_t value, const std::uint8_t ifTrue, const std::uint8_t ifFalse) {
    return BPF_JUMP(code, value, ifTrue, ifFalse);
}

//! clone3 gets ENOSYS, so the C library falls back to clone, whose flags the filter can read.
std::vector<sock_filter> seccompFilter() {
    constexpr std::uint32_t denied = SECCOMP_RET_ERRNO | EPERM;
    std::vector<sock_filter> filter{
        statement(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
        jump(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
        statement(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        statement(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        jump(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1),
        statement(BPF_RET | BPF_K, denied),
        jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone3, 0, 1),
        statement(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
        jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 4),
        statement(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args)),
        jump(BPF_JMP | BPF_JSET | BPF_K, static_cast<std::uint32_t>(namespaceFlags), 0, 1),
        statement(BPF_RET | BPF_K, denied),
        statement(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    for (const long call : deniedCalls) {
        filter.push_back(jump(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(call), 0, 1));
        filter.push_back(statement(BPF_RET | BPF_K, denied));
    }
    filter.push_back(statement(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    return filter;
}

std::string nvidiaMinor(const std::string& location) {
    std::ifstream information("/proc/driver/nvidia/gpus/" + location + ".0/information");
    constexpr std::string_view label = "Device Minor:";
    for (std::string line; std::getline(information, line);) {
        if (!line.starts_with(label))
            continue;
        const std::size_t start = line.find_first_not_of(" \t", label.size());
        if (start != std::string::npos)
            return line.substr(start);
    }
    return {};
}

bool isNumberedGpu(const std::string_view name) {
    constexpr std::string_view prefix = "nvidia";
    return name.size() > prefix.size() && name.starts_with(prefix) && std::ranges::all_of(name.substr(prefix.size()), [](const char character) {
               return character >= '0' && character <= '9';
           });
}

//! CUDA, OptiX, HIP, Vulkan and OpenGL skip a GPU whose device files they cannot open; HIP needs the render node beside /dev/kfd.
Result<void> addGpuRules(const std::optional<Gpu>& gpu, std::vector<Rule>& result) {
    std::string ownGpu;
    if (gpu) {
        const std::string minor = nvidiaMinor(gpu->location);
        if (!minor.empty())
            ownGpu = "nvidia" + minor;
        result.push_back({"/dev/dri", Landlock::readDir});
        bool found = !ownGpu.empty();
        for (const char* node : {"card", "render"}) {
            std::error_code error;
            const std::filesystem::path path = std::filesystem::canonical(std::format("/dev/dri/by-path/pci-{}.0-{}", gpu->location, node), error);
            if (error)
                continue;
            result.push_back({path.string(), device});
            found = true;
        }
        if (!found)
            return fail("sandbox-gpu", std::format("This PC has no GPU at {}.", gpu->location));
    } else
        result.push_back({"/dev/dri", device});
    std::error_code error;
    for (auto entry = std::filesystem::directory_iterator("/dev", error); !error && entry != std::filesystem::directory_iterator(); entry.increment(error)) {
        const std::string name = entry->path().filename().string();
        if (!name.starts_with("nvidia") || (gpu && isNumberedGpu(name) && name != ownGpu))
            continue;
        result.push_back({entry->path().string(), device});
    }
    return {};
}

Result<std::vector<Rule>> rules(const SandboxCommand& command) {
    std::vector<Rule> result;
    for (const char* folder : systemFolders)
        result.push_back({folder, readOnly});
    result.push_back({command.readable.string(), readOnly});
    for (const char* path : plainDevices)
        result.push_back({path, device});
    if (auto added = addGpuRules(command.gpu, result); !added)
        return std::unexpected(std::move(added.error()));
    result.push_back({command.writable.string(), Landlock::allFiles});
    result.push_back({"/tmp", Landlock::allFiles});
    result.push_back({"/dev/shm", Landlock::allFiles});
    return result;
}

std::vector<std::string> hiddenFolders() {
    std::vector<std::string> result;
    std::error_code error;
    for (auto entry = std::filesystem::directory_iterator("/", error); !error && entry != std::filesystem::directory_iterator(); entry.increment(error)) {
        const std::string name = entry->path().filename().string();
        if (!entry->is_symlink(error) && entry->is_directory(error) && std::ranges::find(shownRootFolders, name) == shownRootFolders.end())
            result.push_back(entry->path().string());
    }
    result.push_back("/dev/shm");
    return result;
}

//! The outer folder first, so that the bind of an inner folder stays on top.
std::vector<Shown> shownFolders(const SandboxCommand& command, const std::vector<std::string>& hidden) {
    std::vector<Shown> result;
    for (const std::filesystem::path* folder : {&command.readable, &command.writable}) {
        std::error_code error;
        const std::filesystem::path real = std::filesystem::weakly_canonical(*folder, error);
        const std::string path = (error ? *folder : real).string();
        if (std::ranges::none_of(hidden, [&](const std::string& top) {
                return path.starts_with(top + "/");
            }))
            continue;
        Shown shown{.path = path, .parents = {}};
        for (std::size_t at = path.find('/', 1); at != std::string::npos; at = path.find('/', at + 1))
            shown.parents.push_back(path.substr(0, at));
        result.push_back(std::move(shown));
    }
    std::ranges::sort(result, {}, [](const Shown& shown) {
        return shown.path.size();
    });
    return result;
}

Result<Plan> makePlan(const SandboxCommand& command) {
    auto allowed = rules(command);
    if (!allowed)
        return std::unexpected(std::move(allowed.error()));
    std::vector<std::string> hidden = hiddenFolders();
    std::vector<Shown> shown = shownFolders(command, hidden);
    Plan plan{.program = command.program.string(),
              .writable = command.writable.string(),
              .hidden = std::move(hidden),
              .shown = std::move(shown),
              .uidMap = std::format("{0} {0} 1\n", ::getuid()),
              .gidMap = std::format("{0} {0} 1\n", ::getgid()),
              .rules = std::move(*allowed),
              .filter = seccompFilter()};
    plan.argumentTexts.push_back(plan.program);
    plan.argumentTexts.insert(plan.argumentTexts.end(), command.arguments.begin(), command.arguments.end());
    plan.environmentTexts = {"PATH=/usr/bin:/bin", "LANG=C.UTF-8"};
    for (const auto& [name, value] : command.environment)
        plan.environmentTexts.push_back(name + "=" + value);
    for (std::string& text : plan.argumentTexts)
        plan.arguments.push_back(text.data());
    plan.arguments.push_back(nullptr);
    for (std::string& text : plan.environmentTexts)
        plan.environment.push_back(text.data());
    plan.environment.push_back(nullptr);
    if (command.memoryMegabytes > 0)
        plan.dataLimit = static_cast<rlim_t>(command.memoryMegabytes) * 1024 * 1024;
    return plan;
}

void writeText(const int file, const std::string_view text) {
    static_cast<void>(::write(file, text.data(), text.size()));
}

//! Runs in the forked child, so it calls only the system and allocates nothing.
[[noreturn]] void quit(const std::string_view step) {
    const int code = errno;
    std::array<char, 16> digits{};
    std::size_t at = digits.size();
    for (int rest = code; at > 0 && (rest > 0 || at == digits.size()); rest /= 10)
        digits[--at] = static_cast<char>('0' + rest % 10);
    writeText(STDERR_FILENO, "The render sandbox cannot start: ");
    writeText(STDERR_FILENO, step);
    writeText(STDERR_FILENO, " failed with errno ");
    writeText(STDERR_FILENO, std::string_view(digits.data() + at, digits.size() - at));
    writeText(STDERR_FILENO, "\n");
    ::_exit(126);
}

void writeFile(const char* path, const std::string& text, const std::string_view step) {
    const int file = ::open(path, O_WRONLY | O_CLOEXEC);
    if (file < 0 || ::write(file, text.data(), text.size()) != static_cast<ssize_t>(text.size()))
        quit(step);
    ::close(file);
}

bool isFolder(const char* path) {
    struct stat status{};
    return ::stat(path, &status) == 0 && S_ISDIR(status.st_mode);
}

void addRules(const int ruleset, const std::vector<Rule>& rules) {
    for (const Rule& rule : rules) {
        const int file = ::open(rule.path.c_str(), O_PATH | O_CLOEXEC);
        if (file < 0 && errno == ENOENT)
            continue;
        if (file < 0)
            quit(rule.path);
        struct stat status{};
        if (::fstat(file, &status) != 0)
            quit(rule.path);
        const Landlock::PathBeneath beneath{.allowed = S_ISDIR(status.st_mode) ? rule.access : rule.access & Landlock::fileOnly, .parent = file};
        if (::syscall(Landlock::addRule, ruleset, Landlock::rulePathBeneath, &beneath, 0) != 0)
            quit(rule.path);
        ::close(file);
    }
}

//! Hides the folders of the root behind an empty tmpfs, then binds the folders of the program back to their paths.
void showFolders(const Plan& plan) {
    std::array<int, 2> files{-1, -1};
    for (std::size_t index = 0; index < plan.shown.size(); ++index)
        if (files[index] = ::open(plan.shown[index].path.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC); files[index] < 0)
            quit(plan.shown[index].path);
    for (const std::string& folder : plan.hidden)
        if (isFolder(folder.c_str()) && ::mount("tmpfs", folder.c_str(), "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "mode=0755") != 0)
            quit(folder);
    for (std::size_t index = 0; index < plan.shown.size(); ++index) {
        const Shown& shown = plan.shown[index];
        for (const std::string& parent : shown.parents)
            if (::mkdir(parent.c_str(), 0755) != 0 && errno != EEXIST)
                quit(parent);
        if (::mkdir(shown.path.c_str(), 0755) != 0 && errno != EEXIST)
            quit(shown.path);
        std::array<char, 32> source{};
        const std::string_view prefix = "/proc/self/fd/";
        std::ranges::copy(prefix, source.begin());
        std::array<char, 12> digits{};
        std::size_t at = digits.size();
        for (int rest = files[index]; at > 0 && (rest > 0 || at == digits.size()); rest /= 10)
            digits[--at] = static_cast<char>('0' + rest % 10);
        std::copy(digits.begin() + static_cast<std::ptrdiff_t>(at), digits.end(), source.begin() + static_cast<std::ptrdiff_t>(prefix.size()));
        if (::mount(source.data(), shown.path.c_str(), nullptr, MS_BIND | MS_REC, nullptr) != 0)
            quit(shown.path);
        ::close(files[index]);
    }
}

[[noreturn]] void enterSandbox(const Plan& plan) {
    if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0)
        quit("PR_SET_PDEATHSIG");
    if (::unshare(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWIPC) != 0)
        quit("unshare");
    writeFile("/proc/self/setgroups", "deny", "setgroups");
    writeFile("/proc/self/uid_map", plan.uidMap, "uid_map");
    writeFile("/proc/self/gid_map", plan.gidMap, "gid_map");
    if (::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
        quit("mount /");
    showFolders(plan);
    const rlimit noCore{0, 0};
    const rlimit data{plan.dataLimit, plan.dataLimit};
    if (::setrlimit(RLIMIT_CORE, &noCore) != 0 || ::setrlimit(RLIMIT_DATA, &data) != 0)
        quit("setrlimit");
    const long abi = ::syscall(Landlock::createRuleset, nullptr, 0, Landlock::createVersion);
    if (abi < Landlock::minimumAbi) {
        errno = abi < 0 ? errno : 0;
        quit("Landlock ABI 6 (Linux 6.12)");
    }
    const Landlock::RulesetAttributes attributes{.handledFiles = Landlock::allFiles, .handledNetwork = Landlock::allNetwork, .scoped = Landlock::allScopes};
    const int ruleset = static_cast<int>(::syscall(Landlock::createRuleset, &attributes, sizeof(attributes), 0));
    if (ruleset < 0)
        quit("landlock_create_ruleset");
    addRules(ruleset, plan.rules);
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        quit("PR_SET_NO_NEW_PRIVS");
    if (::syscall(Landlock::restrictSelf, ruleset, 0) != 0)
        quit("landlock_restrict_self");
    ::close(ruleset);
    const sock_fprog program{.len = static_cast<unsigned short>(plan.filter.size()), .filter = const_cast<sock_filter*>(plan.filter.data())};
    if (::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0)
        quit("seccomp");
    if (::chdir(plan.writable.c_str()) != 0)
        quit("chdir");
    ::execve(plan.program.c_str(), plan.arguments.data(), plan.environment.data());
    quit(plan.program);
}

}

Result<int> Sandbox::run(const SandboxCommand& command, const LineHandler& lines) {
    const auto plan = makePlan(command);
    if (!plan)
        return std::unexpected(plan.error());
    reproc::options options;
    options.redirect.in.type = reproc::redirect::discard;
    options.redirect.out.type = reproc::redirect::pipe;
    options.redirect.err.type = reproc::redirect::stdout_;
    reproc::process process;
    {
        const std::scoped_lock lock(mutex);
        if (cancelRequested)
            return RmlKit::Core::cancelled();
        const auto [child, error] = process.fork(options);
        if (error)
            return fail("sandbox-start", "The render sandbox does not start: " + error.message());
        if (child)
            enterSandbox(*plan);
        pid = process.pid().first;
    }
    LineSplitter output(lines);
    const std::error_code drained = reproc::drain(
        process,
        [&output](reproc::stream, const std::uint8_t* buffer, const std::size_t size) {
            output.add(std::string_view(reinterpret_cast<const char*>(buffer), size));
            return std::error_code();
        },
        reproc::sink::null);
    output.flush();
    {
        const std::scoped_lock lock(mutex);
        pid = 0;
    }
    const auto [status, waited] = process.wait(reproc::infinite);
    const std::scoped_lock lock(mutex);
    if (cancelRequested)
        return RmlKit::Core::cancelled();
    if (drained)
        return fail("sandbox-read", "The output of the render cannot be read: " + drained.message());
    if (waited)
        return fail("sandbox-wait", "The render does not stop: " + waited.message());
    return status;
}

void Sandbox::cancel() {
    const std::scoped_lock lock(mutex);
    cancelRequested = true;
    if (pid > 0)
        ::kill(pid, SIGKILL);
}

}

#endif
