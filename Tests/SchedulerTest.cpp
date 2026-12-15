#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <doctest/doctest.h>
#include <monocypher.h>

#include "Server/Scheduler/Scheduler.h"
#include "Shared/ApiJson.h"

using namespace Rendavia;
using Rendavia::Server::AdminCaller;
using Rendavia::Server::Database;
using Rendavia::Server::NodeCaller;
using Rendavia::Server::PersonCaller;
using Rendavia::Server::Scheduler;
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
    std::uint8_t seed = 0;
    std::unique_ptr<Session> session;

    NodeCaller caller() const { return *authorize<NodeCaller>(*session); }
};

struct Fixture {
    Database database;
    RmlKit::Rpc::Server server;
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
        Node result{.id = registerNode(owner, keys), .seed = seed, .session = nullptr};
        ensure(scheduler.setNodeState(admin(), result.id, NodeState::Approved));
        connect(result);
        ensure(scheduler.reportCapabilities(result.caller(), capabilities));
        ensure(scheduler.setPaused(result.caller(), false));
        return result;
    }

    void connect(Node& node) {
        node.session = std::make_unique<Session>(server, std::weak_ptr<hv::WebSocketChannel>{});
        const auto challenge = scheduler.nodeChallenge(node.id);
        ensure(challenge);
        ensure(scheduler.nodeLogIn(*node.session, node.id, Keys(node.seed).sign(*challenge)));
    }

    std::int64_t job(const std::string& owner, Renderers renderers, const InspectReport& report) {
        auto statement = database.prepare("INSERT INTO jobs (owner, name, status, blend_path, renderers, report, created) "
                                          "VALUES (?, 'scene', ?, 'a.blend', ?, ?, 1)");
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
        ensure(database.execute("UPDATE jobs SET status = " + std::to_string(static_cast<int>(JobStatus::Inspecting))
                                + ", report = NULL WHERE id = " + std::to_string(id)));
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
    Fixture fixture;
    const Keys keys(1);
    const std::int64_t id = fixture.registerNode("bob", keys);
    CHECK(fixture.registerNode("bob", keys) == id);
    CHECK(fixture.integer("SELECT state FROM nodes") == static_cast<int>(NodeState::Pending));
    const auto cid = fixture.person("cid");
    CHECK(fixture.scheduler.registerNode(*authorize<PersonCaller>(*cid), "x", hex(keys.publicKey), "", 0).error().code == "key-taken");
    CHECK(fixture.scheduler.registerNode(*authorize<PersonCaller>(*cid), "x", "ABC", "", 0).error().code == "bad-request");
}

TEST_CASE("a node that registers again with another GPU keeps its approval and shows the new GPU") {
    Fixture fixture;
    const Keys keys(1);
    const std::int64_t id = fixture.registerNode("bob", keys);
    ensure(fixture.scheduler.setNodeState(fixture.admin(), id, NodeState::Approved));
    const auto bob = fixture.person("bob");
    CHECK(fixture.scheduler.registerNode(*authorize<PersonCaller>(*bob), "bob-pc", hex(keys.publicKey), "RTX 4090", 25757220864) == id);
    const auto all = fixture.scheduler.nodes(fixture.admin());
    CHECK((all && all->size() == 1));
    if (!all || all->size() != 1)
        return;
    CHECK(all->front().gpu == "RTX 4090");
    CHECK(all->front().vramBytes == 25757220864);
    CHECK(all->front().state == NodeState::Approved);
}

TEST_CASE("a node logs in with a signed single-use challenge") {
    Fixture fixture;
    const Keys keys(1);
    const std::int64_t id = fixture.registerNode("bob", keys);
    Session session(fixture.server, {});

    auto challenge = fixture.scheduler.nodeChallenge(id);
    CHECK(fixture.scheduler.nodeLogIn(session, id, keys.sign(*challenge)).error().code == "node-not-approved");
    ensure(fixture.scheduler.setNodeState(fixture.admin(), id, NodeState::Approved));

    challenge = fixture.scheduler.nodeChallenge(id);
    CHECK(fixture.scheduler.nodeLogIn(session, id, Keys(2).sign(*challenge)).error().code == "bad-signature");
    CHECK(fixture.scheduler.nodeLogIn(session, id, keys.sign(*challenge)).error().code == "challenge-expired");

    challenge = fixture.scheduler.nodeChallenge(id);
    fixture.now += Scheduler::challengeSeconds + 1;
    CHECK(fixture.scheduler.nodeLogIn(session, id, keys.sign(*challenge)).error().code == "challenge-expired");

    challenge = fixture.scheduler.nodeChallenge(id);
    ensure(fixture.scheduler.nodeLogIn(session, id, keys.sign(*challenge)));
    CHECK(session.user() == "bob");
    CHECK(session.role<Role>() == Role::Node);
    CHECK(session.subject() == id);
    CHECK(fixture.scheduler.nodeChallenge(99).error().code == "not-found");

    const Keys eveKeys(3);
    const std::int64_t eve = fixture.registerNode("eve", eveKeys);
    ensure(fixture.scheduler.setNodeState(fixture.admin(), eve, NodeState::Approved));
    ensure(fixture.database.execute("UPDATE users SET disabled = 1 WHERE name = 'eve'"));
    challenge = fixture.scheduler.nodeChallenge(eve);
    CHECK(fixture.scheduler.nodeLogIn(session, eve, eveKeys.sign(*challenge)).error().code == "unauthorized");
}

TEST_CASE("node methods need a signed node login of an approved node") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    Session resumed(fixture.server, {});
    resumed.login("bob", Role::Node);
    CHECK(fixture.scheduler.offers(*authorize<NodeCaller>(resumed)).error().code == "unauthorized");
    ensure(fixture.scheduler.setNodeState(fixture.admin(), node.id, NodeState::Disabled));
    CHECK(fixture.scheduler.offers(node.caller()).error().code == "node-not-approved");
    CHECK(fixture.scheduler.setNodeState(fixture.admin(), 99, NodeState::Approved).error().code == "not-found");
}

TEST_CASE("offers follow the renderers of the job") {
    Fixture fixture;
    const Node admin = fixture.node("ada", 1);
    const Node own = fixture.node("bob", 2);
    const Node other = fixture.node("cid", 3);
    const std::int64_t adminOnly = fixture.job("bob", Renderers::AdminOnly, frames(1, 10));
    const std::int64_t trusted = fixture.job("bob", Renderers::Trusted, frames(1, 10));
    const std::int64_t chosen = fixture.job("bob", Renderers::Chosen, frames(1, 10));

    CHECK(fixture.offerIds(admin) == std::vector{adminOnly, trusted, chosen});
    CHECK(fixture.offerIds(own).empty());
    CHECK(fixture.offerIds(other).empty());

    ensure(fixture.scheduler.setNodeTrusted(fixture.admin(), other.id, true));
    CHECK(fixture.offerIds(other) == std::vector{trusted});
    ensure(fixture.database.execute("INSERT INTO job_chosen VALUES (" + std::to_string(chosen) + ", 'cid')"));
    CHECK(fixture.offerIds(other) == std::vector{trusted, chosen});
}

TEST_CASE("a job for one node goes only to that node, once its owner accepts, and the node shows as busy") {
    Fixture fixture;
    const Node chosen = fixture.node("cid", 1);
    const Node admin = fixture.node("ada", 2);
    const std::int64_t job = fixture.job("bob", Renderers::Trusted, frames(1, 1));
    ensure(fixture.database.execute("UPDATE jobs SET node = " + std::to_string(chosen.id)));

    CHECK(fixture.offerIds(admin).empty());
    CHECK(fixture.offerIds(chosen) == std::vector{job});
    CHECK(!*fixture.scheduler.nextTask(chosen.caller()));
    ensure(fixture.scheduler.acceptJob(chosen.caller(), job));
    const auto lease = fixture.scheduler.nextTask(chosen.caller());
    ensure(lease);
    ensure(*lease);
    CHECK((*lease)->jobId == job);

    const auto bob = fixture.person("bob");
    const auto available = fixture.scheduler.availableNodes(*authorize<PersonCaller>(*bob));
    ensure(available);
    ensure(available->size() == 1);
    CHECK((*available)[0].id == admin.id);
    ensure(fixture.scheduler.setNodeTrusted(fixture.admin(), chosen.id, true));
    const auto trusted = fixture.scheduler.availableNodes(*authorize<PersonCaller>(*bob));
    ensure(trusted);
    ensure(trusted->size() == 2);
    CHECK((*trusted)[0].id == chosen.id);
    CHECK((*trusted)[0].busy);
    CHECK_FALSE((*trusted)[1].busy);
    ensure(fixture.scheduler.finishTask(chosen.caller(), (*lease)->taskId));
    CHECK_FALSE((*fixture.scheduler.availableNodes(*authorize<PersonCaller>(*bob)))[0].busy);
}

TEST_CASE("offers need a capability for the engine and leases use the best device") {
    Fixture fixture;
    const Node eevee = fixture.node("bob", 1, {{Engine::Eevee, Device::Optix}});
    const Node cycles = fixture.node("bob", 2, {{Engine::Cycles, Device::Cpu}, {Engine::Cycles, Device::Cuda}});
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    CHECK(fixture.offerIds(eevee).empty());
    CHECK(fixture.scheduler.acceptJob(eevee.caller(), job).error().code == "not-offered");
    ensure(fixture.scheduler.acceptJob(cycles.caller(), job));
    const auto lease = fixture.scheduler.nextTask(cycles.caller());
    ensure(lease);
    ensure(*lease);
    CHECK((*lease)->device == Device::Cuda);
    CHECK((*lease)->files.size() == 1);
    CHECK((*lease)->files[0].size == 10);
}

TEST_CASE("a node takes the jobs of its owner without an offer") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    CHECK(fixture.offerIds(node).empty());
    const auto lease = fixture.scheduler.nextTask(node.caller());
    ensure(lease);
    ensure(*lease);
    CHECK((*lease)->jobId == job);
}

TEST_CASE("the owner of a node answers its offers from a person session") {
    Fixture fixture;
    const Node node = fixture.node("ada", 1);
    const std::int64_t first = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    const std::int64_t second = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    const auto ada = fixture.person("ada");
    const auto bob = fixture.person("bob");
    const PersonCaller owner = *authorize<PersonCaller>(*ada);
    const PersonCaller other = *authorize<PersonCaller>(*bob);

    const auto offered = fixture.scheduler.nodeOffers(owner);
    ensure(offered);
    CHECK(offered->size() == 2);
    if (offered->size() != 2)
        return;
    CHECK((*offered)[0].nodeId == node.id);
    CHECK((*offered)[0].nodeName == "ada-pc");
    CHECK((*offered)[0].offer.jobId == first);
    CHECK(fixture.scheduler.nodeOffers(other)->empty());

    CHECK(fixture.scheduler.acceptJobOn(other, node.id, first).error().code == "not-found");
    ensure(fixture.scheduler.acceptJobOn(owner, node.id, first));
    ensure(fixture.scheduler.declineJobOn(owner, node.id, second));
    CHECK(fixture.scheduler.nodeOffers(owner)->empty());
    const auto lease = fixture.scheduler.nextTask(node.caller());
    ensure(lease);
    ensure(*lease);
    CHECK((*lease)->jobId == first);
}

TEST_CASE("accept and decline change the offers and the leases") {
    Fixture fixture;
    const Node node = fixture.node("ada", 1);
    const std::int64_t first = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    const std::int64_t second = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    CHECK(*fixture.scheduler.nextTask(node.caller()) == std::nullopt);

    ensure(fixture.scheduler.declineJob(node.caller(), first));
    CHECK(fixture.offerIds(node) == std::vector{second});
    CHECK(fixture.scheduler.acceptJob(node.caller(), first).error().code == "not-offered");
    ensure(fixture.scheduler.acceptJob(node.caller(), second));
    CHECK(fixture.offerIds(node).empty());

    ensure(fixture.scheduler.setPaused(node.caller(), true));
    CHECK(*fixture.scheduler.nextTask(node.caller()) == std::nullopt);
    ensure(fixture.scheduler.setPaused(node.caller(), false));
    const auto lease = fixture.scheduler.nextTask(node.caller());
    ensure(*lease);
    CHECK((*lease)->jobId == second);
    CHECK(fixture.scheduler.declineJob(node.caller(), 99).error().code == "not-found");

    const std::int64_t number = fixture.scheduler.leaseNumber((*lease)->taskId);
    CHECK(number > 0);
    CHECK(fixture.scheduler.leaseNumber(999) == 0);
    ensure(fixture.scheduler.failTask(node.caller(), (*lease)->taskId, "crash"));
    const auto again = fixture.scheduler.nextTask(node.caller());
    ensure(*again);
    CHECK((*again)->taskId == (*lease)->taskId);
    CHECK(fixture.scheduler.leaseNumber((*again)->taskId) > number);
}

TEST_CASE("an image sequence splits into chunks of frames per approved node, at most 25") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    static_cast<void>(fixture.node("bob", 2));
    const std::int64_t hundred = fixture.job("bob", Renderers::AdminOnly, frames(1, 100));
    const std::int64_t seven = fixture.job("bob", Renderers::AdminOnly, frames(1, 7));
    const std::int64_t stepped = fixture.job("bob", Renderers::AdminOnly, frames(1, 9, 2));
    const std::int64_t single = fixture.job("bob", Renderers::AdminOnly, frames(5, 5));
    const std::int64_t video = fixture.job("bob", Renderers::AdminOnly, frames(1, 100, 1, true));
    for (const std::int64_t job : {hundred, seven, stepped, single, video}) {
        ensure(fixture.scheduler.acceptJob(node.caller(), job));
        ensure(*fixture.scheduler.nextTask(node.caller()));
        fixture.now += 1;
        ensure(fixture.scheduler.declineJob(node.caller(), job));
    }
    using Ranges = std::vector<std::pair<std::int64_t, std::int64_t>>;
    CHECK(fixture.ranges(hundred) == Ranges{{1, 25}, {26, 50}, {51, 75}, {76, 100}});
    CHECK(fixture.ranges(seven) == Ranges{{1, 3}, {4, 6}, {7, 7}});
    CHECK(fixture.ranges(stepped) == Ranges{{1, 3}, {5, 7}, {9, 9}});
    CHECK(fixture.ranges(single) == Ranges{{5, 5}});
    CHECK(fixture.ranges(video) == Ranges{{1, 100}});
}

TEST_CASE("a job renders, then packs when every task is done") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    const Node other = fixture.node("ada", 2);
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 2));
    ensure(fixture.scheduler.acceptJob(node.caller(), job));
    const auto first = *fixture.scheduler.nextTask(node.caller());
    ensure(first);
    CHECK(fixture.status(job) == JobStatus::Rendering);
    ensure(fixture.scheduler.acceptJob(other.caller(), job));
    const auto second = *fixture.scheduler.nextTask(other.caller());
    ensure(second);

    CHECK(fixture.scheduler.finishTask(other.caller(), first->taskId).error().code == "lease-lost");
    ensure(fixture.scheduler.finishTask(node.caller(), first->taskId));
    CHECK(fixture.scheduler.summary(job)->framesDone == 1);
    CHECK(fixture.scheduler.finishTask(node.caller(), first->taskId).error().code == "lease-lost");
    CHECK(fixture.packed.empty());
    ensure(fixture.scheduler.finishTask(other.caller(), second->taskId));
    CHECK(fixture.status(job) == JobStatus::Packing);
    CHECK(fixture.packed == std::vector{job});
    const auto summary = fixture.scheduler.summary(job);
    CHECK(summary->framesDone == 2);
    CHECK(summary->framesTotal == 2);
}

TEST_CASE("a reported frame counts the frames before it as done") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 10));
    const auto lease = *fixture.scheduler.nextTask(node.caller());
    ensure(lease);
    CHECK(lease->frameEnd == 10);
    CHECK(fixture.scheduler.summary(job)->framesDone == 0);
    ensure(fixture.scheduler.reportFrame(node.caller(), lease->taskId, 4));
    CHECK(fixture.scheduler.summary(job)->framesDone == 3);
    ensure(fixture.scheduler.reportFrame(node.caller(), lease->taskId, 99));
    CHECK(fixture.scheduler.summary(job)->framesDone == 3);
    ensure(fixture.scheduler.finishTask(node.caller(), lease->taskId));
    CHECK(fixture.scheduler.summary(job)->framesDone == 10);
}

TEST_CASE("a connected node keeps its lease and a node that left gets it back only in time") {
    Fixture fixture;
    Node node = fixture.node("bob", 1);
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    ensure(fixture.scheduler.acceptJob(node.caller(), job));
    const auto lease = *fixture.scheduler.nextTask(node.caller());
    ensure(lease);

    fixture.now += Scheduler::leaseSeconds * 10;
    ensure(fixture.scheduler.expireLeases());
    CHECK(fixture.integer("SELECT status FROM tasks") == static_cast<int>(TaskStatus::Leased));

    ensure(fixture.scheduler.nodeClosed(*node.session));
    fixture.now += Scheduler::leaseSeconds - 1;
    ensure(fixture.scheduler.expireLeases());
    fixture.connect(node);
    fixture.now += Scheduler::leaseSeconds * 10;
    ensure(fixture.scheduler.expireLeases());
    CHECK(fixture.integer("SELECT status FROM tasks") == static_cast<int>(TaskStatus::Leased));

    ensure(fixture.scheduler.nodeClosed(*node.session));
    fixture.now += Scheduler::leaseSeconds + 1;
    ensure(fixture.scheduler.expireLeases());
    CHECK(fixture.integer("SELECT status FROM tasks") == static_cast<int>(TaskStatus::Queued));
    CHECK(fixture.integer("SELECT node IS NULL FROM tasks") == 1);
}

TEST_CASE("a node that asks for a task gives back the task that it lost") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    ensure(fixture.scheduler.acceptJob(node.caller(), job));
    const auto first = *fixture.scheduler.nextTask(node.caller());
    ensure(first);
    const auto again = *fixture.scheduler.nextTask(node.caller());
    ensure(again);
    CHECK(again->taskId == first->taskId);
    CHECK(fixture.integer("SELECT attempts FROM tasks") == 2);
}

TEST_CASE("a disabled node gives its tasks back to the queue") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    ensure(fixture.scheduler.acceptJob(node.caller(), job));
    const auto lease = *fixture.scheduler.nextTask(node.caller());
    ensure(lease);
    ensure(fixture.scheduler.setNodeState(fixture.admin(), node.id, NodeState::Disabled));
    CHECK(fixture.integer("SELECT status FROM tasks") == static_cast<int>(TaskStatus::Queued));
    CHECK(fixture.integer("SELECT node IS NULL FROM tasks") == 1);
}

TEST_CASE("a task fails the job after three attempts") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    ensure(fixture.scheduler.acceptJob(node.caller(), job));
    for (int attempt = 1; attempt < Scheduler::maxAttempts; ++attempt) {
        const auto lease = *fixture.scheduler.nextTask(node.caller());
        ensure(lease);
        ensure(fixture.scheduler.failTask(node.caller(), lease->taskId, "crash"));
        CHECK(fixture.status(job) == JobStatus::Rendering);
    }
    const auto last = *fixture.scheduler.nextTask(node.caller());
    ensure(last);
    ensure(fixture.scheduler.failTask(node.caller(), last->taskId, "crash"));
    CHECK(fixture.integer("SELECT status FROM tasks") == static_cast<int>(TaskStatus::Failed));
    CHECK(fixture.integer("SELECT attempts FROM tasks") == Scheduler::maxAttempts);
    CHECK(fixture.status(job) == JobStatus::Failed);
    CHECK(*fixture.scheduler.nextTask(node.caller()) == std::nullopt);
}

TEST_CASE("a cancelled job stops its leases") {
    Fixture fixture;
    const Node node = fixture.node("bob", 1);
    const std::int64_t job = fixture.job("bob", Renderers::AdminOnly, frames(1, 1));
    ensure(fixture.scheduler.acceptJob(node.caller(), job));
    const auto lease = *fixture.scheduler.nextTask(node.caller());
    ensure(lease);
    ensure(fixture.database.execute("UPDATE jobs SET status = " + std::to_string(static_cast<int>(JobStatus::Cancelled))));
    CHECK(fixture.scheduler.reportFrame(node.caller(), lease->taskId, 2).error().code == "job-stopped");
}

TEST_CASE("the admin sees each node with its capabilities and whether it is connected") {
    Fixture fixture;
    Node node = fixture.node("bob", 1);
    auto all = fixture.scheduler.nodes(fixture.admin());
    ensure(all);
    ensure(all->size() == 1);
    CHECK((*all)[0].online);
    CHECK((*all)[0].capabilities.size() == 1);
    CHECK((*all)[0].state == NodeState::Approved);
    ensure(fixture.scheduler.nodeClosed(*node.session));
    CHECK_FALSE((*fixture.scheduler.nodes(fixture.admin()))[0].online);
    fixture.connect(node);
    CHECK((*fixture.scheduler.nodes(fixture.admin()))[0].online);
}

TEST_CASE("the server lists the jobs that wait for inspection with their files") {
    Fixture fixture;
    const std::int64_t first = fixture.inspecting("cid", Renderers::AdminOnly);
    const std::int64_t second = fixture.inspecting("bob", Renderers::AdminOnly);
    CHECK(*fixture.scheduler.inspectingJobs() == std::vector<std::int64_t>{first, second});
    const auto files = fixture.scheduler.inspectionFiles(second);
    ensure(files);
    ensure(files->has_value());
    CHECK((*files)->files.size() == 1);
    CHECK((*files)->blendPath.ends_with(".blend"));
}

TEST_CASE("an inspection report makes the job wait or need a fix") {
    Fixture fixture;
    const Node ada = fixture.node("ada", 3);
    const std::int64_t first = fixture.inspecting("bob", Renderers::AdminOnly);
    const std::int64_t second = fixture.inspecting("bob", Renderers::AdminOnly);
    InspectReport report{.blendPath = "a.blend", .width = 8, .height = 8, .outputFormat = "PNG"};
    report.frameEnd = 2;
    ensure(fixture.scheduler.finishInspection(first, report));
    CHECK(fixture.status(first) == JobStatus::Waiting);
    CHECK(fixture.offerIds(ada) == std::vector<std::int64_t>{first});
    CHECK(!*fixture.scheduler.inspectionFiles(first));

    report.missing.push_back({.path = "x.vdb"});
    ensure(fixture.scheduler.finishInspection(second, report));
    CHECK(fixture.status(second) == JobStatus::NeedsFix);
    //! A report for a job that does not wait any more changes nothing.
    report.missing.clear();
    ensure(fixture.scheduler.finishInspection(second, report));
    CHECK(fixture.status(second) == JobStatus::NeedsFix);
}

TEST_CASE("a failed inspection fails the job and keeps the reason") {
    Fixture fixture;
    const std::int64_t id = fixture.inspecting("bob", Renderers::AdminOnly);
    ensure(fixture.scheduler.failInspection(id, "too large"));
    CHECK(fixture.status(id) == JobStatus::Failed);
    CHECK(fixture.integer("SELECT count(*) FROM jobs WHERE inspection_log = 'too large' AND id = " + std::to_string(id)) == 1);
}
