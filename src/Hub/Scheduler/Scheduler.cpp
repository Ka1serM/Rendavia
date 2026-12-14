#include "Hub/Scheduler/Scheduler.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <span>
#include <utility>

#include <monocypher.h>

#include "Hub/Inspect/Report.h"
#include "RmlKit/Rpc/Password.h"

namespace Rendavia::Hub {

namespace {

using RmlKit::Core::fail;
using RmlKit::Rpc::Session;

constexpr auto integer = [](auto value) {
    return static_cast<std::int64_t>(std::to_underlying(value));
};

bool decodeHex(const std::string_view hex, const std::span<std::uint8_t> bytes) {
    if (hex.size() != bytes.size() * 2)
        return false;
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        const char* const first = hex.data() + index * 2;
        if (std::isupper(static_cast<unsigned char>(first[0])) || std::isupper(static_cast<unsigned char>(first[1])))
            return false;
        const auto [end, error] = std::from_chars(first, first + 2, bytes[index], 16);
        if (error != std::errc{} || end != first + 2)
            return false;
    }
    return true;
}

Result<InspectReport> renderableReport(const std::string_view json) {
    auto report = readReport(json);
    if (report && (report->frameStep < 1 || report->frameEnd < report->frameStart))
        return fail("bad-report", "The inspection report has no valid frame range.");
    return report;
}

std::int32_t frameCount(const std::int32_t first, const std::int32_t last, const std::int32_t step) {
    return (last - first) / step + 1;
}

void report(const RmlKit::Core::Error& error) {
    std::fprintf(stderr, "Scheduler: %s\n", error.message.c_str());
}

bool isNode(const Session& session) {
    return session.role<Role>() == Role::Node;
}

}

Scheduler::Scheduler(Database& database, RmlKit::Rpc::Server& server, std::function<std::int64_t()> clock)
    : database(database), server(server), clock(std::move(clock)) {}

template <typename... Values>
Result<Statement> Scheduler::query(const std::string_view sql, const Values&... values) {
    auto statement = database.prepare(sql);
    if (!statement)
        return std::unexpected(statement.error());
    if (auto bound = statement->bind(values...); !bound)
        return std::unexpected(bound.error());
    return statement;
}

template <typename... Values>
Result<void> Scheduler::run(const std::string_view sql, const Values&... values) {
    auto statement = query(sql, values...);
    if (!statement)
        return std::unexpected(statement.error());
    return statement->run();
}

void Scheduler::serve() {
    server.on<Rendavia::registerNode>([this](const PersonCaller& caller, std::string name, std::string publicKey, std::string gpu, std::int64_t vram) {
        return registerNode(caller, name, publicKey, gpu, vram);
    });
    server.on<Rendavia::nodeChallenge>([this](std::int64_t nodeId) {
        return nodeChallenge(nodeId);
    });
    server.on<Rendavia::nodeLogIn>([this](Session& session, std::int64_t nodeId, std::string signature) {
        return nodeLogIn(session, nodeId, signature);
    });
    server.on<Rendavia::reportCapabilities>([this](const NodeCaller& caller, std::vector<Capability> capabilities) {
        return reportCapabilities(caller, capabilities);
    });
    server.on<Rendavia::setPaused>([this](const NodeCaller& caller, bool paused) {
        return setPaused(caller, paused);
    });
    server.on<Rendavia::offers>([this](const NodeCaller& caller) {
        return offers(caller);
    });
    server.on<Rendavia::acceptJob>([this](const NodeCaller& caller, std::int64_t jobId) {
        return acceptJob(caller, jobId);
    });
    server.on<Rendavia::declineJob>([this](const NodeCaller& caller, std::int64_t jobId) {
        return declineJob(caller, jobId);
    });
    server.on<Rendavia::myNodeOffers>([this](const PersonCaller& caller) {
        return nodeOffers(caller);
    });
    server.on<Rendavia::acceptJobOn>([this](const PersonCaller& caller, std::int64_t nodeId, std::int64_t jobId) {
        return acceptJobOn(caller, nodeId, jobId);
    });
    server.on<Rendavia::declineJobOn>([this](const PersonCaller& caller, std::int64_t nodeId, std::int64_t jobId) {
        return declineJobOn(caller, nodeId, jobId);
    });
    server.on<Rendavia::nextTask>([this](const NodeCaller& caller) {
        return nextTask(caller);
    });
    server.on<Rendavia::heartbeat>([this](const NodeCaller& caller, std::int64_t taskId, std::int32_t frame, float) {
        return heartbeat(caller, taskId, frame);
    });
    server.on<Rendavia::finishTask>([this](const NodeCaller& caller, std::int64_t taskId) {
        return finishTask(caller, taskId);
    });
    server.on<Rendavia::failTask>([this](const NodeCaller& caller, std::int64_t taskId, std::string log) {
        return failTask(caller, taskId, log);
    });
    server.on<Rendavia::nextInspection>([this](const NodeCaller& caller) {
        return nextInspection(caller);
    });
    server.on<Rendavia::inspectionHeartbeat>([this](const NodeCaller& caller, std::int64_t jobId) {
        return inspectionHeartbeat(caller, jobId);
    });
    server.on<Rendavia::finishInspection>([this](const NodeCaller& caller, std::int64_t jobId, std::string report) {
        return finishInspection(caller, jobId, report);
    });
    server.on<Rendavia::failInspection>([this](const NodeCaller& caller, std::int64_t jobId, std::string log) {
        return failInspection(caller, jobId, log);
    });
    server.on<Rendavia::nodes>([this](const AdminCaller& caller) {
        return nodes(caller);
    });
    server.on<Rendavia::setNodeState>([this](const AdminCaller& caller, std::int64_t id, NodeState state) {
        return setNodeState(caller, id, state);
    });
    server.on<Rendavia::setNodeTrusted>([this](const AdminCaller& caller, std::int64_t id, bool trusted) {
        return setNodeTrusted(caller, id, trusted);
    });
    server.every(std::chrono::seconds(10), [this] {
        if (const auto expired = expireLeases(); !expired)
            report(expired.error());
    });
}

void Scheduler::onPacking(std::function<void(std::int64_t job)> action) {
    packing = std::move(action);
}

Result<void> Scheduler::pack(const std::int64_t job) {
    if (auto packed = setJobStatus(job, JobStatus::Packing); !packed)
        return packed;
    if (packing)
        packing(job);
    return {};
}

Result<std::int64_t> Scheduler::registerNode(const PersonCaller& caller, const std::string_view name, const std::string_view publicKey,
                                             const std::string_view gpu, const std::int64_t vramBytes) {
    std::array<std::uint8_t, 32> key{};
    if (name.empty() || !decodeHex(publicKey, key) || vramBytes < 0)
        return fail("bad-request", "A node needs a name, a public key of 64 lowercase hex digits and a VRAM size.");
    auto existing = query("SELECT id, owner FROM nodes WHERE public_key = ?", publicKey);
    if (!existing)
        return std::unexpected(existing.error());
    const auto found = existing->step();
    if (!found)
        return std::unexpected(found.error());
    if (*found) {
        const std::int64_t id = existing->integer(0);
        if (existing->text(1) != caller.user)
            return fail("key-taken", "Another user registered this node key.");
        if (auto updated = run("UPDATE nodes SET name = ?, gpu = ?, vram = ? WHERE id = ?", name, gpu, vramBytes, id); !updated)
            return std::unexpected(updated.error());
        announceNodes();
        return id;
    }
    auto inserted = run("INSERT INTO nodes (owner, name, public_key, gpu, vram, state, trusted, paused, last_seen) VALUES (?, ?, ?, ?, ?, ?, 0, 1, 0)",
                        std::string_view(caller.user), name, publicKey, gpu, vramBytes, integer(NodeState::Pending));
    if (!inserted)
        return std::unexpected(inserted.error());
    const std::int64_t id = database.lastInsertId();
    announceNodes();
    return id;
}

Result<std::string> Scheduler::nodeChallenge(const std::int64_t nodeId) {
    auto node = query("SELECT 1 FROM nodes WHERE id = ?", nodeId);
    if (!node)
        return std::unexpected(node.error());
    const auto found = node->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return fail("not-found", "The hub has no such node.");
    Challenge& challenge = challenges[nodeId];
    challenge = {.nonce = RmlKit::Rpc::newToken(), .expires = clock() + challengeSeconds};
    return challenge.nonce;
}

Result<void> Scheduler::nodeLogIn(Session& session, const std::int64_t nodeId, const std::string_view signature) {
    const auto challenge = challenges.find(nodeId);
    if (challenge == challenges.end())
        return fail("challenge-expired", "Ask for a new node challenge.");
    const Challenge issued = std::move(challenge->second);
    challenges.erase(challenge);
    if (issued.expires < clock())
        return fail("challenge-expired", "Ask for a new node challenge.");
    auto node =
        query("SELECT nodes.public_key, nodes.owner, nodes.state, users.disabled FROM nodes JOIN users ON users.name = nodes.owner WHERE nodes.id = ?", nodeId);
    if (!node)
        return std::unexpected(node.error());
    const auto found = node->step();
    if (!found)
        return std::unexpected(found.error());
    std::array<std::uint8_t, 32> key{};
    std::array<std::uint8_t, 64> signatureBytes{};
    if (!*found || !decodeHex(node->text(0), key) || !decodeHex(signature, signatureBytes)
        || crypto_eddsa_check(signatureBytes.data(), key.data(), reinterpret_cast<const std::uint8_t*>(issued.nonce.data()), issued.nonce.size()) != 0)
        return fail("bad-signature", "The node signature does not match.");
    if (node->integer(2) != integer(NodeState::Approved))
        return fail("node-not-approved", "An admin has not approved this node.");
    if (node->integer(3) != 0)
        return fail("unauthorized", "The owner of this node is disabled.");
    std::string owner(node->text(1));
    if (auto seen = run("UPDATE nodes SET last_seen = ? WHERE id = ?", clock(), nodeId); !seen)
        return seen;
    session.login(std::move(owner), Role::Node, nodeId);
    announceNodes();
    announceOffers();
    return {};
}

Result<std::int64_t> Scheduler::callerNode(const NodeCaller& caller) {
    const std::optional<std::int64_t> id = caller.session.subject();
    if (!id)
        return fail("unauthorized", "Sign the node challenge first.");
    auto node = query("SELECT owner, state FROM nodes WHERE id = ?", *id);
    if (!node)
        return std::unexpected(node.error());
    const auto found = node->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found || node->text(0) != caller.user)
        return fail("unauthorized", "This node does not belong to the user.");
    if (node->integer(1) != integer(NodeState::Approved))
        return fail("node-not-approved", "An admin has not approved this node.");
    if (auto seen = run("UPDATE nodes SET last_seen = ? WHERE id = ?", clock(), *id); !seen)
        return std::unexpected(seen.error());
    return *id;
}

Result<void> Scheduler::reportCapabilities(const NodeCaller& caller, const std::vector<Capability>& capabilities) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    if (auto cleared = run("DELETE FROM node_capabilities WHERE node = ?", *node); !cleared)
        return cleared;
    for (const Capability& capability : capabilities)
        if (auto added = run("INSERT OR IGNORE INTO node_capabilities (node, engine, device) VALUES (?, ?, ?)", *node, integer(capability.engine),
                             integer(capability.device));
            !added)
            return added;
    announceNodes();
    announceOffers();
    return {};
}

Result<void> Scheduler::setPaused(const NodeCaller& caller, const bool paused) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    if (auto updated = run("UPDATE nodes SET paused = ? WHERE id = ?", paused, *node); !updated)
        return updated;
    announceNodes();
    return {};
}

Result<std::vector<Scheduler::Candidate>> Scheduler::candidates(const std::int64_t node) {
    auto capabilityRows = query("SELECT engine, device FROM node_capabilities WHERE node = ?", node);
    if (!capabilityRows)
        return std::unexpected(capabilityRows.error());
    std::vector<Capability> capabilities;
    while (true) {
        const auto row = capabilityRows->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            break;
        capabilities.push_back({.engine = static_cast<Engine>(capabilityRows->integer(0)), .device = static_cast<Device>(capabilityRows->integer(1))});
    }
    //! A node takes the jobs of its own owner without an offer, so nobody has to accept their own render on their own PC.
    auto jobs = query("SELECT j.id, j.owner, j.name, j.report, n.owner = j.owner OR EXISTS (SELECT 1 FROM job_accepts a WHERE a.job = j.id AND a.node = n.id) "
                      "FROM jobs j, nodes n JOIN users u ON u.name = n.owner "
                      "WHERE n.id = ?1 AND n.state = ?2 AND j.status IN (?3, ?4) AND j.report IS NOT NULL "
                      "AND NOT EXISTS (SELECT 1 FROM job_declines d WHERE d.job = j.id AND d.node = n.id) "
                      "AND (u.role = ?5 OR n.owner = j.owner OR (j.renderers = ?6 AND n.trusted = 1) "
                      "OR (j.renderers = ?7 AND EXISTS (SELECT 1 FROM job_chosen c WHERE c.job = j.id AND c.user = n.owner))) "
                      "ORDER BY j.id",
                      node, integer(NodeState::Approved), integer(JobStatus::Waiting), integer(JobStatus::Rendering), integer(Role::Admin),
                      integer(Renderers::Trusted), integer(Renderers::Chosen));
    if (!jobs)
        return std::unexpected(jobs.error());
    std::vector<Candidate> found;
    while (true) {
        const auto row = jobs->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            break;
        auto inspected = renderableReport(jobs->text(3));
        if (!inspected) {
            report(inspected.error());
            continue;
        }
        std::optional<Device> device;
        for (const Capability& capability : capabilities)
            if (capability.engine == inspected->engine && (!device || capability.device < *device))
                device = capability.device;
        if (!device)
            continue;
        found.push_back({.offer = {.jobId = jobs->integer(0), .owner = std::string(jobs->text(1)), .name = std::string(jobs->text(2)), .report = *inspected},
                         .device = *device,
                         .accepted = jobs->integer(4) != 0});
    }
    return found;
}

Result<std::vector<Offer>> Scheduler::openOffers(const std::int64_t node) {
    auto found = candidates(node);
    if (!found)
        return std::unexpected(found.error());
    std::vector<Offer> open;
    for (Candidate& candidate : *found)
        if (!candidate.accepted)
            open.push_back(std::move(candidate.offer));
    return open;
}

Result<std::vector<Offer>> Scheduler::offers(const NodeCaller& caller) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    return openOffers(*node);
}

Result<void> Scheduler::acceptJob(const NodeCaller& caller, const std::int64_t jobId) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    return accept(*node, jobId);
}

Result<void> Scheduler::declineJob(const NodeCaller& caller, const std::int64_t jobId) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    return decline(*node, jobId);
}

Result<std::vector<NodeOffer>> Scheduler::nodeOffers(const PersonCaller& caller) {
    return ownerOffers(caller.user);
}

Result<void> Scheduler::acceptJobOn(const PersonCaller& caller, const std::int64_t nodeId, const std::int64_t jobId) {
    const auto node = ownedNode(caller, nodeId);
    if (!node)
        return std::unexpected(node.error());
    return accept(*node, jobId);
}

Result<void> Scheduler::declineJobOn(const PersonCaller& caller, const std::int64_t nodeId, const std::int64_t jobId) {
    const auto node = ownedNode(caller, nodeId);
    if (!node)
        return std::unexpected(node.error());
    return decline(*node, jobId);
}

Result<std::vector<NodeOffer>> Scheduler::ownerOffers(const std::string_view owner) {
    auto owned = query("SELECT id, name FROM nodes WHERE owner = ? AND state = ? ORDER BY id", owner, integer(NodeState::Approved));
    if (!owned)
        return std::unexpected(owned.error());
    std::vector<std::pair<std::int64_t, std::string>> nodes;
    while (true) {
        const auto row = owned->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            break;
        nodes.emplace_back(owned->integer(0), std::string(owned->text(1)));
    }
    std::vector<NodeOffer> found;
    for (const auto& [id, name] : nodes) {
        auto open = openOffers(id);
        if (!open)
            return std::unexpected(open.error());
        for (Offer& offer : *open)
            found.push_back({.nodeId = id, .nodeName = name, .offer = std::move(offer)});
    }
    return found;
}

Result<std::int64_t> Scheduler::ownedNode(const PersonCaller& caller, const std::int64_t nodeId) {
    auto node = query("SELECT state FROM nodes WHERE id = ? AND owner = ?", nodeId, std::string_view(caller.user));
    if (!node)
        return std::unexpected(node.error());
    const auto found = node->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return fail("not-found", "You have no such node.");
    if (node->integer(0) != integer(NodeState::Approved))
        return fail("node-not-approved", "An admin has not approved this node yet.");
    return nodeId;
}

Result<void> Scheduler::accept(const std::int64_t node, const std::int64_t jobId) {
    const auto found = candidates(node);
    if (!found)
        return std::unexpected(found.error());
    if (std::ranges::none_of(*found, [jobId](const Candidate& candidate) {
            return candidate.offer.jobId == jobId;
        }))
        return fail("not-offered", "This node cannot take this job.");
    if (auto accepted = run("INSERT OR IGNORE INTO job_accepts (job, node) VALUES (?, ?)", jobId, node); !accepted)
        return accepted;
    announceOffers();
    return {};
}

Result<void> Scheduler::decline(const std::int64_t node, const std::int64_t jobId) {
    if (auto declined = run("INSERT OR IGNORE INTO job_declines (job, node) SELECT id, ? FROM jobs WHERE id = ?", node, jobId); !declined)
        return declined;
    if (database.changes() == 0)
        return fail("not-found", "The hub has no such job.");
    if (auto removed = run("DELETE FROM job_accepts WHERE job = ? AND node = ?", jobId, node); !removed)
        return removed;
    announceOffers();
    return {};
}

Result<void> Scheduler::split(const std::int64_t job, const InspectReport& inspected) {
    auto existing = query("SELECT EXISTS (SELECT 1 FROM tasks WHERE job = ?), (SELECT COUNT(*) FROM nodes WHERE state = ?)", job, integer(NodeState::Approved));
    if (!existing)
        return std::unexpected(existing.error());
    if (auto row = existing->step(); !row)
        return std::unexpected(row.error());
    if (existing->integer(0) != 0)
        return {};
    const std::int64_t approved = std::max<std::int64_t>(1, existing->integer(1));
    const std::int32_t frames = frameCount(inspected.frameStart, inspected.frameEnd, inspected.frameStep);
    const std::int32_t chunk = inspected.video ? frames : static_cast<std::int32_t>(std::clamp<std::int64_t>(frames / approved, 1, maxChunkFrames));
    if (auto begun = database.execute("BEGIN IMMEDIATE"); !begun)
        return begun;
    for (std::int32_t first = 0; first < frames; first += chunk) {
        const std::int32_t last = std::min(first + chunk, frames) - 1;
        auto added = run("INSERT INTO tasks (job, frame_start, frame_end, status, attempts) VALUES (?, ?, ?, ?, 0)", job,
                         inspected.frameStart + first * inspected.frameStep, inspected.frameStart + last * inspected.frameStep, integer(TaskStatus::Queued));
        if (!added) {
            static_cast<void>(database.execute("ROLLBACK"));
            return added;
        }
    }
    return database.execute("COMMIT");
}

Result<std::optional<Lease>> Scheduler::lease(const std::int64_t node, const Candidate& candidate) {
    const std::int64_t job = candidate.offer.jobId;
    if (auto tasks = split(job, candidate.offer.report); !tasks)
        return std::unexpected(tasks.error());
    auto task = query("SELECT t.id, t.frame_start, t.frame_end, j.image_digest, j.blend_path, j.status FROM tasks t JOIN jobs j ON j.id = t.job "
                      "WHERE t.job = ? AND t.status = ? ORDER BY t.id LIMIT 1",
                      job, integer(TaskStatus::Queued));
    if (!task)
        return std::unexpected(task.error());
    const auto found = task->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return std::nullopt;
    Lease granted{.taskId = task->integer(0),
                  .jobId = job,
                  .imageDigest = std::string(task->text(3)),
                  .files = {},
                  .blendPath = std::string(task->text(4)),
                  .frameStart = static_cast<std::int32_t>(task->integer(1)),
                  .frameEnd = static_cast<std::int32_t>(task->integer(2)),
                  .device = candidate.device,
                  .leaseSeconds = leaseSeconds};
    const bool starts = task->integer(5) == integer(JobStatus::Waiting);
    auto files = jobFiles(job);
    if (!files)
        return std::unexpected(files.error());
    granted.files = std::move(*files);
    if (auto leased = run("UPDATE tasks SET status = ?, node = ?, lease_until = ?, attempts = attempts + 1, frame = NULL WHERE id = ?", integer(TaskStatus::Leased), node,
                          clock() + leaseSeconds, granted.taskId);
        !leased)
        return std::unexpected(leased.error());
    {
        const std::scoped_lock lock(leaseNumberMutex);
        leaseNumbers[granted.taskId] = ++lastLeaseNumber;
    }
    if (!starts)
        return granted;
    if (auto started = setJobStatus(job, JobStatus::Rendering); !started)
        return std::unexpected(started.error());
    return granted;
}

Result<std::vector<FileEntry>> Scheduler::jobFiles(const std::int64_t job) {
    auto files = query("SELECT f.path, f.hash, b.size, f.executable FROM job_files f JOIN blobs b ON b.hash = f.hash WHERE f.job = ? ORDER BY f.path", job);
    if (!files)
        return std::unexpected(files.error());
    std::vector<FileEntry> entries;
    while (true) {
        const auto row = files->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            return entries;
        entries.push_back(
            {.path = std::string(files->text(0)), .hash = std::string(files->text(1)), .size = files->integer(2), .executable = files->integer(3) != 0});
    }
}

Result<bool> Scheduler::paused(const std::int64_t node) {
    auto row = query("SELECT paused FROM nodes WHERE id = ?", node);
    if (!row)
        return std::unexpected(row.error());
    if (auto found = row->step(); !found)
        return std::unexpected(found.error());
    return row->integer(0) != 0;
}

Result<bool> Scheduler::exists(const std::string_view sql, const std::int64_t node, const std::int64_t key, const std::string_view owner,
                               const std::string_view hash) {
    auto row = query(sql, node, key, owner, integer(NodeState::Approved), hash);
    if (!row)
        return std::unexpected(row.error());
    const auto found = row->step();
    if (!found)
        return std::unexpected(found.error());
    return *found;
}

//! A node reads a blob only while it holds a render task or an inspection of a job with that file.
Result<bool> Scheduler::needsBlob(const std::int64_t node, const std::string_view owner, const std::string_view hash) {
    const auto leased = exists("SELECT 1 FROM tasks t JOIN nodes n ON n.id = t.node JOIN job_files f ON f.job = t.job "
                               "WHERE t.node = ? AND t.status = ? AND n.owner = ? AND n.state = ? AND f.hash = ? LIMIT 1",
                               node, integer(TaskStatus::Leased), owner, hash);
    if (!leased || *leased)
        return leased;
    for (const auto& [job, held] : inspections) {
        if (held.node != node)
            continue;
        const auto inspected = exists("SELECT 1 FROM job_files f JOIN nodes n ON n.id = ? WHERE f.job = ? AND n.owner = ? AND n.state = ? AND f.hash = ? LIMIT 1",
                                      node, job, owner, hash);
        if (!inspected || *inspected)
            return inspected;
    }
    return false;
}

Result<std::optional<Lease>> Scheduler::nextTask(const NodeCaller& caller) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    const auto isPaused = paused(*node);
    if (!isPaused)
        return std::unexpected(isPaused.error());
    if (*isPaused)
        return std::nullopt;
    const auto found = candidates(*node);
    if (!found)
        return std::unexpected(found.error());
    for (const Candidate& candidate : *found) {
        if (!candidate.accepted)
            continue;
        auto granted = lease(*node, candidate);
        if (!granted || *granted)
            return granted;
    }
    return std::nullopt;
}

std::int64_t Scheduler::leaseNumber(const std::int64_t taskId) {
    const std::scoped_lock lock(leaseNumberMutex);
    const auto found = leaseNumbers.find(taskId);
    return found == leaseNumbers.end() ? 0 : found->second;
}

Result<Scheduler::Task> Scheduler::leasedTask(const std::int64_t node, const std::int64_t taskId) {
    auto row = query("SELECT t.job, t.node, t.status, t.attempts, j.status, t.frame_start, t.frame_end, t.frame FROM tasks t JOIN jobs j ON j.id = t.job "
                     "WHERE t.id = ?",
                     taskId);
    if (!row)
        return std::unexpected(row.error());
    const auto found = row->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found || row->isNull(1) || row->integer(1) != node || row->integer(2) != integer(TaskStatus::Leased))
        return fail("lease-lost", "This node no longer holds the task.");
    if (row->integer(4) != integer(JobStatus::Rendering))
        return fail("job-stopped", "The job of this task does not render any more.");
    return Task{.id = taskId,
                .job = row->integer(0),
                .node = node,
                .status = TaskStatus::Leased,
                .attempts = static_cast<std::int32_t>(row->integer(3)),
                .jobStatus = JobStatus::Rendering,
                .frameStart = static_cast<std::int32_t>(row->integer(5)),
                .frameEnd = static_cast<std::int32_t>(row->integer(6)),
                .frame = row->isNull(7) ? std::nullopt : std::optional(static_cast<std::int32_t>(row->integer(7)))};
}

Result<void> Scheduler::heartbeat(const NodeCaller& caller, const std::int64_t taskId, const std::int32_t frame) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    const auto task = leasedTask(*node, taskId);
    if (!task)
        return std::unexpected(task.error());
    //! The node sends the frame that Blender renders now, so the frames before it in the task are done.
    const std::optional<std::int32_t> rendering =
        frame >= task->frameStart && frame <= task->frameEnd ? std::optional(frame) : task->frame;
    if (auto renewed = run("UPDATE tasks SET lease_until = ?, frame = ? WHERE id = ?", clock() + leaseSeconds, rendering, taskId); !renewed)
        return renewed;
    if (rendering != task->frame)
        announceJob(task->job);
    return {};
}

Result<void> Scheduler::finishTask(const NodeCaller& caller, const std::int64_t taskId) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    const auto task = leasedTask(*node, taskId);
    if (!task)
        return std::unexpected(task.error());
    if (auto done = run("UPDATE tasks SET status = ?, lease_until = NULL WHERE id = ?", integer(TaskStatus::Done), taskId); !done)
        return done;
    auto open = query("SELECT EXISTS (SELECT 1 FROM tasks WHERE job = ? AND status != ?)", task->job, integer(TaskStatus::Done));
    if (!open)
        return std::unexpected(open.error());
    if (auto row = open->step(); !row)
        return std::unexpected(row.error());
    if (open->integer(0) != 0) {
        announceJob(task->job);
        return {};
    }
    return pack(task->job);
}

Result<void> Scheduler::failTask(const NodeCaller& caller, const std::int64_t taskId, const std::string_view log) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    const auto task = leasedTask(*node, taskId);
    if (!task)
        return std::unexpected(task.error());
    return release(*task, log);
}

Result<void> Scheduler::release(const Task& task, const std::string_view log) {
    if (task.attempts < maxAttempts)
        return run("UPDATE tasks SET status = ?, node = NULL, lease_until = NULL, log = ? WHERE id = ?", integer(TaskStatus::Queued), log, task.id);
    if (auto failed = run("UPDATE tasks SET status = ?, lease_until = NULL, log = ? WHERE id = ?", integer(TaskStatus::Failed), log, task.id); !failed)
        return failed;
    return setJobStatus(task.job, JobStatus::Failed);
}

Result<std::optional<Inspection>> Scheduler::nextInspection(const NodeCaller& caller) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    const auto isPaused = paused(*node);
    if (!isPaused)
        return std::unexpected(isPaused.error());
    if (*isPaused)
        return std::nullopt;
    //! A node may inspect the jobs that it may render, and the jobs of its own owner come first.
    auto jobs = query("SELECT j.id, j.image_digest, j.blend_path FROM jobs j, nodes n JOIN users u ON u.name = n.owner "
                      "WHERE n.id = ?1 AND j.status = ?2 "
                      "AND NOT EXISTS (SELECT 1 FROM job_declines d WHERE d.job = j.id AND d.node = n.id) "
                      "AND (u.role = ?3 OR n.owner = j.owner OR (j.renderers = ?4 AND n.trusted = 1) "
                      "OR (j.renderers = ?5 AND EXISTS (SELECT 1 FROM job_chosen c WHERE c.job = j.id AND c.user = n.owner))) "
                      "ORDER BY n.owner = j.owner DESC, j.id",
                      *node, integer(JobStatus::Inspecting), integer(Role::Admin), integer(Renderers::Trusted), integer(Renderers::Chosen));
    if (!jobs)
        return std::unexpected(jobs.error());
    std::optional<Inspection> granted;
    while (!granted) {
        const auto row = jobs->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            return std::nullopt;
        const auto held = inspections.find(jobs->integer(0));
        if (held != inspections.end() && held->second.node != 0)
            continue;
        granted = Inspection{.jobId = jobs->integer(0),
                             .imageDigest = std::string(jobs->text(1)),
                             .files = {},
                             .blendPath = std::string(jobs->text(2)),
                             .leaseSeconds = leaseSeconds};
    }
    auto files = jobFiles(granted->jobId);
    if (!files)
        return std::unexpected(files.error());
    granted->files = std::move(*files);
    InspectionLease& lease = inspections[granted->jobId];
    lease.node = *node;
    lease.until = clock() + leaseSeconds;
    return granted;
}

Result<void> Scheduler::heldInspection(const std::int64_t node, const std::int64_t jobId) {
    const auto held = inspections.find(jobId);
    if (held == inspections.end() || held->second.node != node)
        return fail("lease-lost", "This node no longer holds the inspection.");
    auto row = query("SELECT status FROM jobs WHERE id = ?", jobId);
    if (!row)
        return std::unexpected(row.error());
    const auto found = row->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found || row->integer(0) != integer(JobStatus::Inspecting)) {
        inspections.erase(held);
        return fail("job-stopped", "The job does not wait for inspection any more.");
    }
    return {};
}

Result<void> Scheduler::inspectionHeartbeat(const NodeCaller& caller, const std::int64_t jobId) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    if (auto held = heldInspection(*node, jobId); !held)
        return held;
    inspections[jobId].until = clock() + leaseSeconds;
    return {};
}

Result<void> Scheduler::finishInspection(const NodeCaller& caller, const std::int64_t jobId, const std::string_view report) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    if (auto held = heldInspection(*node, jobId); !held)
        return held;
    const auto inspected = readReport(report);
    if (!inspected)
        return failInspection(caller, jobId, inspected.error().message);
    return endInspection(jobId, inspected->missing.empty() ? JobStatus::Waiting : JobStatus::NeedsFix, report);
}

Result<void> Scheduler::failInspection(const NodeCaller& caller, const std::int64_t jobId, const std::string_view log) {
    const auto node = callerNode(caller);
    if (!node)
        return std::unexpected(node.error());
    if (auto held = heldInspection(*node, jobId); !held)
        return held;
    std::fprintf(stderr, "Inspection of job %lld failed on node %lld:\n%.*s\n", static_cast<long long>(jobId), static_cast<long long>(*node),
                 static_cast<int>(log.size()), log.data());
    //! The owner reads the log of the last failed attempt on the job page.
    if (auto kept = run("UPDATE jobs SET inspection_log = ? WHERE id = ?", log, jobId); !kept)
        return kept;
    InspectionLease& lease = inspections[jobId];
    lease.node = 0;
    if (++lease.attempts < maxAttempts)
        return {};
    return endInspection(jobId, JobStatus::Failed, std::nullopt);
}

Result<void> Scheduler::endInspection(const std::int64_t jobId, const JobStatus status, const std::optional<std::string_view> report) {
    inspections.erase(jobId);
    const bool ends = status == JobStatus::Failed;
    if (auto updated = run("UPDATE jobs SET status = ?, report = ?, finished = CASE WHEN ? THEN ? ELSE finished END WHERE id = ? AND status = ?",
                           integer(status), report, ends, clock(), jobId, integer(JobStatus::Inspecting));
        !updated)
        return updated;
    announceJob(jobId);
    announceOffers();
    return {};
}

Result<void> Scheduler::expireInspections() {
    const std::int64_t now = clock();
    for (auto lease = inspections.begin(); lease != inspections.end();) {
        if (lease->second.node == 0 || lease->second.until >= now) {
            ++lease;
            continue;
        }
        auto row = query("SELECT status FROM jobs WHERE id = ?", lease->first);
        if (!row)
            return std::unexpected(row.error());
        const auto found = row->step();
        if (!found)
            return std::unexpected(found.error());
        if (!*found || row->integer(0) != integer(JobStatus::Inspecting)) {
            lease = inspections.erase(lease);
            continue;
        }
        lease->second.node = 0;
        ++lease;
    }
    return {};
}

Result<void> Scheduler::expireLeases() {
    if (auto expired = expireInspections(); !expired)
        return expired;
    auto expired = query("SELECT id, job, node, attempts FROM tasks WHERE status = ? AND lease_until < ?", integer(TaskStatus::Leased), clock());
    if (!expired)
        return std::unexpected(expired.error());
    std::vector<Task> tasks;
    while (true) {
        const auto row = expired->step();
        if (!row)
            return std::unexpected(row.error());
        if (!*row)
            break;
        tasks.push_back({.id = expired->integer(0),
                         .job = expired->integer(1),
                         .node = expired->integer(2),
                         .status = TaskStatus::Leased,
                         .attempts = static_cast<std::int32_t>(expired->integer(3)),
                         .jobStatus = JobStatus::Rendering});
    }
    for (const Task& task : tasks)
        if (auto released = release(task, "The lease of the node ran out."); !released)
            return released;
    return {};
}

Result<void> Scheduler::setJobStatus(const std::int64_t job, const JobStatus status) {
    const bool ends = status == JobStatus::Failed || status == JobStatus::Done;
    if (auto updated = run("UPDATE jobs SET status = ?, finished = CASE WHEN ? THEN ? ELSE finished END WHERE id = ?", integer(status), ends, clock(), job);
        !updated)
        return updated;
    announceJob(job);
    announceOffers();
    return {};
}

Result<JobSummary> Scheduler::summary(const std::int64_t jobId) {
    auto job = query("SELECT owner, name, status, report, created FROM jobs WHERE id = ?", jobId);
    if (!job)
        return std::unexpected(job.error());
    const auto found = job->step();
    if (!found)
        return std::unexpected(found.error());
    if (!*found)
        return fail("not-found", "The hub has no such job.");
    JobSummary result{.id = jobId,
                      .owner = std::string(job->text(0)),
                      .name = std::string(job->text(1)),
                      .status = static_cast<JobStatus>(job->integer(2)),
                      .framesDone = 0,
                      .framesTotal = 0,
                      .createdAt = job->integer(4)};
    if (job->isNull(3))
        return result;
    const auto inspected = renderableReport(job->text(3));
    if (!inspected)
        return std::unexpected(inspected.error());
    result.framesTotal = frameCount(inspected->frameStart, inspected->frameEnd, inspected->frameStep);
    auto done = query("SELECT COALESCE(SUM((frame_end - frame_start) / ?1 + 1), 0) FROM tasks WHERE job = ?2 AND status = ?3", inspected->frameStep, jobId,
                      integer(TaskStatus::Done));
    if (!done)
        return std::unexpected(done.error());
    if (auto row = done->step(); !row)
        return std::unexpected(row.error());
    result.framesDone = static_cast<std::int32_t>(done->integer(0));
    auto partial = query("SELECT COALESCE(SUM((frame - frame_start) / ?1), 0) FROM tasks WHERE job = ?2 AND status = ?3 AND frame IS NOT NULL",
                         inspected->frameStep, jobId, integer(TaskStatus::Leased));
    if (!partial)
        return std::unexpected(partial.error());
    if (auto row = partial->step(); !row)
        return std::unexpected(row.error());
    result.framesDone += static_cast<std::int32_t>(partial->integer(0));
    return result;
}

void Scheduler::announceJob(const std::int64_t jobId) {
    const auto job = summary(jobId);
    if (!job)
        return report(job.error());
    server.sendIf<jobChanged>(
        [owner = job->owner](const Session& session) {
            const RmlKit::Rpc::TokenOwner caller = session.owner();
            return caller.role == integer(Role::Admin) || (caller.user == owner && caller.role == integer(Role::User));
        },
        *job);
}

void Scheduler::announceOffers() {
    auto approved = query("SELECT id FROM nodes WHERE state = ?", integer(NodeState::Approved));
    if (!approved)
        return report(approved.error());
    std::vector<std::int64_t> ids;
    while (true) {
        const auto row = approved->step();
        if (!row)
            return report(row.error());
        if (!*row)
            break;
        ids.push_back(approved->integer(0));
    }
    for (const std::int64_t id : ids) {
        const auto open = openOffers(id);
        if (!open) {
            report(open.error());
            continue;
        }
        server.sendIf<offersChanged>(
            [id](const Session& session) {
                return isNode(session) && session.subject() == id;
            },
            *open);
    }
    auto owners = query("SELECT DISTINCT owner FROM nodes WHERE state = ?", integer(NodeState::Approved));
    if (!owners)
        return report(owners.error());
    std::vector<std::string> names;
    while (true) {
        const auto row = owners->step();
        if (!row)
            return report(row.error());
        if (!*row)
            break;
        names.emplace_back(owners->text(0));
    }
    for (const std::string& owner : names) {
        const auto open = ownerOffers(owner);
        if (!open) {
            report(open.error());
            continue;
        }
        server.sendIf<nodeOffersChanged>(
            [&owner](const Session& session) {
                return !isNode(session) && session.owner().user == owner;
            },
            *open);
    }
}

Result<NodeInfo> Scheduler::nodeInfo(Statement& row) {
    NodeInfo info{.id = row.integer(0),
                  .owner = std::string(row.text(1)),
                  .name = std::string(row.text(2)),
                  .gpu = std::string(row.text(3)),
                  .vramBytes = row.integer(4),
                  .capabilities = {},
                  .state = static_cast<NodeState>(row.integer(5)),
                  .trusted = row.integer(6) != 0,
                  .online = row.integer(8) >= clock() - onlineSeconds,
                  .paused = row.integer(7) != 0};
    auto capabilities = query("SELECT engine, device FROM node_capabilities WHERE node = ?", info.id);
    if (!capabilities)
        return std::unexpected(capabilities.error());
    while (true) {
        const auto found = capabilities->step();
        if (!found)
            return std::unexpected(found.error());
        if (!*found)
            break;
        info.capabilities.push_back({.engine = static_cast<Engine>(capabilities->integer(0)), .device = static_cast<Device>(capabilities->integer(1))});
    }
    return info;
}

Result<std::vector<NodeInfo>> Scheduler::nodes(const AdminCaller&) {
    return allNodes();
}

Result<std::vector<NodeInfo>> Scheduler::allNodes() {
    auto rows = query("SELECT id, owner, name, gpu, vram, state, trusted, paused, last_seen FROM nodes ORDER BY id");
    if (!rows)
        return std::unexpected(rows.error());
    std::vector<NodeInfo> all;
    while (true) {
        const auto found = rows->step();
        if (!found)
            return std::unexpected(found.error());
        if (!*found)
            break;
        auto info = nodeInfo(*rows);
        if (!info)
            return std::unexpected(info.error());
        all.push_back(std::move(*info));
    }
    return all;
}

void Scheduler::announceNodes() {
    const auto all = allNodes();
    if (!all)
        return report(all.error());
    server.sendIf<nodesChanged>(
        [](const Session& receiver) {
            return receiver.role<Role>() == Role::Admin;
        },
        *all);
}

Result<void> Scheduler::setNodeState(const AdminCaller&, const std::int64_t id, const NodeState state) {
    if (auto updated = run("UPDATE nodes SET state = ? WHERE id = ?", integer(state), id); !updated)
        return updated;
    if (database.changes() == 0)
        return fail("not-found", "The hub has no such node.");
    announceNodes();
    announceOffers();
    if (state != NodeState::Approved)
        return {};
    auto owner = query("SELECT owner FROM nodes WHERE id = ?", id);
    if (!owner)
        return std::unexpected(owner.error());
    const auto found = owner->step();
    if (!found)
        return std::unexpected(found.error());
    if (*found)
        server.sendTo<nodeApproved>(std::string(owner->text(0)), id);
    return {};
}

Result<void> Scheduler::setNodeTrusted(const AdminCaller&, const std::int64_t id, const bool trusted) {
    if (auto updated = run("UPDATE nodes SET trusted = ? WHERE id = ?", trusted, id); !updated)
        return updated;
    if (database.changes() == 0)
        return fail("not-found", "The hub has no such node.");
    announceNodes();
    announceOffers();
    return {};
}

}
