#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "RmlKit/Rpc/Server.h"
#include "Server/Database/Database.h"
#include "Shared/Api.h"

namespace Rendavia::Server {

using NodeCaller = RmlKit::Rpc::Authorized<Role::Node>;
using AdminCaller = RmlKit::Rpc::Authorized<Role::Admin>;
using PersonCaller = RmlKit::Rpc::Authorized<Role::User, Role::Admin>;
template <typename T>
using Result = RmlKit::Rpc::Result<T>;

struct InspectionFiles {
    std::string blendPath;
    std::vector<FileEntry> files;
};

class Scheduler final {
public:
    static constexpr std::int64_t leaseSeconds = 120;
    static constexpr std::int64_t challengeSeconds = 60;
    static constexpr std::int32_t maxAttempts = 3;
    static constexpr std::int32_t maxChunkFrames = 25;

    Scheduler(Database& database, RmlKit::Rpc::Server& server, std::function<std::int64_t()> clock);

    void serve();
    void onPacking(std::function<void(std::int64_t job)> action);
    //! Moves a job whose frames are all done to packing and starts the zip.
    Result<void> pack(std::int64_t job);

    Result<std::int64_t> registerNode(const PersonCaller& caller, std::string_view name, std::string_view publicKey, std::string_view gpu,
                                      std::int64_t vramBytes);
    Result<std::string> nodeChallenge(std::int64_t nodeId);
    Result<void> nodeLogIn(RmlKit::Rpc::Session& session, std::int64_t nodeId, std::string_view signature);
    //! A lease of a node that has no connection runs out after leaseSeconds, so a node that comes back in time keeps its render.
    Result<void> nodeClosed(const RmlKit::Rpc::Session& session);

    Result<void> reportCapabilities(const NodeCaller& caller, const std::vector<Capability>& capabilities);
    Result<void> setPaused(const NodeCaller& caller, bool paused);
    Result<std::vector<Offer>> offers(const NodeCaller& caller);
    Result<void> acceptJob(const NodeCaller& caller, std::int64_t jobId);
    Result<void> declineJob(const NodeCaller& caller, std::int64_t jobId);
    Result<std::vector<NodeOffer>> nodeOffers(const PersonCaller& caller);
    Result<void> acceptJobOn(const PersonCaller& caller, std::int64_t nodeId, std::int64_t jobId);
    Result<void> declineJobOn(const PersonCaller& caller, std::int64_t nodeId, std::int64_t jobId);
    Result<std::optional<Lease>> nextTask(const NodeCaller& caller);
    Result<void> reportFrame(const NodeCaller& caller, std::int64_t taskId, std::int32_t frame);
    Result<void> finishTask(const NodeCaller& caller, std::int64_t taskId);
    Result<void> failTask(const NodeCaller& caller, std::int64_t taskId, std::string_view log);
    Result<std::vector<std::int64_t>> inspectingJobs();
    //! The files of a job that waits for inspection, or nothing when the job does not wait any more.
    Result<std::optional<InspectionFiles>> inspectionFiles(std::int64_t jobId);
    Result<void> finishInspection(std::int64_t jobId, const InspectReport& report);
    Result<void> failInspection(std::int64_t jobId, std::string_view log);
    Result<bool> needsBlob(std::int64_t node, std::string_view owner, std::string_view hash);
    //! The number of the current lease of a task in this server run, or 0 for a lease from before the start.
    std::int64_t leaseNumber(std::int64_t taskId);

    Result<std::vector<NodeInfo>> nodes(const AdminCaller& caller);
    Result<std::vector<NodeInfo>> availableNodes(const PersonCaller& caller);
    Result<std::vector<NodeInfo>> availableFor(std::string_view user);
    Result<void> setNodeState(const AdminCaller& caller, std::int64_t id, NodeState state);
    Result<void> setNodeTrusted(const AdminCaller& caller, std::int64_t id, bool trusted);

    Result<void> expireLeases();
    Result<JobSummary> summary(std::int64_t jobId);
    void announceJob(std::int64_t jobId);
    void announceOffers();
    void announceNodes();

private:
    struct Challenge {
        std::string nonce;
        std::int64_t expires = 0;
    };
    struct Candidate {
        Offer offer;
        Device device = Device::Cpu;
        bool accepted = false;
    };
    struct Task {
        std::int64_t id = 0;
        std::int64_t job = 0;
        std::int64_t node = 0;
        TaskStatus status = TaskStatus::Queued;
        std::int32_t attempts = 0;
        JobStatus jobStatus = JobStatus::Waiting;
        std::int32_t frameStart = 0;
        std::int32_t frameEnd = 0;
        std::optional<std::int32_t> frame;
    };

    template <typename... Values>
    Result<Statement> query(std::string_view sql, const Values&... values);
    template <typename... Values>
    Result<void> run(std::string_view sql, const Values&... values);

    Result<std::int64_t> callerNode(const NodeCaller& caller);
    Result<std::vector<Candidate>> candidates(std::int64_t node);
    Result<std::vector<Offer>> openOffers(std::int64_t node);
    Result<std::vector<NodeOffer>> ownerOffers(std::string_view owner);
    Result<std::int64_t> ownedNode(const PersonCaller& caller, std::int64_t nodeId);
    Result<void> accept(std::int64_t node, std::int64_t jobId);
    Result<void> decline(std::int64_t node, std::int64_t jobId);
    Result<void> split(std::int64_t job, const InspectReport& report);
    Result<std::optional<Lease>> lease(std::int64_t node, const Candidate& candidate);
    Result<Task> leasedTask(std::int64_t node, std::int64_t taskId);
    Result<bool> paused(std::int64_t node);
    Result<bool> exists(std::string_view sql, std::int64_t node, std::int64_t key, std::string_view owner, std::string_view hash);
    Result<std::vector<FileEntry>> jobFiles(std::int64_t job);
    Result<void> endInspection(std::int64_t jobId, JobStatus status, std::optional<std::string_view> report);
    Result<void> release(const Task& task, std::string_view log);
    Result<void> setJobStatus(std::int64_t job, JobStatus status);
    Result<NodeInfo> nodeInfo(Statement& row);
    Result<std::vector<NodeInfo>> allNodes();
    Result<std::vector<NodeInfo>> nodeList(Statement& rows);
    Result<std::vector<std::int64_t>> heldTasks(std::int64_t node);
    Result<void> leave(std::int64_t node);
    Result<void> requeueLeases(std::string_view where, std::int64_t key);

    Database& database;
    RmlKit::Rpc::Server& server;
    std::function<std::int64_t()> clock;
    std::function<void(std::int64_t)> packing;
    std::unordered_map<std::int64_t, Challenge> challenges;
    std::unordered_map<std::int64_t, std::int32_t> connections;
    std::mutex leaseNumberMutex;
    std::unordered_map<std::int64_t, std::int64_t> leaseNumbers;
    std::int64_t lastLeaseNumber = 0;
};

}
