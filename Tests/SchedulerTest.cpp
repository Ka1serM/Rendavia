#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <doctest/doctest.h>
#include <monocypher.h>

#include "Hub/Scheduler/Scheduler.h"
#include "Shared/ApiJson.h"

using namespace Rendavia;
using Rendavia::Hub::AdminCaller;
using Rendavia::Hub::Database;
using Rendavia::Hub::NodeCaller;
using Rendavia::Hub::PersonCaller;
using Rendavia::Hub::Scheduler;
using RmlKit::Rpc::authorize;
using RmlKit::Rpc::Server;
using RmlKit::Rpc::Session;

namespace {

template <typename Value>
void ensure(const Value& value) {
    const bool ok = static_cast<bool>(value);
    CHECK(ok);
    if (!ok)
        std::abort();
}

template <std::size_t Size>
std::string hex(const std::array<std::uint8_t, Size>& bytes) {
    std::string text;
    for (const std::uint8_t byte : bytes) {
        std::array<char, 3> digits{};
        std::snprintf(digits.data(), digits.size(), "%02x", byte);
        text += digits.data();
    }
    return text;
}

struct Keys {
    std::array<std::uint8_t, 64> secret{};
    std::array<std::uint8_t, 32> publicKey{};

    explicit Keys(const std::uint8_t seedByte) {
        std::array<std::uint8_t, 32> seed{};
        seed.fill(seedByte);
        crypto_eddsa_key_pair(secret.data(), publicKey.data(), seed.data());
    }

    std::string sign(const std::string& message) const {
        std::array<std::uint8_t, 64> signature{};
        crypto_eddsa_sign(signature.data(), secret.data(), reinterpret_cast<const std::uint8_t*>(message.data()), message.size());
        return hex(signature);
    }
};

struct Node {
    std::int64_t id = 0;
    std::unique_ptr<Session> session;

    NodeCaller caller() const { return *authorize<NodeCaller>(*session); }
};

struct Fixture {
    Database database;
    Server server;
    std::int64_t now = 1000;
    Scheduler scheduler{database, server, [this] {
                            return now;
                        }};
    std::vector<std::int64_t> packed;
    std::unique_ptr<Session> adminSession;

    Fixture() {
        ensure(database.open(":memory:"));
        ensure(database.execute("INSERT INTO users VALUES ('ada', 'h', 1, 0, 0), ('bob', 'h', 0, 0, 0), ('cid', 'h', 0, 0, 0), ('eve', 'h', 0, 0, 0);"
                                "INSERT INTO blobs VALUES ('h1', 10, 1)"));
        scheduler.onPacking([this](std::int64_t job) {
            packed.push_back(job);
        });
        adminSession = person("ada");
    }

    std::unique_ptr<Session> person(const std::string& name) {
        auto session = std::make_unique<Session>(server, std::weak_ptr<hv::WebSocketChannel>{});
        session->login(name, name == "ada" ? Role::Admin : Role::User);
        return session;
    }

    AdminCaller admin() const { return *authorize<AdminCaller>(*adminSession); }

    std::int64_t registerNode(const std::string& owner, const Keys& keys) {
        const auto session = person(owner);
        const auto id = scheduler.registerNode(*authorize<PersonCaller>(*session), owner + "-pc", hex(keys.publicKey), "RTX", 24);
        ensure(id);
        return *id;
    }

    Node node(const std::string& owner, const std::uint8_t seed, const std::vector<Capability>& capabilities = {{Engine::Cycles, Device::Optix}}) {
        const Keys keys(seed);
        Node result{.id = registerNode(owner, keys), .session = std::make_unique<Session>(server, std::weak_ptr<hv::WebSocketChannel>{})};
        ensure(scheduler.setNodeState(admin(), result.id, NodeState::Approved));
        const auto challenge = scheduler.nodeChallenge(result.id);
        ensure(challenge);
        ensure(scheduler.nodeLogIn(*result.session, result.id, keys.sign(*challenge)));
        ensure(scheduler.reportCapabilities(result.caller(), capabilities));
        ensure(scheduler.setPaused(result.caller(), false));
        return result;
    }

    std::int64_t job(const std::string& owner, Renderers renderers, const InspectReport& report) {
        auto statement = database.prepare("INSERT INTO jobs (owner, name, status, blend_path, image_digest, renderers, report, created) "
                                          "VALUES (?, 'scene', ?, 'a.blend', 'sha256:x', ?, ?, 1)");
        ensure(statement);
        std::string json;
        ensure(!glz::write_json(report, json));
        ensure(statement->bind(std::string_view(owner), static_cast<int>(JobStatus::Waiting), static_cast<int>(renderers), std::string_view(json)));
        ensure(statement->run());
        const std::int64_t id = database.lastInsertId();
        auto file = database.prepare("INSERT INTO job_files VALUES (?, 'a.blend', 'h1', 0)");
        ensure(file);
        ensure(file->bind(id));
        ensure(file->run());
        return id;
    }

    std::int64_t inspecting(const std::string& owner, Renderers renderers) {
        const std::int64_t id = job(owner, renderers, {});
        ensure(database.execute("UPDATE jobs SET status = " + std::to_string(static_cast<int>(JobStatus::Inspecting)) +
                                ", report = NULL WHERE id = " + std::to_string(id)));
        return id;
    }

    std::int64_t integer(const std::string& sql) {
        auto statement = database.prepare(sql);
        ensure(statement);
        ensure(statement->step());
        return statement->integer(0);
    }

    std::vector<std::pair<std::int64_t, std::int64_t>> ranges(std::int64_t job) {
        auto statement = database.prepare("SELECT frame_start, frame_end FROM tasks WHERE job = ? ORDER BY id");
        ensure(statement);
        ensure(statement->bind(job));
        std::vector<std::pair<std::int64_t, std::int64_t>> found;
        while (*statement->step())
            found.emplace_back(statement->integer(0), statement->integer(1));
        return found;
    }

    JobStatus status(std::int64_t job) { return static_cast<JobStatus>(integer("SELECT status FROM jobs WHERE id = " + std::to_string(job))); }

    std::vector<std::int64_t> offerIds(const Node& node) {
        const auto found = scheduler.offers(node.caller());
        ensure(found);
        std::vector<std::int64_t> ids;
        for (const Offer& offer : *found)
            ids.push_back(offer.jobId);
        return ids;
    }
};

InspectReport frames(std::int32_t start, std::int32_t end, std::int32_t step = 1, bool video = false) {
    return {.blendPath = "a.blend", .engine = Engine::Cycles, .frameStart = start, .frameEnd = end, .frameStep = step, .video = video};
}

}

TEST_CASE("a node registers once per key and starts pending") {
    Fixture hub;
    const Keys keys(1);
    const std::int64_t id = hub.registerNode("bob", keys);
    CHECK(hub.registerNode("bob", keys) == id);
    CHECK(hub.integer("SELECT state FROM nodes") == static_cast<int>(NodeState::Pending));
    const auto cid = hub.person("cid");
    CHECK(hub.scheduler.registerNode(*authorize<PersonCaller>(*cid), "x", hex(keys.publicKey), "", 0).error().code == "key-taken");
    CHECK(hub.scheduler.registerNode(*authorize<PersonCaller>(*cid), "x", "ABC", "", 0).error().code == "bad-request");
}

TEST_CASE("a node logs in with a signed single-use challenge") {
    Fixture hub;
    const Keys keys(1);
    const std::int64_t id = hub.registerNode("bob", keys);
    Session session(hub.server, {});

    auto challenge = hub.scheduler.nodeChallenge(id);
    CHECK(hub.scheduler.nodeLogIn(session, id, keys.sign(*challenge)).error().code == "node-not-approved");
    ensure(hub.scheduler.setNodeState(hub.admin(), id, NodeState::Approved));

    challenge = hub.scheduler.nodeChallenge(id);
    CHECK(hub.scheduler.nodeLogIn(session, id, Keys(2).sign(*challenge)).error().code == "bad-signature");
    CHECK(hub.scheduler.nodeLogIn(session, id, keys.sign(*challenge)).error().code == "challenge-expired");

    challenge = hub.scheduler.nodeChallenge(id);
    hub.now += Scheduler::challengeSeconds + 1;
    CHECK(hub.scheduler.nodeLogIn(session, id, keys.sign(*challenge)).error().code == "challenge-expired");

    challenge = hub.scheduler.nodeChallenge(id);
    ensure(hub.scheduler.nodeLogIn(session, id, keys.sign(*challenge)));
    CHECK(session.user() == "bob");
    CHECK(session.role<Role>() == Role::Node);
    CHECK(session.subject() == id);
    CHECK(hub.scheduler.nodeChallenge(99).error().code == "not-found");

    const Keys eveKeys(3);
    const std::int64_t eve = hub.registerNode("eve", eveKeys);
    ensure(hub.scheduler.setNodeState(hub.admin(), eve, NodeState::Approved));
    ensure(hub.database.execute("UPDATE users SET disabled = 1 WHERE name = 'eve'"));
    challenge = hub.scheduler.nodeChallenge(eve);
    CHECK(hub.scheduler.nodeLogIn(session, eve, eveKeys.sign(*challenge)).error().code == "unauthorized");
}

TEST_CASE("node methods need a signed node login of an approved node") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    Session resumed(hub.server, {});
    resumed.login("bob", Role::Node);
    CHECK(hub.scheduler.offers(*authorize<NodeCaller>(resumed)).error().code == "unauthorized");
    ensure(hub.scheduler.setNodeState(hub.admin(), node.id, NodeState::Disabled));
    CHECK(hub.scheduler.offers(node.caller()).error().code == "node-not-approved");
    CHECK(hub.scheduler.setNodeState(hub.admin(), 99, NodeState::Approved).error().code == "not-found");
}

TEST_CASE("offers follow the renderers of the job") {
    Fixture hub;
    const Node admin = hub.node("ada", 1);
    const Node own = hub.node("bob", 2);
    const Node other = hub.node("cid", 3);
    const std::int64_t adminOnly = hub.job("bob", Renderers::AdminOnly, frames(1, 10));
    const std::int64_t trusted = hub.job("bob", Renderers::Trusted, frames(1, 10));
    const std::int64_t chosen = hub.job("bob", Renderers::Chosen, frames(1, 10));

    CHECK(hub.offerIds(admin) == std::vector{adminOnly, trusted, chosen});
    CHECK(hub.offerIds(own).empty());
    CHECK(hub.offerIds(other).empty());

    ensure(hub.scheduler.setNodeTrusted(hub.admin(), other.id, true));
    CHECK(hub.offerIds(other) == std::vector{trusted});
    ensure(hub.database.execute("INSERT INTO job_chosen VALUES (" + std::to_string(chosen) + ", 'cid')"));
    CHECK(hub.offerIds(other) == std::vector{trusted, chosen});
}

TEST_CASE("offers need a capability for the engine and leases use the best device") {
    Fixture hub;
    const Node eevee = hub.node("bob", 1, {{Engine::Eevee, Device::Optix}});
    const Node cycles = hub.node("bob", 2, {{Engine::Cycles, Device::Cpu}, {Engine::Cycles, Device::Cuda}});
    const std::int64_t job = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    CHECK(hub.offerIds(eevee).empty());
    CHECK(hub.scheduler.acceptJob(eevee.caller(), job).error().code == "not-offered");
    ensure(hub.scheduler.acceptJob(cycles.caller(), job));
    const auto lease = hub.scheduler.nextTask(cycles.caller());
    ensure(lease);
    ensure(*lease);
    CHECK((*lease)->device == Device::Cuda);
    CHECK((*lease)->imageDigest == "sha256:x");
    CHECK((*lease)->files.size() == 1);
    CHECK((*lease)->files[0].size == 10);
}

TEST_CASE("a node takes the jobs of its owner without an offer") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    const std::int64_t job = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    CHECK(hub.offerIds(node).empty());
    const auto lease = hub.scheduler.nextTask(node.caller());
    ensure(lease);
    ensure(*lease);
    CHECK((*lease)->jobId == job);
}

TEST_CASE("the owner of a node answers its offers from a person session") {
    Fixture hub;
    const Node node = hub.node("ada", 1);
    const std::int64_t first = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    const std::int64_t second = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    const auto ada = hub.person("ada");
    const auto bob = hub.person("bob");
    const PersonCaller owner = *authorize<PersonCaller>(*ada);
    const PersonCaller other = *authorize<PersonCaller>(*bob);

    const auto offered = hub.scheduler.nodeOffers(owner);
    ensure(offered);
    CHECK(offered->size() == 2);
    if (offered->size() != 2)
        return;
    CHECK((*offered)[0].nodeId == node.id);
    CHECK((*offered)[0].nodeName == "ada-pc");
    CHECK((*offered)[0].offer.jobId == first);
    CHECK(hub.scheduler.nodeOffers(other)->empty());

    CHECK(hub.scheduler.acceptJobOn(other, node.id, first).error().code == "not-found");
    ensure(hub.scheduler.acceptJobOn(owner, node.id, first));
    ensure(hub.scheduler.declineJobOn(owner, node.id, second));
    CHECK(hub.scheduler.nodeOffers(owner)->empty());
    const auto lease = hub.scheduler.nextTask(node.caller());
    ensure(lease);
    ensure(*lease);
    CHECK((*lease)->jobId == first);
}

TEST_CASE("accept and decline change the offers and the leases") {
    Fixture hub;
    const Node node = hub.node("ada", 1);
    const std::int64_t first = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    const std::int64_t second = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    CHECK(*hub.scheduler.nextTask(node.caller()) == std::nullopt);

    ensure(hub.scheduler.declineJob(node.caller(), first));
    CHECK(hub.offerIds(node) == std::vector{second});
    CHECK(hub.scheduler.acceptJob(node.caller(), first).error().code == "not-offered");
    ensure(hub.scheduler.acceptJob(node.caller(), second));
    CHECK(hub.offerIds(node).empty());

    ensure(hub.scheduler.setPaused(node.caller(), true));
    CHECK(*hub.scheduler.nextTask(node.caller()) == std::nullopt);
    ensure(hub.scheduler.setPaused(node.caller(), false));
    const auto lease = hub.scheduler.nextTask(node.caller());
    ensure(*lease);
    CHECK((*lease)->jobId == second);
    CHECK(hub.scheduler.declineJob(node.caller(), 99).error().code == "not-found");

    const std::int64_t number = hub.scheduler.leaseNumber((*lease)->taskId);
    CHECK(number > 0);
    CHECK(hub.scheduler.leaseNumber(999) == 0);
    ensure(hub.scheduler.failTask(node.caller(), (*lease)->taskId, "crash"));
    const auto again = hub.scheduler.nextTask(node.caller());
    ensure(*again);
    CHECK((*again)->taskId == (*lease)->taskId);
    CHECK(hub.scheduler.leaseNumber((*again)->taskId) > number);
}

TEST_CASE("an image sequence splits into chunks of frames per approved node, at most 25") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    static_cast<void>(hub.node("bob", 2));
    const std::int64_t hundred = hub.job("bob", Renderers::AdminOnly, frames(1, 100));
    const std::int64_t seven = hub.job("bob", Renderers::AdminOnly, frames(1, 7));
    const std::int64_t stepped = hub.job("bob", Renderers::AdminOnly, frames(1, 9, 2));
    const std::int64_t single = hub.job("bob", Renderers::AdminOnly, frames(5, 5));
    const std::int64_t video = hub.job("bob", Renderers::AdminOnly, frames(1, 100, 1, true));
    for (const std::int64_t job : {hundred, seven, stepped, single, video}) {
        ensure(hub.scheduler.acceptJob(node.caller(), job));
        ensure(*hub.scheduler.nextTask(node.caller()));
        hub.now += 1;
        ensure(hub.scheduler.declineJob(node.caller(), job));
    }
    using Ranges = std::vector<std::pair<std::int64_t, std::int64_t>>;
    CHECK(hub.ranges(hundred) == Ranges{{1, 25}, {26, 50}, {51, 75}, {76, 100}});
    CHECK(hub.ranges(seven) == Ranges{{1, 3}, {4, 6}, {7, 7}});
    CHECK(hub.ranges(stepped) == Ranges{{1, 3}, {5, 7}, {9, 9}});
    CHECK(hub.ranges(single) == Ranges{{5, 5}});
    CHECK(hub.ranges(video) == Ranges{{1, 100}});
}

TEST_CASE("a job renders, then packs when every task is done") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    const Node other = hub.node("ada", 2);
    const std::int64_t job = hub.job("bob", Renderers::AdminOnly, frames(1, 2));
    ensure(hub.scheduler.acceptJob(node.caller(), job));
    const auto first = *hub.scheduler.nextTask(node.caller());
    ensure(first);
    CHECK(hub.status(job) == JobStatus::Rendering);
    const auto second = *hub.scheduler.nextTask(node.caller());
    ensure(second);
    CHECK(*hub.scheduler.nextTask(node.caller()) == std::nullopt);

    CHECK(hub.scheduler.finishTask(other.caller(), first->taskId).error().code == "lease-lost");
    ensure(hub.scheduler.finishTask(node.caller(), first->taskId));
    CHECK(hub.scheduler.summary(job)->framesDone == 1);
    CHECK(hub.scheduler.finishTask(node.caller(), first->taskId).error().code == "lease-lost");
    CHECK(hub.packed.empty());
    ensure(hub.scheduler.finishTask(node.caller(), second->taskId));
    CHECK(hub.status(job) == JobStatus::Packing);
    CHECK(hub.packed == std::vector{job});
    const auto summary = hub.scheduler.summary(job);
    CHECK(summary->framesDone == 2);
    CHECK(summary->framesTotal == 2);
}

TEST_CASE("a heartbeat with the rendering frame counts the frames before it as done") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    const std::int64_t job = hub.job("bob", Renderers::AdminOnly, frames(1, 10));
    const auto lease = *hub.scheduler.nextTask(node.caller());
    ensure(lease);
    CHECK(lease->frameEnd == 10);
    CHECK(hub.scheduler.summary(job)->framesDone == 0);
    ensure(hub.scheduler.heartbeat(node.caller(), lease->taskId, 4));
    CHECK(hub.scheduler.summary(job)->framesDone == 3);
    ensure(hub.scheduler.heartbeat(node.caller(), lease->taskId, 99));
    CHECK(hub.scheduler.summary(job)->framesDone == 3);
    ensure(hub.scheduler.finishTask(node.caller(), lease->taskId));
    CHECK(hub.scheduler.summary(job)->framesDone == 10);
}

TEST_CASE("a heartbeat keeps the lease and an expired lease goes back to the queue") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    const std::int64_t job = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    ensure(hub.scheduler.acceptJob(node.caller(), job));
    const auto lease = *hub.scheduler.nextTask(node.caller());
    ensure(lease);

    hub.now += Scheduler::leaseSeconds - 1;
    ensure(hub.scheduler.heartbeat(node.caller(), lease->taskId, 1));
    hub.now += Scheduler::leaseSeconds - 1;
    ensure(hub.scheduler.expireLeases());
    CHECK(hub.integer("SELECT status FROM tasks") == static_cast<int>(TaskStatus::Leased));

    hub.now += 2;
    ensure(hub.scheduler.expireLeases());
    CHECK(hub.integer("SELECT status FROM tasks") == static_cast<int>(TaskStatus::Queued));
    CHECK(hub.integer("SELECT node IS NULL FROM tasks") == 1);
    CHECK(hub.scheduler.heartbeat(node.caller(), lease->taskId, 1).error().code == "lease-lost");
}

TEST_CASE("a task fails the job after three attempts") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    const std::int64_t job = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    ensure(hub.scheduler.acceptJob(node.caller(), job));
    for (int attempt = 1; attempt < Scheduler::maxAttempts; ++attempt) {
        const auto lease = *hub.scheduler.nextTask(node.caller());
        ensure(lease);
        ensure(hub.scheduler.failTask(node.caller(), lease->taskId, "crash"));
        CHECK(hub.status(job) == JobStatus::Rendering);
    }
    ensure(*hub.scheduler.nextTask(node.caller()));
    hub.now += Scheduler::leaseSeconds + 1;
    ensure(hub.scheduler.expireLeases());
    CHECK(hub.integer("SELECT status FROM tasks") == static_cast<int>(TaskStatus::Failed));
    CHECK(hub.integer("SELECT attempts FROM tasks") == Scheduler::maxAttempts);
    CHECK(hub.status(job) == JobStatus::Failed);
    CHECK(*hub.scheduler.nextTask(node.caller()) == std::nullopt);
}

TEST_CASE("a cancelled job stops its leases") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    const std::int64_t job = hub.job("bob", Renderers::AdminOnly, frames(1, 1));
    ensure(hub.scheduler.acceptJob(node.caller(), job));
    const auto lease = *hub.scheduler.nextTask(node.caller());
    ensure(lease);
    ensure(hub.database.execute("UPDATE jobs SET status = " + std::to_string(static_cast<int>(JobStatus::Cancelled))));
    CHECK(hub.scheduler.heartbeat(node.caller(), lease->taskId, 1).error().code == "job-stopped");
}

TEST_CASE("the admin sees each node with its capabilities and whether it is online") {
    Fixture hub;
    const Node node = hub.node("bob", 1);
    auto all = hub.scheduler.nodes(hub.admin());
    ensure(all);
    ensure(all->size() == 1);
    CHECK((*all)[0].online);
    CHECK((*all)[0].capabilities.size() == 1);
    CHECK((*all)[0].state == NodeState::Approved);
    hub.now += Scheduler::onlineSeconds + 1;
    CHECK_FALSE((*hub.scheduler.nodes(hub.admin()))[0].online);
}

TEST_CASE("a node inspects the jobs it may render, the jobs of its owner first") {
    Fixture hub;
    const Node bob = hub.node("bob", 1);
    const Node cid = hub.node("cid", 2);
    const std::int64_t cidJob = hub.inspecting("cid", Renderers::AdminOnly);
    const std::int64_t bobJob = hub.inspecting("bob", Renderers::AdminOnly);

    auto granted = hub.scheduler.nextInspection(bob.caller());
    ensure(granted);
    CHECK(granted->has_value());
    CHECK((*granted)->jobId == bobJob);
    CHECK((*granted)->files.size() == 1);
    CHECK(!*hub.scheduler.nextInspection(bob.caller()));

    granted = hub.scheduler.nextInspection(cid.caller());
    ensure(granted);
    CHECK((*granted)->jobId == cidJob);

    ensure(hub.scheduler.setPaused(bob.caller(), true));
    CHECK(!*hub.scheduler.nextInspection(bob.caller()));
}

TEST_CASE("an inspection report makes the job wait or need a fix") {
    Fixture hub;
    const Node bob = hub.node("bob", 1);
    const Node cid = hub.node("cid", 2);
    const Node ada = hub.node("ada", 3);
    const std::int64_t first = hub.inspecting("bob", Renderers::AdminOnly);
    const std::int64_t second = hub.inspecting("bob", Renderers::AdminOnly);
    ensure(hub.scheduler.nextInspection(bob.caller()));

    const std::string clean = R"({"blendPath":"a.blend","engine":"Cycles","frameStart":1,"frameEnd":2,"frameStep":1,"width":8,"height":8,"outputFormat":"PNG","video":false,"missing":[]})";
    CHECK(hub.scheduler.finishInspection(cid.caller(), first, clean).error().code == "lease-lost");
    ensure(hub.scheduler.finishInspection(bob.caller(), first, clean));
    CHECK(hub.status(first) == JobStatus::Waiting);
    CHECK(hub.offerIds(ada) == std::vector<std::int64_t>{first});

    ensure(hub.scheduler.nextInspection(bob.caller()));
    const std::string missing = R"({"blendPath":"a.blend","engine":"Cycles","frameStart":1,"frameEnd":2,"frameStep":1,"width":8,"height":8,"outputFormat":"PNG","video":false,"missing":[{"path":"x.vdb","absolute":false,"outsideProject":false}]})";
    ensure(hub.scheduler.finishInspection(bob.caller(), second, missing));
    CHECK(hub.status(second) == JobStatus::NeedsFix);
}

TEST_CASE("an inspection fails the job after three attempts and an expired lease frees it") {
    Fixture hub;
    const Node bob = hub.node("bob", 1);
    const std::int64_t id = hub.inspecting("bob", Renderers::AdminOnly);

    ensure(hub.scheduler.nextInspection(bob.caller()));
    hub.now += Scheduler::leaseSeconds - 1;
    ensure(hub.scheduler.inspectionHeartbeat(bob.caller(), id));
    hub.now += Scheduler::leaseSeconds - 1;
    ensure(hub.scheduler.expireLeases());
    CHECK(!*hub.scheduler.nextInspection(bob.caller()));
    hub.now += 2;
    ensure(hub.scheduler.expireLeases());
    CHECK(hub.scheduler.inspectionHeartbeat(bob.caller(), id).error().code == "lease-lost");

    for (int attempt = 0; attempt < Scheduler::maxAttempts; ++attempt) {
        const auto granted = hub.scheduler.nextInspection(bob.caller());
        ensure(granted);
        CHECK(granted->has_value());
        CHECK(hub.status(id) == JobStatus::Inspecting);
        ensure(hub.scheduler.failInspection(bob.caller(), id, "no report"));
    }
    CHECK(hub.status(id) == JobStatus::Failed);
    CHECK(hub.integer("SELECT count(*) FROM jobs WHERE inspection_log = 'no report' AND id = " + std::to_string(id)) == 1);
    CHECK(!*hub.scheduler.nextInspection(bob.caller()));
}

TEST_CASE("an invalid report counts as a failed inspection") {
    Fixture hub;
    const Node bob = hub.node("bob", 1);
    const std::int64_t id = hub.inspecting("bob", Renderers::AdminOnly);
    ensure(hub.scheduler.nextInspection(bob.caller()));
    ensure(hub.scheduler.finishInspection(bob.caller(), id, R"({"extra":1})"));
    CHECK(hub.status(id) == JobStatus::Inspecting);
    CHECK(hub.scheduler.nextInspection(bob.caller())->has_value());
}
