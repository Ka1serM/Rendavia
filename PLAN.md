# Rendavia plan

Rendavia is a small render network for Blender files. Friends upload a project. The hub on the VPS keeps every
file. Render nodes (desktop clients that the owner turns on) accept jobs, render them in a Podman container that has
Blender and the NoorRay add-on, and send the output back. The submitter downloads one zip.

Everything is C++23 on RmlKit: the web client, the desktop client, and the hub. The only other code is the
`Containerfile` of the render image and one short read-only Blender script (`inspect.py`) inside that image.

## 1. Fixed decisions

| Topic | Decision |
|---|---|
| Language | C++23 and RmlKit for the client (web and desktop) and the hub. |
| Platforms | Desktop: Windows and Linux. Web: any browser. No macOS build. |
| Hub | One process on the VPS, behind cloudflared at `render.marcelk.dev`. It serves the RPC, the web build, and downloads. |
| Database | SQLite in WAL mode, through the C API with small RAII classes (SQLiteCpp throws exceptions, which AGENTS.md forbids). |
| Login | Accounts that the admin makes. Argon2id. No sign-up. The first login forces a new password. |
| Node identity | An EdDSA key pair (Monocypher) on each node. The admin approves each node once. Each connection signs a challenge. |
| Rendering | `podman run` of the render image, with no network, a read-only root, and the GPU through CDI. The file renders as it is; only the output path changes. |
| Image | `ghcr.io/ka1serm/rendavia-render:blender-<version>-noorray-<version>`, pulled by digest. The hub decides the digest. |
| Inspection | `inspect.py` in the render image, run by a node with no GPU and no network. The hub runs no containers. |
| Splitting | Image sequences split into frame chunks over many nodes. Video output is one task. |
| Output | Each output file goes to the hub at once. The hub writes one store-mode zip64 when the job is done. |
| Node requirements | Linux: Podman 5+ and nvidia-container-toolkit with CDI. Windows: Podman with its WSL2 machine and CDI inside it. |
| Packaging | CPack: ZIP on Windows, TGZ on Linux. A client that is too old gets "update required" and a download link. |

## 2. Dependencies

Already in RmlKit: RmlUi, SDL3 (window, dialogs, tray), FreeType, HarfBuzz, lunasvg/plutovg (PNG and JPEG
previews), NoorRHI (GPU name and VRAM), oneTBB, libhv (hub WebSocket and HTTP), IXWebSocket (desktop
WebSocket), Monocypher (Argon2id, BLAKE2b, EdDSA), emsdk.

New:

| Dependency | Used in | Purpose |
|---|---|---|
| SQLite (amalgamation) | hub | the database |
| Mbed TLS 3.6 LTS | desktop | `wss://` in IXWebSocket |
| libzip + zlib | hub | the output zip |
| reproc++ | desktop | run `podman`, read its output |
| glaze | hub, desktop | JSON from `inspect.py` and `podman --format json` into plain structs, without exceptions |
| doctest | tests | unit and end-to-end tests, with `DOCTEST_CONFIG_NO_EXCEPTIONS` |

Runtime only: Podman, nvidia-container-toolkit, cloudflared, ghcr.io.

Not used: nginx, Python services, OpenSSL, FFmpeg, Tailscale, OS notifications, custom sandbox code, a custom
`.blend` parser.

## 3. Architecture

```
 Browser (Rendavia web)        Desktop (Rendavia, Windows/Linux)
        │                          │  submit, download, and node mode (tray)
        └──── wss + https ─────────┤
                                   ▼
             cloudflared → nginx: /  (web build from ~/srv/web/apps/rendavia/site)
                           └─ /rpc, /files/ → rendavia-server (VPS, 127.0.0.1:9081)
                                ├─ RPC (RmlKit Server on libhv)
                                ├─ HTTP: /files/<token> (downloads with Range)
                                ├─ SQLite  /var/lib/rendavia/data/hub.sqlite
                                ├─ Blobs   /var/lib/rendavia/data/blobs/<aa>/<hash>
                                └─ Output  /var/lib/rendavia/data/outputs/<job>/...  and  zips/<job>.zip
 The nodes inspect and render the jobs in podman; the server runs no containers.
```

## 4. Repository layout

```
Rendavia/
├── AGENTS.md                 copy of the RmlKit rules plus the Rendavia rules in section 9
├── CMakeLists.txt            targets: Rendavia (desktop + web), rendavia-server, RendaviaTests, rendavia_image
├── CMakePresets.json         linux-release, windows-release, web-release, and the -relwithdebinfo presets
├── external/                 RmlKit (submodule), sqlite, libzip, zlib, reproc, glaze, doctest
├── src/
│   ├── Shared/               used by every target
│   │   ├── Api.h             types, methods, events, protocol version
│   │   ├── Roles.h
│   │   └── Podman/           PodmanRunner, image and run options (desktop only)
│   ├── Hub/
│   │   ├── Main.cpp
│   │   ├── Database/         Database, Statement, Migrations, SqliteTokenStore
│   │   ├── Users/            accounts, login, admin methods
│   │   ├── Blobs/            BlobStore, projects, manifests
│   │   ├── Inspect/          reads the report that a node sends
│   │   ├── Scheduler/        jobs, tasks, leases, offers, nodes
│   │   └── Output/           output files, zip, signed download links, HTTP routes
│   └── App/
│       ├── App.cpp           the Application, router, guards
│       ├── Views/            one C++ class per view group (Login, Jobs, Upload, Admin)
│       └── Node/             desktop only: NodeService, BlobCache, Workspace, InspectTask, RenderTask, Progress, SelfTest, Setup
├── UI/
│   ├── Documents/main.rml
│   └── Views/                login, change-password, jobs, job, upload, node, node-setup, admin-users, admin-nodes, admin-jobs
├── RenderImage/
│   ├── Containerfile
│   ├── inspect.py
│   └── SelfTest/             one small .blend per engine
├── Tests/                    doctest: unit tests and the end-to-end test
└── deploy/                   rendavia-server.service, the update path unit, nginx.conf, setup-vps.sh
```

## 5. Contracts

Workstream C0 writes these first, in code. Every other workstream builds against them. Only C0 changes them;
another workstream that needs a change asks for it.

### 5.1 Shared/Api.h

```cpp
namespace Rendavia {

inline constexpr std::int32_t protocolVersion = 1;

enum class Role : std::uint8_t { User, Admin, Node, PasswordChange };
enum class Engine : std::uint8_t { Cycles, Eevee, Workbench, NoorRay, Other };
enum class Device : std::uint8_t { Optix, Cuda, Hip, Cpu };
enum class JobStatus : std::uint8_t { Inspecting, NeedsFix, Waiting, Rendering, Packing, Done, Failed, Cancelled };
enum class TaskStatus : std::uint8_t { Queued, Leased, Done, Failed };
enum class Renderers : std::uint8_t { AdminOnly, Trusted, Chosen };
enum class NodeState : std::uint8_t { Pending, Approved, Disabled };

struct FileEntry { std::string path; std::string hash; std::int64_t size = 0; bool executable = false; };
struct MissingPath { std::string path; bool absolute = false; bool outsideProject = false; };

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

struct Capability { Engine engine = Engine::Cycles; Device device = Device::Cpu; bool operator==(const Capability&) const = default; };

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
    std::string image;
    std::vector<std::string> outputs;
    std::string log;
};

struct Offer { std::int64_t jobId = 0; std::string owner; std::string name; InspectReport report; };
struct Lease {
    std::int64_t taskId = 0;
    std::int64_t jobId = 0;
    std::string imageDigest;
    std::vector<FileEntry> files;
    std::string blendPath;
    std::int32_t frameStart = 1;
    std::int32_t frameEnd = 1;
    Device device = Device::Optix;
    std::int64_t leaseSeconds = 120;
};
struct UserInfo { std::string name; Role role = Role::User; bool disabled = false; bool mustChange = false; };
struct Hello { std::int32_t protocolVersion = 0; std::string downloadUrl; std::string image; };

}
```

Methods and events (one `inline constexpr RmlKit::Method<...>` or `RmlKit::Event<...>` each):

| Group | Method | Caller |
|---|---|---|
| Session | `Hello hello(std::int32_t clientProtocol)` | anyone |
| | `void logIn(std::string name, std::string password)` | anyone |
| | `void logOut()` | user |
| | `void changePassword(std::string oldPassword, std::string newPassword)` | user |
| | `UserInfo me()` | user |
| Upload | `std::vector<std::string> missingBlobs(std::vector<std::string> hashes)` | user |
| | `std::int64_t createJob(std::string name, std::vector<FileEntry> files, std::string blendPath, Renderers renderers, std::vector<std::string> chosenUsers)` | user |
| Jobs | `std::vector<JobSummary> myJobs()` | user |
| | `JobDetail job(std::int64_t id)` | owner or admin |
| | `void cancelJob(std::int64_t id)` | owner or admin |
| | `void resubmitJob(std::int64_t id)` | owner |
| | `std::string downloadLink(std::int64_t id, std::string file)` (empty file: the zip) | owner or admin |
| | `std::vector<std::string> userNames()` | user (for "chosen renderers") |
| Admin | `std::vector<UserInfo> users()`, `std::string addUser(std::string name)` (returns the password), `std::string resetPassword(std::string name)`, `void setDisabled(std::string name, bool disabled)` | admin |
| | `std::vector<JobSummary> allJobs()` | admin |
| | `std::vector<NodeInfo> nodes()`, `void setNodeState(std::int64_t id, NodeState state)`, `void setNodeTrusted(std::int64_t id, bool trusted)` | admin |
| Node | `std::int64_t registerNode(std::string name, std::string publicKey, std::string gpu, std::int64_t vramBytes)` | user |
| | `std::string nodeChallenge(std::int64_t nodeId)` | anyone |
| | `void nodeLogIn(std::int64_t nodeId, std::string signature)` | anyone; on success the session has `Role::Node` |
| | `void reportCapabilities(std::vector<Capability> capabilities)` | node |
| | `void setPaused(bool paused)` | node |
| | `std::vector<Offer> offers()` | node |
| | `void acceptJob(std::int64_t jobId)`, `void declineJob(std::int64_t jobId)` | node |
| | `std::optional<Lease> nextTask()` | node |
| | `void heartbeat(std::int64_t taskId, std::int32_t frame, float progress)` | node |
| | `void finishTask(std::int64_t taskId)`, `void failTask(std::int64_t taskId, std::string log)` | node |
| | `std::optional<Inspection> nextInspection()`, `void inspectionHeartbeat(std::int64_t jobId)` | node |
| | `void finishInspection(std::int64_t jobId, std::string report)`, `void failInspection(std::int64_t jobId, std::string log)` | node |

| Event | Payload | Sent to |
|---|---|---|
| `jobChanged` | `JobSummary` | the owner and admins |
| `offersChanged` | `std::vector<Offer>` | each node that may take them |
| `nodesChanged` | `std::vector<NodeInfo>` | admins |

Downloads use the RmlKit call `download(SDL_Window*, url, fileName, onFinished)`: on web the browser downloads the
URL, on desktop the user picks a file and the body streams into it. The hub answers HTTP with HTTP/1.1.

Blob and output bytes go through the RmlKit blob transfer (workstream R6). Blobs are keyed by the lowercase hex
BLAKE2b-256 of the content. A node uploads an output as the blob `job/<jobId>/<relative path>`.

### 5.2 Database schema (Hub/Database/Migrations)

```sql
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
```

Migration 2:

```sql
ALTER TABLE sessions ADD COLUMN role INTEGER NOT NULL DEFAULT 0;
```

`PRAGMA user_version` holds the schema version. Migrations are an ordered list of SQL strings.
`SqliteTokenStore` stores the role of each token (RmlKit `TokenOwner{user, role}`) and returns it. A `Role::Node`
session belongs to the node owner, who must exist and be enabled. A `User` or `Admin` session needs the same role in
the `users` row, at save and at find.

### 5.3 Render image contract

- `podman run` arguments for a render (PodmanRunner builds them):
  `--rm --network=none --read-only --cap-drop=all --security-opt=no-new-privileges --security-opt=label=disable --userns=keep-id
  --pids-limit=4096 --memory=<node setting> --tmpfs /tmp --device nvidia.com/gpu=all
  -v <workspace>:/job/project:rw -v <out>:/job/out:rw <image>@<digest>`
  followed by
  `blender -b --factory-startup --disable-autoexec --addons bl_ext.system.noorray_blender
  /job/project/<blendPath> -o /job/out/<blend stem>_#### -s <start> -e <end> -a -- --cycles-device <OPTIX|CUDA|HIP|CPU>`.
- An inspection uses the same container options without `--device`, then runs `<image>@<digest> blender -b --factory-startup --disable-autoexec --addons bl_ext.system.noorray_blender
  /job/project/<blendPath> --python /opt/rendavia/inspect.py` with the project mounted read-only.
- `--security-opt=label=disable` lets the container open `/dev/nvidia*` and the mounts under SELinux.
  It writes one line `RENDAVIA_REPORT <json>` to stdout. The JSON has exactly the fields of `InspectReport`, with
  enums as strings (`"Cycles"`, `"NoorRay"`, ...).
- Progress: Blender 5.3 starts each line with a timestamp, for example
  `00:02.478  render | Fra: 1 | ... Sample 16/16` and `00:02.611  render | Saved: '/job/out/x.png'`, so each marker
  is searched inside the line, not at its start. `Fra: <n>` gives the current frame, `Saved: '<path>'` marks one
  written file, and a Cycles `Sample <a>/<b>` gives the progress inside the frame.
- Output: every file in `/job/out`, plus every file in the workspace that is new or whose size or mtime changed.

### 5.4 HTTP contract

- `GET /` and every other path that is not `/rpc` or `/files/`: nginx serves the static web build,
  `.br` when the browser accepts it, with `Cross-Origin-Opener-Policy: same-origin` and
  `Cross-Origin-Embedder-Policy: require-corp`. The server does not serve it.
- `GET /files/<token>`: a download with `Range` support. The token is
  `base64url(jobId | path | expiry) . base64url(keyed BLAKE2b of that)` with a key from `RENDAVIA_DOWNLOAD_KEY_FILE`.
  It is good for 10 minutes. The hub sets `Content-Disposition: attachment`.

### 5.5 Hub configuration

Environment variables, set by the systemd unit: `RENDAVIA_DATA` (default `/srv/rendavia`), `RENDAVIA_PORT`
(default 9080, 9081 on the VPS), `RENDAVIA_ORIGIN` (`https://render.marcelk.dev`),
`RENDAVIA_IMAGE` (`ghcr.io/ka1serm/rendavia-render@sha256:...`, the image that the nodes use), `RENDAVIA_DOWNLOAD_KEY_FILE`,
`RENDAVIA_CLIENT_DOWNLOAD_URL`. One command: `rendavia-server create-admin <name>` prints a password.

## 6. Workstreams

Each workstream is one subagent in its own git worktree, on the branch `ws/<id>`. It owns the files in its row.
It does not edit files that another workstream owns. It finishes only when its "Done when" check passes.

### Wave 0 (one agent, must merge before every other wave)

**C0: Skeleton and contracts.**
- Owns: `CMakeLists.txt`, `CMakePresets.json`, `.gitmodules`, `external/`, `AGENTS.md`, `src/Shared/Api.h`,
  `src/Shared/Roles.h`, `src/Hub/Database/Migrations.*`, every empty folder of section 4 with a stub that compiles.
- Adds the RmlKit submodule (`https://github.com/Ka1serM/RmlKit.git`) and the new dependencies as submodules,
  pinned to release tags.
- Done when: `linux-release`, `windows-release` and `web-release` configure and build; `rendavia-server` starts and
  answers `hello`; the web build opens and shows an empty login view.

### Wave 1 (parallel)

RmlKit workstreams run in the RmlKit repository, each on its own branch. Three of them touch
`src/RmlKit/Rpc/Server.*`: R5 merges first, then R4 and R6 rebase on it.

| Id | Workstream | Owns | Done when |
|---|---|---|---|
| R1 | Tray and autostart | `src/RmlKit/UI/Backend/Tray*`, `Autostart*`, playground page | The playground goes to the tray on close, shows a menu and a badge count, and starts with the OS after the setting is on, on Windows and Linux. |
| R2 | `Persisted<T>` | `src/RmlKit/UI/Models/Persisted.h`, `PersistedDesktop.cpp`, `PersistedWeb.cpp` | A value survives an app restart on desktop (preferences folder) and on web (`localStorage`). Uses the existing wire format. |
| R3 | TLS client | `external/mbedtls`, IXWebSocket options in `external/CMakeLists.txt`, `ClientSocketDesktop.cpp` | A desktop app connects to a `wss://` server, using the system root certificates on Windows and Linux. |
| R4 | HTTP routes | `src/RmlKit/Rpc/Http*`, the HTTP part of `Server.*` | The server serves a static folder (`.br`, COOP/COEP) and a handler-checked file download with `Range`, next to the WebSocket. |
| R5 | Roles in handlers | `src/RmlKit/Rpc/Session.h`, the guard part of `Server.*` | `session.login(user, role)`; a handler whose first parameter is `const Authorized<Role>&` runs only for that role; others get `unauthorized`. |
| R6 | Blob transfer | `src/RmlKit/Rpc/Blob*`, client and server parts | A 5 GB file uploads and downloads in chunks, resumes after the connection drops, and stays within `maxQueuedBytes`; web reads from browser mounts. |
| R7 | Web crypto and downloads | Monocypher for web in `external/CMakeLists.txt`, `src/RmlKit/UI/Backend/Download*` | BLAKE2b runs in the web build; `download(window, url, fileName, onFinished)` starts a browser download on web and saves to a chosen file on desktop. |

Rendavia workstreams:

| Id | Workstream | Owns | Done when |
|---|---|---|---|
| I1 | Render image | `RenderImage/`, `rendavia_image` CMake target | `podman build` makes the image; the self-test scenes render on the 3090 with OptiX, Eevee and NoorRay; `inspect.py` prints a correct report for the self-test scenes and for a scene with a missing VDB sequence. |
| H1 | Database | `src/Hub/Database/` | RAII `Database` and `Statement` over the SQLite C API, migrations, `SqliteTokenStore`; doctest covers migrations and the token store. |
| P1 | Podman runner | `src/Shared/Podman/` | Runs `podman` through reproc++, streams stdout lines to a callback, kills the container on cancel, reads `podman info --format json` with glaze; works on Linux and on Windows with the WSL2 machine. |

### Wave 2 (parallel, after wave 1 merges)

| Id | Workstream | Needs | Owns | Done when |
|---|---|---|---|---|
| H2 | Users and admin | H1, R5 | `src/Hub/Users/` | All session and admin methods; `create-admin`; forced password change; rate limit on `logIn` per IP (`CF-Connecting-IP`) and per name; doctest. |
| H3 | Blobs and jobs | H1, R6 | `src/Hub/Blobs/` | `missingBlobs`, blob upload with hash check, `createJob`, `myJobs`, `job`, `cancelJob`, `resubmitJob`, reference counts and cleanup of unused blobs. |
| H4 | Inspection | H1, P1, I1 | `src/Hub/Inspect/`, `src/App/Node/InspectTask.*` | A node leases a new job with `nextInspection`, inspects it in the image, and the hub sets it to `Waiting` or `NeedsFix` with the report; three failed inspections fail the job. |
| H5 | Scheduler and nodes | H1, R5 | `src/Hub/Scheduler/` | Node registration, approval, challenge login, capabilities, offers (permission plus capability match), accept and decline, task split (image sequence: chunks of `max(1, frames / approved nodes)` capped at 25 frames; video: one task), leases, heartbeats, expiry back to `Queued`, 3 attempts per task, `jobChanged` and `offersChanged`. doctest for every rule. |
| C1 | Client shell | C0, R2, R5 | `src/App/App.cpp`, `src/App/Views/Login*`, `src/App/Views/Jobs*`, `UI/Documents/`, `UI/Views/login.rml`, `change-password.rml`, `jobs.rml`, `job.rml` | Login, forced password change, job list and job detail with live progress through `follow<jobChanged>`, version check through `hello`. |
| N3 | Node setup and self-test | P1, I1 | `src/App/Node/Setup*`, `SelfTest*`, `UI/Views/node-setup.rml` | The app checks Podman, the CDI GPU and the image, shows each missing step to the user, and renders the self-test scenes to make the capability list. |

### Wave 3 (parallel, after wave 2 merges)

| Id | Workstream | Needs | Owns | Done when |
|---|---|---|---|---|
| H6 | Output and downloads | H3, H5, R4 | `src/Hub/Output/` | Output blobs go to `outputs/<job>/`; the job goes to `Packing` and then `Done` with a libzip store-mode zip64; `downloadLink` and `GET /files/<token>` with `Range`; static web serving. |
| C2 | Upload | H3, R6, R7 | `src/App/Views/Upload*`, `UI/Views/upload.rml` | Pick a folder (web) or a `.blend` and its folder (desktop), hash with BLAKE2b, upload only missing blobs, choose renderers, show the inspection report, submit. |
| C3 | Admin views | H2, H5 | `src/App/Views/Admin*`, `UI/Views/admin-*.rml` | Users (add, reset, disable, show the new password once), nodes (approve, trust, disable), all jobs. |
| N1 | Node mode | R1, R2, H5 | `src/App/Node/NodeService*`, `UI/Views/node.rml` | "Render on this PC": key pair in `Persisted`, registration, challenge login, tray with pending offers, pause, accept and decline, auto-accept rules (users, hours), start with the OS. |
| N2 | Render runner | P1, H5, R6 | `src/App/Node/BlobCache*`, `Workspace*`, `RenderTask*`, `Progress*` | Takes a lease, fills the blob cache, copies the workspace (reflink where the file system has it), runs the container, sends heartbeats and progress, uploads each saved file, finds new and changed workspace files, finishes or fails the task, cleans the workspace. |

### Wave 4

| Id | Workstream | Needs | Owns | Done when |
|---|---|---|---|---|
| E1 | End-to-end test | all | `Tests/EndToEnd*` | One doctest starts a hub on a temporary data folder, logs in a user, uploads the self-test project, registers and approves a node, renders with the real image, and downloads and checks the zip. |
| D1 | Deploy and packaging | all | `deploy/`, CPack in `CMakeLists.txt` | The server runs as `rendavia-server.service` behind nginx and cloudflared; the image is on ghcr.io; CPack makes the Windows ZIP and the Linux TGZ; a client with an old protocol version shows "update required". |

## 7. Merge order

```
C0 → { R1 R2 R3 R5 R7 I1 H1 P1 } → { R4 R6 } → { H2 H3 H4 H5 C1 N3 } → { H6 C2 C3 N1 N2 } → { E1 D1 }
```

R4 and R6 start in wave 1 but merge after R5. A workstream in a later wave can start early against the contracts,
but it merges only after its "Needs" have merged.

## 8. Instructions for each subagent

Give each subagent this brief, with its row from section 6:

1. Read `AGENTS.md`, this plan, and `../RmlKit/docs/Guide.md`.
2. Work only in the files that your row owns. Use the contracts in section 5 exactly. If a contract is wrong,
   stop and report the change that you need.
3. Build every preset that your code is in. Run the real program for your feature. Then run the doctest cases.
4. Report: what works, how you checked it, and what is not done.

## 9. Rendavia rules (for AGENTS.md)

- RmlKit's AGENTS.md applies in full: no exceptions, no comments except `//!` facts, no factories, no fallbacks.
- Namespaces: `Rendavia::Shared`, `Rendavia::Hub`, `Rendavia::App`, `Rendavia::Node`. Files and folders in PascalCase.
- A third-party library that uses exceptions must not throw into our code. Do not add one that does.
- Every hub handler takes its caller as the first parameter (`const LoggedIn&`, `const Authorized<Role::Admin>&`,
  or the node session) and checks ownership of every job, file and node that it touches.
- Never run Blender outside the render image. Never mount the blob cache into a container.
- Use `/var/tmp` for temporary files and build output.
