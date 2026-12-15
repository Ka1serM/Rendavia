#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "RmlKit/Rpc/Method.h"
#include "Shared/Roles.h"

namespace Rendavia {

//! Each app pins one Blender build, so a new Blender needs a new protocolVersion and every node of one version renders the same.
inline constexpr std::int32_t protocolVersion = 4;

enum class Engine : std::uint8_t { Cycles, Eevee, Workbench, NoorRay, Other };
enum class Device : std::uint8_t { Optix, Cuda, Hip, Cpu };
enum class JobStatus : std::uint8_t { Inspecting, NeedsFix, Waiting, Rendering, Packing, Done, Failed, Cancelled };
enum class TaskStatus : std::uint8_t { Queued, Leased, Done, Failed };
enum class Renderers : std::uint8_t { AdminOnly, Trusted, Chosen };
enum class NodeState : std::uint8_t { Pending, Approved, Disabled };

struct FileEntry {
    std::string path;
    std::string hash;
    std::int64_t size = 0;
    bool executable = false;
};

struct MissingPath {
    std::string path;
    bool absolute = false;
    bool outsideProject = false;
};

struct InspectReport {
    std::string blendPath;
    Engine engine = Engine::Cycles;
    std::int32_t frameStart = 1;
    std::int32_t frameEnd = 1;
    std::int32_t frameStep = 1;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::string outputFormat;
    bool video = false;
    std::vector<MissingPath> missing;
};

struct Capability {
    Engine engine = Engine::Cycles;
    Device device = Device::Cpu;

    bool operator==(const Capability&) const = default;
};

struct NodeInfo {
    std::int64_t id = 0;
    std::string owner;
    std::string name;
    std::string gpu;
    std::int64_t vramBytes = 0;
    std::vector<Capability> capabilities;
    NodeState state = NodeState::Pending;
    bool trusted = false;
    bool online = false;
    bool paused = true;
    bool busy = false;
};

struct JobSummary {
    std::int64_t id = 0;
    std::string owner;
    std::string name;
    JobStatus status = JobStatus::Inspecting;
    std::int32_t framesDone = 0;
    std::int32_t framesTotal = 0;
    std::int64_t createdAt = 0;
};

struct JobDetail {
    JobSummary summary;
    InspectReport report;
    Renderers renderers = Renderers::AdminOnly;
    std::vector<std::string> chosenUsers;
    std::vector<std::string> outputs;
    std::string log;
};

struct Offer {
    std::int64_t jobId = 0;
    std::string owner;
    std::string name;
    InspectReport report;
};

//! An offer for a PC of the caller, so the owner of a node answers it from any app or from the web.
struct NodeOffer {
    std::int64_t nodeId = 0;
    std::string nodeName;
    Offer offer;
};

struct Lease {
    std::int64_t taskId = 0;
    std::int64_t jobId = 0;
    std::vector<FileEntry> files;
    std::string blendPath;
    std::int32_t frameStart = 1;
    std::int32_t frameEnd = 1;
    Device device = Device::Optix;
};

struct UserInfo {
    std::string name;
    Role role = Role::User;
    bool disabled = false;
    bool mustChange = false;
};

struct Hello {
    std::int32_t protocolVersion = 0;
    std::string downloadUrl;
};

inline constexpr RmlKit::Method<Hello(std::int32_t clientProtocol)> hello;
inline constexpr RmlKit::Method<void(std::string name, std::string password)> logIn;
inline constexpr RmlKit::Method<void()> logOut;
inline constexpr RmlKit::Method<void(std::string oldPassword, std::string newPassword)> changePassword;
inline constexpr RmlKit::Method<UserInfo()> me;

inline constexpr RmlKit::Method<std::vector<std::string>(std::vector<std::string> hashes)> missingBlobs;
//! The node is one of availableNodes; only it renders the job, once its owner accepts.
inline constexpr RmlKit::Method<std::int64_t(std::string name, std::vector<FileEntry> files, std::string blendPath, std::int64_t node)> createJob;
//! Adds the linked files that the app found for a job that needs a fix, and the server inspects the job again.
inline constexpr RmlKit::Method<void(std::int64_t id, std::vector<FileEntry> files)> addJobFiles;

inline constexpr RmlKit::Method<std::vector<JobSummary>()> myJobs;
inline constexpr RmlKit::Method<JobDetail(std::int64_t id)> job;
inline constexpr RmlKit::Method<void(std::int64_t id)> cancelJob;
inline constexpr RmlKit::Method<void(std::int64_t id)> resubmitJob;
//! Renders a job that needs a fix without its missing files.
inline constexpr RmlKit::Method<void(std::int64_t id)> renderAnyway;
//! An empty file asks for the zip of the job.
inline constexpr RmlKit::Method<std::string(std::int64_t id, std::string file)> downloadLink;
inline constexpr RmlKit::Method<std::vector<std::string>()> userNames;
//! The approved nodes that render the jobs of the caller: the trusted ones, the ones of admins and the caller's own.
inline constexpr RmlKit::Method<std::vector<NodeInfo>()> availableNodes;

inline constexpr RmlKit::Method<std::vector<UserInfo>()> users;
inline constexpr RmlKit::Method<std::string(std::string name)> addUser;
inline constexpr RmlKit::Method<std::string(std::string name)> resetPassword;
inline constexpr RmlKit::Method<void(std::string name, bool disabled)> setDisabled;
inline constexpr RmlKit::Method<void(std::string name)> deleteUser;
inline constexpr RmlKit::Method<std::vector<JobSummary>()> allJobs;
inline constexpr RmlKit::Method<std::vector<NodeInfo>()> nodes;
inline constexpr RmlKit::Method<void(std::int64_t id, NodeState state)> setNodeState;
inline constexpr RmlKit::Method<void(std::int64_t id, bool trusted)> setNodeTrusted;

inline constexpr RmlKit::Method<std::int64_t(std::string name, std::string publicKey, std::string gpu, std::int64_t vramBytes)> registerNode;
inline constexpr RmlKit::Method<std::string(std::int64_t nodeId)> nodeChallenge;
inline constexpr RmlKit::Method<void(std::int64_t nodeId, std::string signature)> nodeLogIn;
inline constexpr RmlKit::Method<void(std::vector<Capability> capabilities)> reportCapabilities;
inline constexpr RmlKit::Method<void(bool paused)> setPaused;
inline constexpr RmlKit::Method<std::vector<Offer>()> offers;
inline constexpr RmlKit::Method<void(std::int64_t jobId)> acceptJob;
inline constexpr RmlKit::Method<void(std::int64_t jobId)> declineJob;
inline constexpr RmlKit::Method<std::vector<NodeOffer>()> myNodeOffers;
inline constexpr RmlKit::Method<void(std::int64_t nodeId, std::int64_t jobId)> acceptJobOn;
inline constexpr RmlKit::Method<void(std::int64_t nodeId, std::int64_t jobId)> declineJobOn;
inline constexpr RmlKit::Method<std::optional<Lease>()> nextTask;
//! The node sends the frame that Blender starts, so the frames before it in the task are done.
inline constexpr RmlKit::Method<void(std::int64_t taskId, std::int32_t frame)> reportFrame;
inline constexpr RmlKit::Method<void(std::int64_t taskId)> finishTask;
inline constexpr RmlKit::Method<void(std::int64_t taskId, std::string log)> failTask;

inline constexpr RmlKit::Event<JobSummary> jobChanged;
inline constexpr RmlKit::Event<std::vector<Offer>> offersChanged;
//! The tasks that the node still holds, sent whenever the work that a node may take changes: a node that holds none asks for a task.
inline constexpr RmlKit::Event<std::vector<std::int64_t>> tasksChanged;
inline constexpr RmlKit::Event<std::vector<NodeOffer>> nodeOffersChanged;
inline constexpr RmlKit::Event<std::vector<NodeInfo>> nodesChanged;
inline constexpr RmlKit::Event<std::vector<NodeInfo>> availableNodesChanged;
//! The server tells the owner of a node that an admin approved it, so the node signs in.
inline constexpr RmlKit::Event<std::int64_t> nodeApproved;

}
