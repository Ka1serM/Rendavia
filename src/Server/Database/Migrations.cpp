#include "Server/Database/Migrations.h"

#include <array>

namespace Rendavia::Server {

namespace {
constexpr std::array<std::string_view, 7> steps{
    R"sql(
CREATE TABLE users (name TEXT PRIMARY KEY, hash TEXT NOT NULL, role INTEGER NOT NULL, must_change INTEGER NOT NULL, disabled INTEGER NOT NULL);
CREATE TABLE sessions (key TEXT PRIMARY KEY, user TEXT NOT NULL REFERENCES users(name), expires INTEGER NOT NULL);
CREATE TABLE nodes (id INTEGER PRIMARY KEY, owner TEXT NOT NULL REFERENCES users(name), name TEXT NOT NULL, public_key TEXT NOT NULL UNIQUE, gpu TEXT NOT NULL, vram INTEGER NOT NULL, state INTEGER NOT NULL, trusted INTEGER NOT NULL, paused INTEGER NOT NULL, last_seen INTEGER NOT NULL);
CREATE TABLE node_capabilities (node INTEGER NOT NULL REFERENCES nodes(id), engine INTEGER NOT NULL, device INTEGER NOT NULL, PRIMARY KEY (node, engine, device));
CREATE TABLE blobs (hash TEXT PRIMARY KEY, size INTEGER NOT NULL, refs INTEGER NOT NULL);
CREATE TABLE jobs (id INTEGER PRIMARY KEY, owner TEXT NOT NULL REFERENCES users(name), name TEXT NOT NULL, status INTEGER NOT NULL, blend_path TEXT NOT NULL, image_digest TEXT NOT NULL, renderers INTEGER NOT NULL, report TEXT, created INTEGER NOT NULL, finished INTEGER);
CREATE TABLE job_files (job INTEGER NOT NULL REFERENCES jobs(id), path TEXT NOT NULL, hash TEXT NOT NULL REFERENCES blobs(hash), executable INTEGER NOT NULL, PRIMARY KEY (job, path));
CREATE TABLE job_chosen (job INTEGER NOT NULL REFERENCES jobs(id), user TEXT NOT NULL REFERENCES users(name), PRIMARY KEY (job, user));
CREATE TABLE job_accepts (job INTEGER NOT NULL REFERENCES jobs(id), node INTEGER NOT NULL REFERENCES nodes(id), PRIMARY KEY (job, node));
CREATE TABLE job_declines (job INTEGER NOT NULL REFERENCES jobs(id), node INTEGER NOT NULL REFERENCES nodes(id), PRIMARY KEY (job, node));
CREATE TABLE tasks (id INTEGER PRIMARY KEY, job INTEGER NOT NULL REFERENCES jobs(id), frame_start INTEGER NOT NULL, frame_end INTEGER NOT NULL, status INTEGER NOT NULL, node INTEGER REFERENCES nodes(id), lease_until INTEGER, attempts INTEGER NOT NULL, log TEXT);
CREATE INDEX tasks_queue ON tasks (status, job);
CREATE TABLE outputs (job INTEGER NOT NULL REFERENCES jobs(id), path TEXT NOT NULL, size INTEGER NOT NULL, PRIMARY KEY (job, path));
)sql",
    R"sql(
ALTER TABLE sessions ADD COLUMN role INTEGER NOT NULL DEFAULT 0;
)sql",
    R"sql(
ALTER TABLE jobs ADD COLUMN inspection_log TEXT;
)sql",
    R"sql(
ALTER TABLE tasks ADD COLUMN frame INTEGER;
)sql",
    R"sql(
ALTER TABLE nodes DROP COLUMN last_seen;
)sql",
    R"sql(
ALTER TABLE jobs DROP COLUMN image_digest;
)sql",
    R"sql(
ALTER TABLE jobs ADD COLUMN node INTEGER REFERENCES nodes(id);
)sql",
};
}

std::span<const std::string_view> migrations() {
    return steps;
}

}
