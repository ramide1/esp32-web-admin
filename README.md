# Experimental web panel for ESP32

Example project built with **PlatformIO**, **native ESP-IDF** and **C++**. It does not use the Arduino IDE or the Arduino APIs.

The ESP32 connects to a configured Wi-Fi network, serves a web administration interface and exposes a REST API to read its metrics, manage the files stored in LittleFS (any file type), schedule HTTP requests and enable or disable panel modules.

## Features

- Wi-Fi configurable through `.env`.
- Site name configurable through the `SITE_NAME` variable.
- Wi-Fi regulatory policy configurable per country.
- SSID visibility and reconnection diagnostics in the serial monitor.
- Native ESP-IDF HTTP server (`esp_http_server`).
- Persistent storage on a LittleFS partition.
- File manager with folders, relative paths, streaming uploads, atomic replacement, downloads and recursive deletion.
- Responsive interface without CDNs or external dependencies.
- RAM, PSRAM, CPU, uptime, tasks, flash and partition metrics.
- Optional administration token for the protected APIs (`X-Admin-Token` or `Authorization: Bearer`).
- Reproducible partitions for a NodeMCU-32S with 4 MB of flash.
- HTTP task scheduler with five-field cron expressions.
- Device clock synchronized over SNTP with `pool.ntp.org`.
- Enabling and disabling of modules from Settings, with persistent state.
- Multilingual interface (Spanish, English and Portuguese) with the preference persisted in NVS.
- **Records** module with a SQLite database embedded in the firmware, on a separate FAT partition with wear-levelling.
- **Custom tables**: the user defines their own tables and fields and stores rows in them, with pagination.
- **Backups**: download the SQLite database as a `.db` file and restore a previous copy.
- Light/dark theme and five accent colors, with the preference persisted in the browser.
- Notifications and confirmations with SweetAlert2, served from the panel's own assets.
- **Remote tunnel**: a purpose-built reverse SSH client that publishes the panel on the Internet without opening ports, with server key verification, double authentication and the forwarded port bound only on the remote server's `localhost`.
- **Module system**: hot-installable frontend packages (ZIP), with a manifest, per-module permissions and a limited action bridge.
- **Built-in IP cameras module**: ONVIF discovery, profiles, snapshots, PTZ, RTSP probe and preview (H.264 keyframe captured by the ESP32 and decoded in the browser), plus plain HTTP cameras.
- **Built-in Bluetooth module**: BLE link with the phone (Web Bluetooth), file transfer to the ESP32 and a player built on the Media Session API.
- Web assets minified when published: they take less space in LittleFS and in flash.

## Interface

The main navigation is split into modules plus a settings module:

| Entry | Identifier | Content |
|---|---|---|
| Overview | `metrics` | Device performance: CPU, RAM, flash and uptime. |
| Files | `files` | Folder explorer: listing, upload, download, creation and deletion of LittleFS files and directories. |
| Scheduled tasks | `cron` | Create, edit, pause, delete and manually run HTTP requests. |
| Terminal | `terminal` | Console with a closed list of device diagnostic commands. |
| Records | `records` | Create, edit and delete records in SQLite, define custom tables with their fields and rows, and back up the database. |
| IP cameras | `cameras` | ONVIF discovery, profiles, snapshots, PTZ, RTSP probe, preview (H.264 keyframe) and HTTP cameras. |
| Bluetooth | `bluetooth` | BLE link with the phone, file transfer and media player. |
| Settings | `settings` | Modules, administrative access, [remote tunnel](#remote-tunnel-pinggy), language, appearance and scheduler timezone offset. |

`Settings` lives at the bottom of the sidebar, right above the theme selector, and cannot be disabled: it is the entry point to the module list. Every other module can be enabled or disabled from the **Modules** panel in Settings; disabled ones disappear from the menu and their API answers `403`.

The `Settings` module itself **does not appear** in that list of switches, because it cannot be disabled: it is always available from the bottom of the sidebar.

### Installable modules

Besides the panel sections, it supports **hot-installable frontend packages**. A package is a folder with a `module.json` manifest and its assets (HTML, CSS, JavaScript), installed from **Settings → Installed modules** by uploading a ZIP.

| Concept | Behavior |
|---|---|
| Catalog | `GET /api/modules/catalog` lists only the packages installed by the user and their state. |
| Installation | The browser opens the ZIP and uploads its files with `PUT /api/files/modules/{id}/…`; then `POST /api/modules/install` validates the manifest and registers the module. |
| Manifest | `module.json` declares `id`, `version`, `label`, `type`, `entry`, `style`, `script`, permissions and limits. |
| Permissions | `storage`, `http`, `metrics`, `schedule`, `log`, `bluetooth` and `camera`; the backend checks them before running each action. |
| Storage | Each module has a private folder (`modules/<id>/data/` for packages and `private/<id>/data/` for the panel sections, outside the web root), with the quota declared in the manifest. The JSON documents of the panel sections are also stored in NVS. |
| Bridge | The module runs in an isolated `iframe` and asks the host panel for actions over `postMessage`; the panel runs them with the administration token. |
| Registration | `GET /api/modules` merges both: `origin: "builtin"` (panel sections, which cannot be uninstalled) and `origin: "installed"` (user packages, which can be removed). |

The module frame runs with `sandbox="allow-scripts"`, without same-origin access: it cannot touch the panel or its data, only talk through the bridge. The manifest's `"same_origin": true` field **is no longer granted** (it is ignored and a warning is logged): with `allow-same-origin` the frame could read the administration token and the panel DOM. **Web Bluetooth** is only available in the panel's **Bluetooth** section, which is not a frame; a package uses the `bluetooth.status` action to query the peripheral.

The `modules/` folder in LittleFS is reserved for the packages the user installs. Once installed they show up in the sidebar like any other section, and they are removed from **Settings → Installed modules**.

Two sections ship **built in** to the panel: their interface lives directly in `index.html`, `app.css` and `app.js` (there is no iframe or separate files), their descriptor is defined in C++ and they cannot be uninstalled. They are enabled and disabled from the **Modules** panel in Settings, like the rest:

- **IP cameras** (`cameras`): ONVIF discovery over WS-Discovery, profiles, snapshots (`GetSnapshotUri`), PTZ control and RTSP URL (`GetStreamUri`); plus plain HTTP cameras, the RTSP probe and the preview (the ESP32 captures an H.264 keyframe and the browser decodes it). The ESP32 does not decode video: playback stays in the browser.
- **Bluetooth** (`bluetooth`): BLE link with the phone, file transfer to the ESP32 and media player.

Both talk to the firmware through the action runtime (`POST /api/modules/{id}/invoke` with `{"action":…,"params":…}`), just like user packages, and keep their private data in `private/<id>/data/`, **outside the web root** (`/littlefs/private`): the file manager does not show them and they are only reachable with the panel token.

Their **documents** (the JSON files: the camera list, the allowed hosts, the Bluetooth cache and the playlist) are stored in **NVS**, like the scheduled tasks: one namespace per section (`sec_cameras`, `sec_bluetooth`) and a JSON blob under the `state` key. On boot, the firmware moves to NVS the documents left in LittleFS. Binary files (camera snapshots and the Bluetooth inbox) stay in `private/<id>/data/`.

The design, the API and the roadmap are in [`docs/MODULE_SYSTEM.md`](docs/MODULE_SYSTEM.md).

### Bluetooth (BLE)

The firmware can act as a **BLE peripheral** (NimBLE, without pairing) and expose a custom GATT service:

| Characteristic | UUID (suffix `7d8f000N-4e2b-4c9e-9c1a-1f0d2b3c4d5e`) | Use |
|---|---|---|
| Service | `0001` | Main device service. |
| Commands | `0002` | Write and notify: JSON commands and their responses. |
| Status | `0003` | Read and notify: link state and counters. |
| Files | `0004` | Write: JSON header `{"name","size"}` and binary chunks. |
| File list | `0005` | Read: files received by the ESP32. |

- The ESP32 advertises itself as `BLUETOOTH_DEVICE_NAME` (`ESP32 Admin` by default).
- Received files are stored in the section's private storage (`private/bluetooth/data/inbox`).
- **Web Bluetooth requires a secure context**: the link can only be established from the HTTPS tunnel or from `localhost`. Over the LAN IP the browser does not expose the API, even if the ESP32 is advertising.

It is enabled at build time with `BLUETOOTH_ENABLED=true`; with `false` the compiler removes the whole BLE path (0 B of flash).

### IP cameras (ONVIF and RTSP)

The **IP cameras** module works with three camera types: `http` (an image or an MJPEG stream), `onvif` and `rtsp`. The ESP32 **does not decode video**: it discovers, queries and takes snapshots; live playback stays in the browser.

| Piece | Where it runs | What it does |
|---|---|---|
| `camera.discover` | firmware | WS-Discovery over UDP: sends a `Probe` to the multicast group `239.255.255.250:3702` **and to the broadcast address** `255.255.255.255:3702` (some cameras only answer the broadcast) and collects the `XAddrs` of the cameras that respond. |
| `camera.rtsp_probe` | firmware | RTSP probe: `OPTIONS` and `DESCRIBE`, with **Basic** or **Digest** authentication (own MD5), and SDP parsing (codec, resolution, frame rate, transport). |
| `camera.capture` | firmware | **Keyframe** capture: `DESCRIBE`, `SETUP` (RTP over interleaved TCP), `PLAY` and reconstruction of the H.264 stream in Annex-B up to the first IDR NAL. The file is stored in the section's private storage. |
| ONVIF (SOAP) | the panel section (JavaScript) | `GetServices`, `GetProfiles`, `GetStreamUri`, `GetSnapshotUri` and PTZ control (`ContinuousMove`, `ContinuousZoom`, `Stop`), all through the runtime's `http.request` action. |
| Preview | the panel section (JavaScript) | Downloads the captured keyframe and decodes it with **WebCodecs** (`VideoDecoder`): the NAL is passed in AVCC format and the `avcC` description is built from the stream's own SPS and PPS. |

- ONVIF SOAP authenticates with **WS-Security UsernameToken** (`PasswordDigest` with SHA-1). The seal is computed in pure JavaScript because `crypto.subtle` does not exist in a non-secure context (the panel served over the LAN IP). Cameras that demand HTTP Basic/Digest authentication on the SOAP request itself are not supported: the module says so with a clear message.
- Discovery, the RTSP probe and the capture live in the firmware (`src/camera/camera_service.cpp`) because they need raw multicast UDP and TCP sockets, which do not fit in the `http.request` action.
- RTSP digest uses an MD5 implemented inside the service: mbedtls 4.x only exposes MD5 as a private API and the PSA hash is not reliable on this ESP32.
- Snapshots are downloaded with `http.request` (`binary` + `save_as`) into the section's private storage and displayed as data URLs: the image never goes through the ESP32's memory. The panel keeps only the latest snapshot of each camera: older ones are deleted before saving a new one so the flash does not fill up unnoticed.
- When an ONVIF camera is added, the panel **captures its first snapshot** and paints it on the card. If the camera does not deliver it (its service answers with an error), the card and the status show the reason instead of keeping the "No image" placeholder.
- Discovery can take up to **6 s**: the second camera answered 2.8 s after the probe.
- Each camera keeps its credentials in its own private configuration; the ESP32 only downloads from the **allowed hosts** stored by the section.

#### Preview (H.264 keyframe)

The **Preview** button of each RTSP or ONVIF camera asks the ESP32 for a keyframe and paints it on the card:

1. The firmware opens the RTSP session (`SETUP` with `Transport: RTP/AVP/TCP;unicast;interleaved=0-1`) and rebuilds the stream in **Annex-B** using the same criteria as `ffmpeg` (`rtpdec_h264`): single NAL units and aggregates (STAP-A) are copied as-is and fragments (FU-A) are joined by rewriting the NAL header. Some cameras put the Annex-B start code **inside** the fragments, so the keyframe is detected by the start code, not by the fragment type.
2. The capture stops at the first **IDR** NAL and is saved to `private/cameras/data/capturas/<name>.h264` (limit: **160 KiB**; a 720p IDR takes about 115 KiB).
3. The browser downloads the file, reads the SPS and PPS, assembles the `avcC` description and decodes the frame with `VideoDecoder`; the image is painted on a `<canvas>`.

- Captures are **transient**: the panel deletes the file as soon as it has downloaded it and the firmware deletes the previous H.264 captures before capturing another one, so flash does not fill up (only the last one remains).
- The capture occupies the server's HTTP task for about **2–4 s** (same as the RTSP probe).
- If the browser does not support WebCodecs, the panel says so and does nothing else.

### Interface language

The panel speaks Spanish, English and Portuguese. The language is chosen in **Settings → Language** and stored in NVS (`settings` / `locale`), so the device keeps the preference across reboots.

- The value stored on the device wins: when the page loads, the panel queries `GET /api/settings/locale` and adopts that language.
- `localStorage` keeps the last used language as a cache, so the interface does not flash in Spanish before the device answers.
- The HTML keeps the Spanish text as fallback content: if the dictionary lacks a key, the original text is shown and the panel remains usable.
- The dictionary and the runtime (`t()`, `applyTranslations()`) live inside `src/assets/js/app.js`, with no extra files, so already provisioned devices keep working.

### Terminal

The **Terminal** module exposes a console with a subset of diagnostic commands. **There is no shell behind it**: the line is split into words and dispatched to a closed list of commands, so the device never hands the line to a system interpreter. Pipes, redirections, wildcards and variable substitution are not supported.

| Command | What it does |
|---|---|
| `help` | Lists the supported commands. |
| `echo <text>` | Repeats the given text. |
| `clear` | Clears the screen (applied by the interface). |
| `uptime` | Uptime and CPU frequency. |
| `memory` | Total, free and minimum heap and largest block; PSRAM if present. |
| `disk` | LittleFS usage. |
| `system` | Chip, revision, cores, CPU load, flash and tasks. |
| `tasks` | Number of FreeRTOS tasks. |
| `partitions` | Flash partition map. |
| `ls [path]` | Lists the contents of a folder. |
| `cat <path>` | Shows a file (2 KB maximum). |
| `mkdir <path>` | Creates a folder. |
| `rm <path>` | Deletes a file or folder (system assets are protected). |
| `modules` | State of the panel modules. |
| `schedules` | Configured scheduled tasks. |
| `timezone` | Scheduler timezone offset. |
| `locale` | Interface language. |
| `date` | Device date and time. |
| `version` | ESP-IDF version the firmware was built with. |

The API is **protected** with the same Bearer token as the rest of the panel and answers `403 module_disabled` if the Terminal module is disabled.

### Records (SQLite)

The **Records** module stores rows in a real SQLite database, embedded in the firmware as its own component (`components/esp32_sqlite`). The database lives on a **separate FAT partition** (`db`, 512 KiB) mounted at `/db`, with the data file at `/db/records.db`. Being outside the web root, it cannot be published or downloaded from the file explorer.

#### Why the database is not in LittleFS

The first version kept `records.db` inside LittleFS and was unusable: LittleFS is *copy-on-write*, so **every random write copies the rest of the file**. An `UPDATE` on an 88 KiB database took 3.4 s and the cost grew with the database size; with hundreds of rows the module hung and the filesystem was corrupted when it filled up.

The solution is a FAT partition with *wear-levelling* (`esp_vfs_fat_spiflash_mount_rw_wl`): writes go straight to the sector and wear-levelling spreads the wear across the flash blocks. The FAT volume uses 4096 B sectors, the same size as the wear-levelling sector.

| Partition | Before (LittleFS) | Now (FAT + wear-levelling) |
|---|---|---|
| 4 KiB write | copies the rest of the file | writes only the sector |
| `UPDATE` of one row | 3.4 s (and growing) | ~0.9 s |
| Table migration | 4.8 s | ~1.9 s |
| Power-loss integrity | gets corrupted | rollback journal on disk |

SQLite's VFS on top of FAT is custom (`components/esp32_sqlite/sqlite_flash_vfs.c`) because the ESP-IDF one does not work: when reading past the end of the file, `vfs_fat_pread` leaves the pointer at the end and the rest comes back as `0xFF`, which SQLite interprets as a corrupt header ("file is not a database"). The custom VFS checks the size with `fstat` before reading and returns `SQLITE_IOERR_SHORT_READ` when the offset is out of range.

#### Journal mode and transactions

- `journal_mode=PERSIST`: the rollback journal is kept **on disk**, so a power loss in the middle of a transaction leaves the database consistent. In `PERSIST` mode the journal file is created once and reused, so it does not have to be deleted at the end of each transaction (deleting long-named files —`records.db-journal`— on this FAT is fragile).
- `synchronous=NORMAL` and `temp_store=MEMORY`: the modified page is synced at the end of the transaction.
- Every CRUD operation is wrapped in **one explicit transaction** (`BEGIN IMMEDIATE` … `COMMIT`). Without it SQLite opens and closes a transaction per statement, and each one pays its journal and sync: on FAT that more than doubled the cost of creating or editing a table.

#### Custom tables

Besides the fixed `records` table, the user can create their own tables with the fields they need (text, number, boolean and date) and manage them from **Records → Custom tables**:

- Each table has a name, a description and up to 8 fields; each field has a name, a type and whether it is required.
- Editing a table's fields **migrates** the schema: the new table is created with the data copied over and the previous version is kept, without losing rows.
- Limits: 8 tables, 8 fields per table, 500 rows per table and 256 characters per text value.
- Rows are listed **paginated** (`limit`/`offset`, 100 per page), so tables with up to 500 rows can be browsed.

The schema of the custom tables is stored in SQLite (`record_tables` and `record_table_fields`) and each table's data in its own physical table (`rt_<id>_<version>`), with columns `c1`, `c2`…: the logical definition (name and type of each field) lives in the schema, not in the column names.

#### Backups

**Records → Backup** lets you download the device database and restore a previous copy.

- **Download** (`GET /api/database/backup`): the `/db/records.db` file is copied with the service mutex held, so the content always corresponds to a consistent database. The response is binary (`application/octet-stream`) with `Content-Disposition: attachment` and the name `records-YYYYMMDD-HHMMSS.db`; if the clock is not yet synchronized by SNTP, the name is `records.db`. It is sent in chunks (`Transfer-Encoding: chunked`), without `Content-Length`.
- **Restore** (`POST /api/database/restore`): the body is the binary backup. The upload is first stored in `/db/restore-upload.db` and then the live database is replaced.

The restore process, in detail:

1. The file **structure** is checked (`SQLite format 3` header, valid page size and page count consistent with the size). If it does not pass, the current database stays untouched and the API answers `400 invalid_backup`.
2. The connection is closed and the `records.db-journal` journal is deleted, since it belongs to the previous database.
3. The current database is moved aside with a **rename** to `/db/records.previous` (it takes no space: it is the same file) and the uploaded copy is renamed to `/db/records.db`.
4. The restored database is opened with the service's normal connection. If it cannot be opened, the change is undone: the new database is deleted, `records.previous` is renamed back and the previous one is reopened.
5. If everything works, `records.previous` is deleted.

The backup is **not validated with a second SQLite connection**: the library is compiled without thread support (`SQLITE_THREADSAFE=0`) and the service guarantees a single active connection. Opening the copy in parallel caused a Guru Meditation (`Core 1 LoadProhibited`) inside `btreeCursor`. That is why validation relies on the file structure and, if the content is corrupt, it is detected when opening the restored database, which is the moment when it can be rolled back without losing data.

If the device powers off between the two renames, it recovers on boot: if `records.db` is missing but `records.previous` exists, it is renamed back. The `restore-upload.db` temporary copy is deleted on boot, because an interrupted upload is useless.

Restoring needs free space on the partition: the backup size plus a 16 KiB reserve. If there is no room, the API answers `507 database_full`.

#### API

| Method | Path | Description |
|---|---|---|
| `GET` | `/api/records` | Lists the records of the fixed table. |
| `POST` | `/api/records` | Creates a record. |
| `GET/PUT/DELETE` | `/api/records/{id}` | Reads, updates and deletes a record. |
| `GET` | `/api/record-tables` | Lists the custom tables. |
| `POST` | `/api/record-tables` | Creates a custom table. |
| `GET` | `/api/record-tables/{id}` | Returns the definition of a custom table. |
| `PUT` | `/api/record-tables/{id}` | Edits the table (schema migration). |
| `DELETE` | `/api/record-tables/{id}` | Deletes the table and its rows. |
| `GET` | `/api/record-tables/{id}/rows?limit=&offset=` | Lists the rows of a table (paginated). |
| `POST` | `/api/record-tables/{id}/rows` | Inserts a row. |
| `GET` | `/api/record-tables/{id}/rows/{rowId}` | Returns a specific row. |
| `PUT` | `/api/record-tables/{id}/rows/{rowId}` | Updates a row. |
| `DELETE` | `/api/record-tables/{id}/rows/{rowId}` | Deletes a row. |
| `GET` | `/api/database` | Database status: size, free space, records and tables. |
| `GET` | `/api/database/backup` | Downloads the database as a `.db` file. |
| `POST` | `/api/database/restore` | Restores a backup (binary body). |

Errors: `400 invalid_record` / `400 invalid_table` / `400 invalid_row` / `400 invalid_backup`, `404 not_found`, `409 too_many_records` / `409 too_many_rows` / `409 too_many_tables`, `503 database_unavailable` and `507 database_full` (the 512 KiB partition is full).

#### Other details

- A single connection with a mutex: the HTTP server never conflicts with the other services.
- `records(id, name, category, quantity, notes, created_at, updated_at)` table with `PRAGMA user_version`; if the version changes, the table is recreated (SQLite is compiled without `ALTER TABLE`).
- Limits of the fixed table: 64-character name, 32-character category, 256-character notes, quantity between 0 and 1,000,000, 500 records in total and 100 per query.
- Queries use a single-threaded connection (`SQLITE_THREADSAFE=0`) and an 8 KB stack on the main task: the SQLite parser needs about 3.5 KB of stack.
- The library is compiled trimmed down (`SQLITE_OMIT_*`): no WAL, no `VACUUM`, no extension loading, no local date functions and no UTF-16.
- **Size limit**: the database cannot exceed 80 pages of 4 KiB (320 KiB) thanks to `PRAGMA max_page_count`. That always leaves room in the 512 KiB partition for the journal and the backups, and the error is a clear `507 database_full` instead of an inconsistent FAT volume.
- **Recovery**: if the partition becomes inconsistent (for example, after a power cut while SQLite was writing the journal) and the database cannot be opened, the firmware **formats the partition and retries**: the panel keeps working with an empty database instead of being left without one.
- The `db` partition formats itself on the first boot (`format_if_mount_failed = true`). To start from scratch, erase it before flashing:
  ```bash
  esptool.py erase-region 0x290000 0x80000
  ```

### Appearance and notifications

- **Settings → Appearance** lets you choose between the light and dark themes and among five accent colors (blue, green, violet, amber and pink). The preference is stored in `localStorage`, next to the theme, and applied when the page loads.
- Notifications and confirmations (deleting a task, a record or a file, creating a folder) use **SweetAlert2**. The library is served from `/js/sweetalert2.all.min.js`, that is, from the panel's own assets: the device needs no Internet access to show the dialogs. If the library is not available, the interface falls back to `window.confirm`, `window.prompt` and the panel's own notification.

## Target and validated hardware

- NodeMCU-32S or an equivalent ESP32 DevKit.
- Classic dual-core ESP32.
- 4 MB of flash.
- 320 KB of internal RAM.

The current version was validated on a NodeMCU-32S with an ESP32-D0WD-V3 revision 3.1, 4 MB BOYA flash and a CP2102 adapter at `/dev/ttyUSB0`.

The project does not use PSRAM, but the metrics detect it if it is added on a compatible variant.

## Configuration

Copy the template and edit the local values:

```bash
cd esp32-web-admin
cp .env.example .env
```

Available variables:

```dotenv
WIFI_SSID=my-network
WIFI_PASSWORD=my-password
HTTP_PORT=80
MAX_UPLOAD_BYTES=524288
ADMIN_TOKEN=
SITE_NAME=ESP32 Console
BLUETOOTH_ENABLED=false
BLUETOOTH_DEVICE_NAME=ESP32 Admin
PINGGY_ENABLED=false
PINGGY_HOST=free.pinggy.io
PINGGY_PORT=443
PINGGY_SSH_USER=http
PINGGY_SSH_PASSWORD=
PINGGY_BASIC_USER=
PINGGY_BASIC_PASSWORD=
PINGGY_HOST_KEY_FINGERPRINT=
```

- `WIFI_SSID`: network name; up to 32 UTF-8 bytes.
- `WIFI_PASSWORD`: password; up to 64 UTF-8 bytes. It can be empty for open networks.
- `HTTP_PORT`: server port, between 1 and 65535.
- `MAX_UPLOAD_BYTES`: per-file limit, up to 2 MiB.
- `ADMIN_TOKEN`: if empty, the API does not require authentication.
- `SITE_NAME`: site name; up to 48 UTF-8 bytes. It appears in the tab title, the sidebar brand and the terminal header.
- `BLUETOOTH_ENABLED`: enables the BLE peripheral. With `false` the compiler removes the BLE path from the binary.
- `BLUETOOTH_DEVICE_NAME`: name the ESP32 advertises over BLE; up to 29 bytes (the limit of the advertising field).
- `PINGGY_*`: configuration of the [remote tunnel](#remote-tunnel-pinggy). They are compiled into the firmware and cannot be changed at runtime.

The SSID and password limits are validated at build time. An invalid value stops the build without printing the contents of `.env`.

Process environment variables take precedence over the values in `.env`. The `scripts/load_env.py` script generates a private header under `.pio/build/`; it does not print the values.

> `.env` keeps secrets out of the repository, but the values end up compiled into the firmware and could be extracted from the binary. For production, move the configuration to encrypted NVS or to a secure provisioning mechanism.

## Access from outside the local network

The ESP32 does not open ports: it publishes the panel on the LAN and Internet access is solved with an outbound tunnel. The recommended option is to run `cloudflared` on any machine in the local network (Raspberry Pi, PC, NAS or container):

```bash
cloudflared tunnel --url http://ESP32_IP
```

- No port has to be opened on the router: the tunnel is the one that reaches out to the Internet.
- The ESP32 needs no firmware changes.
- Before exposing it, set `ADMIN_TOKEN` in `.env`, rebuild and flash: a Quick Tunnel is public and the token is the only thing protecting the panel.

Cloudflare Quick Tunnels are a testing tool (random URL that changes on restart, no SLA). For production, use a Cloudflare Tunnel with an account and domain, or alternatives such as Tailscale Funnel, ngrok or WireGuard on a VPS. The full analysis, the feasibility of implementing the edge client inside the ESP32 and the references are in [`docs/MODULE_SYSTEM.md`](docs/MODULE_SYSTEM.md).

## Remote tunnel (Pinggy)

If no machine is available on the local network, the ESP32 itself can publish the panel on the Internet. The firmware includes a purpose-built SSH client (`components/esp32_ssh/`) that keeps a **reverse SSH session** with `pinggy.io`: the device reaches out to the Internet, the remote server opens a channel for each incoming connection and the ESP32 forwards that traffic to its own HTTP server.

The public URL is announced in the SSH session and shown in **Settings → Remote tunnel**, together with a button to copy it and another to open it.

### Setup

Everything is configured in `.env` and compiled into the firmware. There is no control in the interface that pretends to change it at runtime: if it was not enabled at build time, the tunnel never opens.

```dotenv
ADMIN_TOKEN=a-long-random-token
PINGGY_ENABLED=true
PINGGY_HOST=free.pinggy.io
PINGGY_PORT=443
PINGGY_SSH_USER=http
PINGGY_SSH_PASSWORD=
PINGGY_BASIC_USER=user
PINGGY_BASIC_PASSWORD=a-long-password
PINGGY_HOST_KEY_FINGERPRINT=SHA256:nFd5rfJMGuZXvfeRzJ/BtT3TfksAxTWMajcrHRcI7AM
```

Then build and flash as usual.

Rules enforced by the build (`scripts/load_env.py`):

- `PINGGY_ENABLED=true` **requires** `PINGGY_BASIC_USER` and `PINGGY_BASIC_PASSWORD`: the public URL is protected with HTTP basic authentication.
- `PINGGY_ENABLED=true` **requires** `PINGGY_HOST_KEY_FINGERPRINT`: the client checks the server key and aborts the connection if it does not match. Without the fingerprint, a man in the middle could impersonate the server.
- `PINGGY_SSH_USER` cannot contain `:` and neither can `PINGGY_BASIC_USER` / `PINGGY_BASIC_PASSWORD`: those characters are protocol separators.
- `ADMIN_TOKEN` is **optional**: if empty, the panel does not ask for a token and the public URL is protected only by the tunnel's basic authentication. The build warns on screen and the firmware warns in the serial log.

The fingerprint of `free.pinggy.io`, verified on 27 October 2026, is `SHA256:nFd5rfJMGuZXvfeRzJ/BtT3TfksAxTWMajcrHRcI7AM`. If it changes, the tunnel will stop connecting and the serial log will explain why; update the variable and rebuild.

### Security

The public URL has the tunnel's basic authentication and, if `ADMIN_TOKEN` is configured, the panel token:

1. The basic authentication imposed by the tunnel (`PINGGY_BASIC_USER` / `PINGGY_BASIC_PASSWORD`): without it, the remote server answers `401`.
2. The panel administration token (`ADMIN_TOKEN`): it protects the API, which is what holds the sensitive information. If `ADMIN_TOKEN` is empty, this second layer does not exist and the panel is also open on the local network.

The panel token travels in its own header, `X-Admin-Token`, not in `Authorization`: the Pinggy proxy uses `Authorization` for its basic authentication and forwards the visitor's headers, so the browser cannot send both at once. The firmware accepts both (`X-Admin-Token` takes priority) so that `Authorization: Bearer` remains convenient on the LAN.

The forwarded port is bound **only on the Pinggy server's `localhost`**, just like the official OpenSSH client does with `-R0:localhost:8080`: the `tcpip-forward` requests the `localhost` address, not the empty string (which the server would interpret as `0.0.0.0`). That way the assigned port is not reachable from the Internet and is only accessed through the public URL, with its two authentication layers.

In addition, the tunnel only forwards to the local HTTP server; it does not give access to the serial console, the database partition or NVS.

### Security headers

All server responses carry `X-Content-Type-Options: nosniff`, `Cache-Control: no-store` and a set of security headers:

| Header | Value |
|---|---|
| `Content-Security-Policy` | `default-src 'self'` with `script-src 'self'`, `frame-ancestors 'self'` and without `object-src` or `base-uri`. Packages installed by the user may carry inline scripts, so their policy is the same but with `'unsafe-inline'` in `script-src`. |
| `X-Frame-Options` | `SAMEORIGIN` on the panel assets. It is not sent for installed packages: they are mounted in a sandboxed frame (opaque origin) and the inherited header could prevent them from loading; the protection comes from the CSP's `frame-ancestors`. |
| `Referrer-Policy` | `no-referrer` |
| `Permissions-Policy` | `bluetooth=(self), geolocation=(), microphone=()` |

Limitations:

- Pinggy's free tunnel expires after **60 minutes**. When it drops, the firmware reconnects on its own, but the **URL changes**: it has to be read again in the interface.
- Traffic is encrypted with SSH, but it terminates at the Pinggy server: it is a third-party service, not a replacement for your own VPN.
- If the Wi-Fi link is lost, the tunnel closes and is retried once the network is back.

### Status and diagnostics

`GET /api/tunnel` reports the tunnel state (see [API](#api)). The interface shows it in Settings and the serial log details each phase: TCP connection, key exchange, authentication, channel opening and forwarding.

The client uses mbedtls PSA Crypto with the SSH profile `ecdh-sha2-nistp256` + `rsa-sha2-256` + `aes128-ctr` + `hmac-sha2-256` and `none` compression. The flash cost is about **20 KB** (the crypto stack was already in the firmware because of the scheduler's TLS).

The tunnel was verified **on hardware** on 27 October 2026: key exchange with `free.pinggy.io` (fingerprint verified), password authentication, forwarding setup (`Pinggy assigned remote TCP port N`) and access to the public URL with `401` without credentials, `200` with the tunnel's basic authentication and `401` from the API without the panel token.

> `psa_verify_hash` is broken on this ESP32 with ESP-IDF 6.1 (mbedtls 4.1.0): it returns `-149` (`PSA_ERROR_INVALID_SIGNATURE`) even with valid vectors. The server's RSA signature is verified in `components/esp32_ssh/ssh_rsa.cpp`, with custom arithmetic over 32-bit limbs, validated against 24 vectors generated with Python.

## Build

PlatformIO Core 6.2 and the `platformio/espressif32 @ 8.0.0` platform are the versions pinned by this project:

```bash
/home/ramiro/.platformio/penv/bin/pio run
```

The build uses ESP-IDF 6.1.0 and produces:

- `firmware.bin` inside `.pio/build/nodemcu-32s/`.
- The partition map indicated in `partitions.csv`.

The last build validated on hardware uses **56,976 bytes of static RAM (17.4%)** and **2,125,063 bytes of flash (81.1% of the 2.5 MiB partition)** for the application with Bluetooth enabled; without BLE they are **52,680 B of RAM (16.1%)** and **1,966,687 B of flash (75.0%)**. The details of the optimizations are in [Resource usage](#resource-usage).

The TLS certificate bundle uses the full set of authorities (`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_FULL=y`, 145 roots) because the `api.trycloudflare.com` chain does not validate with the reduced set of 40 authorities. The IDF bundle does not include the *GlobalSign Root CA* anchor that closes that chain either, so it is added with `CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE=y` and `CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE_PATH="certs/globalsign_root_ca.pem"` (official copy from `secure.globalsign.com`, SHA-256 `EB:D4:10:40:E4:BB:3E:C7:42:C9:E3:81:D3:1E:F2:A4:1A:48:B6:68:5C:96:E7:CE:F3:C1:DF:6C:D4:33:1C:99`). The resulting bundle has 148 anchors; the flash cost is 384 bytes and anchoring is done by issuer name, so it takes **no** additional RAM.

The bundle has to be regenerated after touching the PEM (`rm -rf .pio/build/nodemcu-32s`) because it is compiled into the application.

## Troubleshooting: `ESP_ERR_HTTP_CONNECT`

Symptom: every HTTPS request from the scheduler ends with `ESP_ERR_HTTP_CONNECT` and `last_status_code: 0`. The serial monitor shows:

```text
esp-x509-crt-bundle: No matching trusted root certificate found
mbedtls_ssl_handshake returned -0x3000
HTTP_CLIENT: Connection failed, sock < 0
```

Cause: `esp_crt_bundle_attach` looks in the bundle for the authority whose **subject** matches the *issuer* of the received certificate. The chain of `api.trycloudflare.com` is:

```text
CN=trycloudflare.com
  └─ C=US, O=Google Trust Services, CN=WE1
       └─ C=US, O=Google Trust Services LLC, CN=GTS Root R4
            └─ C=BE, O=GlobalSign nv-sa, OU=Root CA, CN=GlobalSign Root CA   ← missing anchor
```

`GTS Root R4` arrives *cross-signed* by GlobalSign, and the classic `GlobalSign Root CA` root was retired from the NSS store: it is not in `cacrt_all.pem` (145 roots), nor in the reduced set of 40, nor in the current curl or certifi bundles. Without it, the handshake fails with `-0x3000` (`MBEDTLS_ERR_X509_CERT_VERIFY_FAILED`).

Applied fix: add that root to the bundle (`certs/globalsign_root_ca.pem`, see above). After the change, the serial monitor shows `esp-x509-crt-bundle: Certificate validated` and the request returns the real HTTP status code (405 on a `POST`-only endpoint, 200 on `www.cloudflare.com`).

Other cases that produce the same error and are **not** certificate problems:

- `getaddrinfo()` with `EAI_FAIL` (202): the name does not exist in DNS. This is the case of `h2.cftunnel.com` and `quic.cftunnel.com`, which are *SNI/ALPN* names and do not resolve; the real edge addresses are `region1.v2.argotunnel.com` and `region2.v2.argotunnel.com` (port 7844).
- `select() timeout` in `esp-tls` (issue espressif/esp-idf#12328): it happens if the lwIP or Wi-Fi buffers are reduced, because the Cloudflare chain (~3.5 KB) arrives in a single burst.

### Static validation of the web assets

```bash
python3 scripts/check_assets.py
```

The script validates the HTML, the identifier references between the HTML and the JavaScript, the internal anchors, the CSS syntax balance and the classes used by the script. It needs no browser. Bun can be used to check the JavaScript syntax:

```bash
bun build src/assets/js/app.js --target browser --outdir /tmp/opencode/js-check
```

### Minification and publishing of the assets

The assets published to LittleFS (and the ones embedded in the firmware) are **minified** to save space: HTML and CSS with `scripts/minify_assets.py` and JavaScript with `bun build --minify`.

```bash
# Minify the assets and show the size of each one
python3 scripts/minify_assets.py --out /tmp/opencode/minified

# Publish the minified assets to the device
python3 scripts/publish_assets.py --host 192.168.0.189
```

`publish_assets.py` reads `ADMIN_TOKEN` from the `.env` file (without showing it) and uploads `index.html`, `css/app.css`, `js/app.js` and `js/sweetalert2.all.min.js` with `PUT /api/files/...`. With the current assets the saving is close to 22% of the total (316 KB → 247 KB).

The same minifier is used in `scripts/load_env.py`, so the copy embedded in the factory image is minified too.

### Functional tests of the panel (without a browser)

The panel can be exercised automatically against a simulated DOM and a fake API. The test covers the folder listing, navigation by clicking the whole row, the breadcrumbs, uploading into the current folder, deleting and creating folders, the Terminal module, the Records module (including custom tables and their pagination), the SweetAlert2 notifications, the accent color and the three languages:

```bash
bun install
bun run check
```

`bun run check` chains the static validation, the syntax check, the functional tests against the original assets and the same tests against the **minified** assets, so that a minification that breaks the panel is caught before publishing.

The `happy-dom` dependency is development-only and is not part of the firmware.

## Flash and monitor

With the ESP32 connected over USB, specify the serial port if PlatformIO does not detect it:

```bash
/home/ramiro/.platformio/penv/bin/pio run --target upload --upload-port /dev/ttyUSB0
/home/ramiro/.platformio/penv/bin/pio device monitor --port /dev/ttyUSB0 --baud 115200
```

On the validated board the port is `/dev/ttyUSB0` and the monitor uses 115200 baud, 8-N-1.

PlatformIO's `upload` target does not include `phy_init_data.bin` by default. `sdkconfig.defaults` keeps the `phy_init` partition and enables `CONFIG_ESP_PHY_DEFAULT_INIT_IF_INVALID`, so ESP-IDF regenerates the initial PHY data if the partition is empty or damaged. That partition must not be removed from the flash map.

## Wi-Fi diagnostics

On startup, the service performs a general scan that includes hidden networks. If it does not find the configured SSID, it also runs a targeted scan. The monitor reports how many APs were detected, whether the configured SSID is visible, channel, authentication and RSSI, without publishing the names of neighboring networks.

On the validated board the `AR` policy was confirmed with channels 1–13, SSID visibility, WPA2 connection and DHCP address assignment.

For temporary local investigation, it can be built with `PLATFORMIO_BUILD_FLAGS='-D WIFI_DEBUG_LOG_SCAN_SSIDS'`. That option also prints the names of all detected networks and is not part of the normal build.

## Functional validation on hardware

The following was verified on the real board:

- Stable boot without panic or bootloop, with BOYA flash and automatic PHY recovery.
- Wi-Fi connection and access to the HTTP server.
- Correct responses from `/api/health`, `/api/system`, `/api/files`, `/api/modules`, `/api/schedules`, `/` and the static assets.
- Upload, replacement, download and deletion of files through the API.
- Download of a file from the manager (`GET /api/files/download`): attachment with the right name, `404` if it does not exist, `400 not_a_file` if it is a folder and `400 invalid_path` with invalid paths.
- Creation of nested folders, listing of their contents and recursive deletion.
- Publishing files inside a folder and serving the equivalent path (`/folder/file.txt`).
- `409 protected_file` when trying to delete `index.html`, `css/app.css`, `js/app.js` or the `css` and `js` folders.
- `409 protected_file` when listing, uploading or creating inside `private/` (the private data of the panel sections).
- `400 invalid_path` when rejecting paths with `..` or invalid segments.
- Persistence of content and listings in LittleFS after rebooting the ESP32.
- Persistence in NVS of the module state and the scheduled tasks after rebooting.
- SNTP synchronization with `pool.ntp.org` and computation of the next run of a cron task.
- Queued manual run (`202 Accepted`) and later logging of the response code.
- Enabling and disabling of modules through the API, with `403 module_disabled` on the APIs of the disabled module.
- Records module: creation, listing, editing, deletion and persistence of the records in SQLite after rebooting.
- Custom tables: creation, editing (schema migration keeping the rows), deletion and paginated listing of rows.
- Validations of the custom-table CRUD: invalid field type, table without fields, duplicated name, more than 8 fields, empty required field, invalid numeric or date values and the 500-row limit per table (`409 too_many_rows`).
- Persistence of the custom tables after rebooting (definition, version and rows).
- Backups: database download (correct SQLite header and schema), restore of a copy (the deleted record, the custom table and its row come back, and later changes disappear), subsequent writes on the restored database, rejection of an invalid copy with `400 invalid_backup` without touching the database and status (`GET /api/database`) with size and free space.
- Filesystem stability: 50 full cycles of creating a table, inserting, updating, reading and deleting rows (about 300 writes) without errors or corruption.
- Publishing of the minified assets and confirmation that the panel serves them from LittleFS.

> The [remote tunnel](#remote-tunnel-pinggy) was validated on the ESP32 hardware on 27 October 2026: key exchange against `free.pinggy.io` with fingerprint verification, password authentication, forwarding setup and access to the public URL with double authentication (see [Status and diagnostics](#status-and-diagnostics)).

## Scheduler

- Five-field cron expressions: `minute hour day-of-month month day-of-week`.
- Supported values: lists (`1,15`), ranges (`8-18`), steps (`*/15`), month aliases (`JAN`…`DEC`) and day aliases (`SUN`…`SAT`). Sunday is also accepted as `7`.
- Up to 8 tasks; the limit is reported with `409 too_many_tasks`.
- `GET`, `POST`, `PUT`, `PATCH` and `DELETE` methods; body up to 512 bytes and up to 4 HTTP headers.
- The base time is synchronized over SNTP; the offset from UTC is configured in Settings and stored in NVS. The panel shows it **in hours** (between -12 and 14, with 0.25 h fractions) and the firmware stores it in minutes (`-3` → `-180`).
- Tasks and their results are stored in NVS, in the `scheduler` namespace.
- If the "Scheduled tasks" module is disabled, the scheduler does not run automatic tasks and the API answers `403`.

## Toggleable modules

Settings includes a **Modules** panel with one switch per module:

- `metrics` (Overview), `files` (Files), `cron` (Scheduled tasks), `terminal` (Terminal) and `records` (Records) can be enabled or disabled.
- `settings` (Settings) is mandatory and cannot be disabled.
- The state is stored in NVS, in the `modules` namespace, and survives reboots.
- A disabled module is hidden from the sidebar and its API answers `403 module_disabled`.

The same panel allows **installing, updating and removing frontend packages** at runtime (see [Installable modules](#installable-modules)). Installed packages are managed from the catalog; the firmware sections (`cameras`, `bluetooth`) cannot be uninstalled.

The roadmap for extending the system (JavaScript or WASM runtimes, security and phases) is in [`docs/MODULE_SYSTEM.md`](docs/MODULE_SYSTEM.md).

## Partitions

| Partition | Offset | Size | Use |
|---|---:|---:|---|
| `nvs` | `0x9000` | 20 KiB | NVS |
| `phy_init` | `0xE000` | 4 KiB | RF calibration |
| `factory` | `0x10000` | 2.5 MiB | application |
| `db` | `0x290000` | 512 KiB | SQLite database (FAT with wear-levelling) |
| `littlefs` | `0x310000` | 896 KiB | web files |
| `coredump` | `0x3F0000` | 64 KiB | core dump |

The map has been rebalanced twice: the application went from 1.5 MiB to 2 MiB and then to **2.5 MiB** (to leave margin for the camera service and upcoming modules), 512 KiB were reserved for the database and LittleFS went down from 2.375 MiB to 1.375 MiB and then to **896 KiB**, which is still enough for the panel assets (about 343 KiB published).

**The current map moves `db` and `littlefs`**: the database goes from `0x210000` to `0x290000` and LittleFS from `0x290000` to `0x310000`. When migrating, flash the partition table and erase both affected regions: the old database (the records are lost, so download a backup first) and the old LittleFS contents, which now occupy the `db` partition:

```bash
# The old database (0x210000/0x80000) now falls inside "factory".
esptool.py erase-region 0x210000 0x80000
# LittleFS in its new position: it is erased and the assets are published again.
esptool.py erase-region 0x310000 0xE0000
```

The `db` partition formats itself on the first boot if it finds data that is not a valid FAT volume (the LittleFS leftovers at `0x290000`). To start from scratch it can also be erased by hand:

```bash
esptool.py erase-region 0x290000 0x80000
```

No OTA partitions are reserved. Adding them later requires changing the map and flashing the partition table again.

## Resource usage

Figures measured on the validated NodeMCU-32S (ESP32-D0WD-V3 rev 3.1, 4 MB of flash) with the current version:

| Resource | Value | Margin |
|---|---:|---:|
| Application flash (no BLE, no tunnel) | 1,968,835 B (75.1% of 2.5 MiB) | 652,605 B |
| Flash with the tunnel and Bluetooth enabled | 2,146,447 B (81.9%) | 474,993 B |
| Flash with Bluetooth (BLE) enabled | 2,127,247 B (81.1%) | 494,193 B |
| Static RAM (no BLE, no tunnel) | 52,688 B (16.1% of 320 KB) | 274,992 B |
| Static RAM (with BLE) | 56,984 B (17.4%) | 270,696 B |
| Free heap at runtime | ~211,000 B | — |
| All-time minimum heap | ~104,000 B | — |
| `db` partition | 512 KiB | FAT format of 124 sectors of 4 KiB |
| LittleFS | 896 KiB; ~440 KiB used (351 KiB of published assets) | ~456 KiB free |

The remote tunnel is not linked when `PINGGY_ENABLED` is disabled: the compiler removes the dead path and the cost is **0 B**. With the tunnel enabled, the application grows by **19,200 B** (the SSH client and the service wrapping it), with no increase in static RAM. The PSA Crypto stack was already in the firmware because of the scheduler's TLS, so the real cost of SSH is low.

Bluetooth is the largest item: the difference between the BLE build and the build without it is **158,412 B of flash** (2,127,247 − 1,968,835) and **4,296 B of static RAM**. It includes the NimBLE peripheral with its stack and the GATT service in C++ (the panel interface is embedded in both builds). With `BLUETOOTH_ENABLED=false` the compiler removes the whole path and the cost is **0 B**.

Integrating the IP cameras and Bluetooth sections into the panel (they used to be packages seeded in LittleFS) does not change the budget: the interface is still embedded in the application, but now it is part of `app.js` and `app.css`.

The camera service (WS-Discovery and the RTSP probe) with its own MD5 and the rewritten ONVIF module add about **34.5 KB of flash** compared to the previous build. That is why the application partition went from 2 MiB to **2.5 MiB**: with BLE enabled there are about **494 KB** of margin left, enough to add another service without touching the partition map again.

The usage reported by LittleFS (`esp_littlefs_info`) includes its own metadata blocks and the *copy-on-write* overhead: the published assets really take about **343 KiB** (`js/app.js` 178 KB, `js/sweetalert2.all.min.js` 77 KB, `css/app.css` 44 KB and `index.html` 43 KB) and the volume used on the board is around **440 KiB**.

What was done:

- **Rebalanced partitions**: the application went from 1.5 MiB to 2 MiB and then to 2.5 MiB, 512 KiB were reserved for the database and LittleFS went down from 2.375 MiB to 896 KiB.
- **Database out of LittleFS**: the `db` partition with FAT and wear-levelling removes the *copy-on-write* bottleneck of LittleFS (see [Records](#records-sqlite)).
- **Explicit transactions** in the SQLite CRUD: they halve the time of write operations.
- **Removed the `std::ostringstream` uses** in `cron_expression.cpp` and `scheduler_service.cpp`: they pulled in the whole `std::locale` machinery. −158 KB of flash and −4.5 KB of static RAM.
- **Adjusted stacks**: `main_task` 4096 → 8192 (the SQLite parser needs ~3.5 KB of stack), `tcpip_task` 3072 → 2560, HTTP server 6144 → 10240 (it serves SQLite and the database queries), Wi-Fi reconnect task 4096 → 3072.
- **Disabled** SoftAP (`CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n`), IPv6 in lwIP (`CONFIG_LWIP_IPV6=n`) and the bootloader log in `WARN` mode.
- `CONFIG_LIBC_NEWLIB` was discarded: it took 38 KB more than picolibc.
- **Minified assets** before embedding and publishing them: the panel takes 246,977 B instead of 315,650 B (−21.7%).

Multilingual support adds about 38 KB of flash and the web terminal about 30 KB (C++ service + panel and lists in the frontend): the dictionary and the runtime travel inside `src/assets/js/app.js`, which is embedded in the factory image. The RAM usage is irrelevant (everything is constant strings in flash) and the margin is still wide.

The Records module is the biggest flash consumer: the trimmed official SQLite 3.54.1 amalgamation (`SQLITE_OMIT_*`) takes about 290 KB of flash and uses no appreciable static RAM. The heap budget is still the scarce resource: ~211 KB free, with an all-time minimum of ~104 KB during database operations.

Limits that **should not** be touched:

- **lwIP TCP buffers** (`CONFIG_LWIP_TCP_WND_DEFAULT`, `CONFIG_LWIP_TCP_SND_BUF_DEFAULT`): lowering them to 2920 breaks the Cloudflare certificate chain, which arrives in a burst of ~3.5 KB.
- **Wi-Fi buffers** (`CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM`, `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM`, `CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM`): shrinking the pool causes the same TLS handshake failure. The IDF defaults are kept.

About the vendor specifications (448 KB of ROM, 520 KB of SRAM, 16 KB of RTC SRAM): on the original ESP32 the ROM is the manufacturer's *mask ROM* and is not used by the application, and the 520 KB of SRAM are split into 320 KB of DRAM, 64 KB of IRAM, 128 KB of instruction-fetch IRAM/DRAM and 16 KB of RTC. The budget really available to the firmware is therefore **~250 KB of heap** at runtime, which is the number that constrains any additional runtime.

## API

### `GET /api/health`

Public. Returns status, uptime and basic Wi-Fi data.

```bash
curl http://ESP32_IP/api/health
```

### `GET /api/system`

Returns CPU, RAM, PSRAM, flash, LittleFS, tasks and partitions.

```bash
curl http://ESP32_IP/api/system
```

### `GET /api/files`

Lists the contents of a LittleFS directory. Without parameters it returns the root.

```bash
curl http://ESP32_IP/api/files
curl "http://ESP32_IP/api/files?path=css"
```

```json
{
  "ok": true,
  "path": "css",
  "parent": "",
  "count": 2,
  "entries": [
    {
      "name": "app.css",
      "path": "css/app.css",
      "type": "file",
      "size": 33625,
      "modified_at": 1792997961,
      "protected": true
    },
    {
      "name": "tema",
      "path": "css/tema",
      "type": "directory",
      "size": 0,
      "modified_at": 0,
      "protected": false
    }
  ]
}
```

- `type` is `file` or `directory`; folders are returned before files.
- `protected` marks the system assets (`index.html`, `css/app.css`, `js/app.js`) and their folders (`css`, `js`).
- `404 not_found` if the directory does not exist and `400 not_a_directory` if the path is a file.
- The `path` parameter is a relative path with `/`; `..` and names with disallowed characters are rejected.

### `GET /api/files/download?path={path}`

Protected. Downloads a LittleFS file as an attachment. The interface uses it from the download button of each row in the file manager.

```bash
curl -H 'Authorization: Bearer YOUR_TOKEN' \
  -OJ "http://ESP32_IP/api/files/download?path=css/app.css"
```

- `Content-Disposition: attachment; filename="app.css"` and the `Content-Type` deduced from the extension.
- `404 not_found` if the file does not exist, `400 not_a_file` if the path is a folder and `400 invalid_path` if the path is not valid.
- The download **cannot** be a direct link in the browser: the API requires the Bearer token, so the frontend requests it with `fetch` and hands the content over as a blob.

### `POST /api/directories`

Creates a folder, including any missing parent folders.

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{"path":"project/sub"}' \
  http://ESP32_IP/api/directories
```

The name and the parent folder can also be sent separately:

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{"name":"sub","parent":"project"}' \
  http://ESP32_IP/api/directories
```

- `201 Created` with the created path.
- `409 already_exists` if an entry with that name already exists.
- `400 invalid_path` if the path is not valid.

### `PUT /api/files/{path}`

Uploads or replaces a file. The path is relative to the LittleFS root and may include folders; parent folders are created if they do not exist. The body is the binary content of the file.

```bash
curl --upload-file ./app.css \
  -X PUT http://ESP32_IP/api/files/css/app.css
```

**Any file type is accepted**: there is no extension allowlist. The name may or may not include an extension (`LICENSE`, `Makefile` or `data.bin` are valid). The only restrictions are:

- `400 invalid_name` if the name has disallowed characters, is empty, is hidden (starts with `.`) or ends in `.`.
- `400 invalid_path` if the path contains `..` or disallowed characters.
- `413 file_too_large` if the file exceeds `MAX_UPLOAD_BYTES` (512 KB by default, configurable in `.env`).

The write goes first to a temporary file and is published with `rename`, so an interrupted upload never leaves a partial final asset.

When serving files, the server deduces the `Content-Type` from the extension. Known types (HTML, CSS, JS, JSON, SVG, PNG, JPEG, GIF, WebP, ICO, TXT and WOFF2) get their real type; everything else is served as `application/octet-stream`, so the browser downloads them instead of interpreting them.

### `DELETE /api/files/{path}`

Deletes a file or a folder. If it is a folder, the deletion is recursive.

```bash
curl -X DELETE http://ESP32_IP/api/files/css/app.css
curl -X DELETE http://ESP32_IP/api/files/project
```

System assets are protected: deleting `index.html`, `css/app.css`, `js/app.js`, `js/sweetalert2.all.min.js`, `css` or `js` answers `409 protected_file`. Deleting a folder that contains a protected asset is rejected too. The `modules/` (user packages) and `private/` (data of the panel sections, which live outside the web root) folders are also protected: they are not listed, uploaded or deleted from the file manager.

### Static assets

The web server paths map 1:1 to the filesystem:

```text
/                       -> index.html
/css/app.css            -> css/app.css
/js/app.js              -> js/app.js
/js/sweetalert2.all.min.js -> js/sweetalert2.all.min.js
/my_folder/file.txt     -> my_folder/file.txt
```

If a system asset is missing from LittleFS, the server answers with the equivalent embedded copy.

### `GET /api/modules`

Returns the module catalog with its current state: the panel's fixed modules (`origin: "builtin"`, without `required`) and the installed packages (`origin: "installed"`), with their permissions, their limits and their `same_origin` field (always `false`: a module frame never shares the panel's origin).

```bash
curl http://ESP32_IP/api/modules
```

```json
{
  "ok": true,
  "count": 8,
  "modules": [
    {"id": "metrics", "label": "Resumen", "required": false, "enabled": true, "origin": "builtin"},
    {"id": "files", "label": "Archivos", "required": false, "enabled": true, "origin": "builtin"},
    {"id": "cron", "label": "Tareas programadas", "required": false, "enabled": true, "origin": "builtin"},
    {"id": "terminal", "label": "Terminal", "required": false, "enabled": true, "origin": "builtin"},
    {"id": "records", "label": "Registros", "required": false, "enabled": true, "origin": "builtin"},
    {"id": "settings", "label": "Configuración", "required": true, "enabled": true, "origin": "builtin"},
    {
      "id": "bluetooth",
      "label": "Bluetooth",
      "version": "1.0.0",
      "entry": "index.html",
      "enabled": true,
      "origin": "builtin",
      "permissions": {"storage": true, "http": false, "bluetooth": true},
      "same_origin": false
    }
  ]
}
```

### `GET /api/modules/catalog`

Lists the **installed packages** (the ones that can be updated or removed). The firmware's built-in sections do not appear here: they cannot be uninstalled.

```bash
curl http://ESP32_IP/api/modules/catalog
```

### `POST /api/modules/install`

Registers a package already uploaded to the device. The full flow is:

1. The browser opens the ZIP, normalizes it and uploads each file with
   `PUT /api/files/modules/{id}/{path}` (binary body). The firmware does not
   need to unzip anything: there is no ZIP library in flash.
2. `POST /api/modules/install` with `{"id": "my-module"}` validates the
   `module.json` manifest, checks that the declared files exist and registers
   the module. It answers `201 Created` with its descriptor.

```bash
# 1. Upload the package files
curl -X PUT --data-binary @module.json \
  -H 'Content-Type: application/octet-stream' \
  http://ESP32_IP/api/files/modules/my-module/module.json

# 2. Register the module
curl -X POST -H 'Content-Type: application/json' \
  -d '{"id":"my-module"}' \
  http://ESP32_IP/api/modules/install
```

Errors: `400 invalid_module` (invalid identifier), `409 already_installed` (a package with that `id` already exists), `400 invalid_manifest` (wrong manifest or declared files that do not exist) and `404 package_not_found` (the package files have not been uploaded).

### `GET/PUT/DELETE /api/modules/{id}`

Reads a module descriptor, revalidates its manifest after updating its files or uninstalls it (also deleting its private data). The firmware's built-in sections answer `403 builtin_module` when uninstalled.

### `GET /api/modules/{id}/asset?path={path}`

Serves a file from a module's **private directory**. The path is relative to that directory (`modules/{id}/data/` for packages and `private/{id}/data/` for the panel sections) and the firmware resolves it: it cannot escape it (`..`, absolute paths or hidden components are rejected with `400 invalid_path`). A module without the `storage` permission gets `403 module_permission_denied`, and a disabled one gets `403 module_disabled`.

This is the route used by the bridge's `asset` action: the browser requests the asset from the firmware and turns it into a data URL, without the ESP32 having to keep the file in memory.

```bash
curl 'http://ESP32_IP/api/modules/thermostat/asset?path=captures%2Fphoto.jpg'
```

### `POST /api/modules/{id}/enable`, `/disable` and `/invoke`

Enables, disables or runs an action of a module. The available actions are `storage.list`, `storage.read`, `storage.write`, `storage.delete`, `http.request`, `metrics.read`, `schedule.list`, `log.write` and `bluetooth.status`; each one requires the corresponding permission in the manifest (`403 module_permission_denied` if missing).

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{"action":"bluetooth.status"}' \
  http://ESP32_IP/api/modules/bluetooth/invoke
```

```json
{
  "ok": true,
  "result": {
    "state": "advertising",
    "advertising": true,
    "connected": false,
    "device_name": "ESP32 Admin",
    "files_received": 0,
    "bytes_received": 0,
    "maximum_chunk_bytes": 20,
    "service_uuid": "7d8f0001-4e2b-4c9e-9c1a-1f0d2b3c4d5e"
  }
}
```

### `PUT /api/modules`

Enables or disables modules. Only the given modules are modified.

```bash
curl -X PUT -H 'Content-Type: application/json' \
  -d '{"modules":{"cron":false}}' \
  http://ESP32_IP/api/modules
```

- `404 unknown_module` if the identifier does not exist.
- `400 required_module` if trying to disable a mandatory module.
- `400 invalid_modules` if the body is not an object of booleans.

### `GET /api/settings/locale`

Public. Returns the interface language and the available languages. It requires no token because the interface must be able to know the language before the administrator enters the token.

```bash
curl http://ESP32_IP/api/settings/locale
```

```json
{
  "ok": true,
  "locale": "es",
  "available": ["es", "en", "pt"]
}
```

### `PUT /api/settings/locale`

Changes the interface language and stores it in NVS. **Protected**: it requires the Bearer token if the firmware has `ADMIN_TOKEN` configured.

```bash
curl -X PUT -H 'Content-Type: application/json' \
  -d '{"locale":"en"}' \
  http://ESP32_IP/api/settings/locale
```

- `400 invalid_locale` if the `locale` key is missing or the language is not among the available ones.
- `500 storage_error` if NVS cannot store the preference.

### `GET /api/schedules`

Returns the scheduled tasks, the device time and the applied offset.

```bash
curl http://ESP32_IP/api/schedules
```

### `POST /api/schedules`

Creates a scheduled task.

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{
        "name": "Query sensor",
        "url": "https://example.com/api/data",
        "method": "POST",
        "body": "{\"id\":1}",
        "cron_expression": "*/15 * * * *",
        "enabled": true,
        "headers": [{"name": "Content-Type", "value": "application/json"}]
      }' \
  http://ESP32_IP/api/schedules
```

Headers can also be sent as an object: `{"Content-Type":"application/json"}`.

### `PUT /api/schedules/{id}` and `DELETE /api/schedules/{id}`

Update or delete a task. `PUT` replaces all the fields of the task.

### `POST /api/schedules/{id}/run`

Queues a manual run and answers `202 Accepted` without blocking the HTTP server. The result is recorded in the task and can be read with `GET /api/schedules`.

```bash
curl -X POST http://ESP32_IP/api/schedules/1/run
```

### `GET /api/scheduler/settings` and `PUT /api/scheduler/settings`

Reads or updates the scheduler timezone offset, in minutes from UTC. The panel asks for it in **hours** (`-3` for Argentina) and converts to minutes when saving.

```bash
curl -X PUT -H 'Content-Type: application/json' \
  -d '{"timezone_offset_minutes":-180}' \
  http://ESP32_IP/api/scheduler/settings
```

### `GET /api/terminal`

Protected. Returns the list of commands supported by the terminal, with the translation key of each description so the interface can show it in the active language.

```bash
curl -H 'Authorization: Bearer YOUR_TOKEN' http://ESP32_IP/api/terminal
```

```json
{
  "ok": true,
  "commands": [
    {"name": "help", "description_key": "cmd_help"},
    {"name": "ls [path]", "description_key": "cmd_ls"}
  ]
}
```

### `POST /api/terminal`

Protected. Runs a command line and returns its output.

```bash
curl -X POST -H 'Content-Type: application/json' \
  -H 'Authorization: Bearer YOUR_TOKEN' \
  -d '{"command":"uptime"}' \
  http://ESP32_IP/api/terminal
```

```json
{
  "ok": true,
  "exit_code": 0,
  "output": "Up 3d 4h 5m 6s\nCores: 2 at 160 MHz",
  "clear": false
}
```

- `400 invalid_command` if the `command` key is missing.
- `403 module_disabled` if the Terminal module is disabled.
- `ok: false` and `exit_code: 1` when the command does not exist or cannot be run.

### `GET /api/records`

Protected. Returns the records stored in the SQLite database.

```bash
curl -H 'Authorization: Bearer YOUR_TOKEN' http://ESP32_IP/api/records
```

```json
{
  "ok": true,
  "count": 1,
  "records": [
    {
      "id": 1,
      "name": "Outdoor sensor",
      "category": "Sensors",
      "quantity": 3,
      "notes": "Measured every hour",
      "created_at": 1793020024,
      "updated_at": 1793020024
    }
  ]
}
```

### `POST /api/records`

Protected. Creates a record.

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{"name":"Outdoor sensor","category":"Sensors","quantity":3,"notes":"Measured every hour"}' \
  http://ESP32_IP/api/records
```

- `400 invalid_record` if the name is missing, a text exceeds its maximum length or the quantity is out of range.
- `409 too_many_records` if the limit of 500 records is reached.
- `503 database_unavailable` if the database could not be opened.

### `GET /api/records/{id}`, `PUT /api/records/{id}` and `DELETE /api/records/{id}`

Protected. Read, update and delete a record. `404 not_found` if the identifier does not exist.

### Custom tables

Protected. The endpoint table is in [Records (SQLite)](#api). In short:

```bash
# Create a custom table
curl -X POST -H 'Content-Type: application/json' \
  -d '{"name":"Inventory","description":"","fields":[{"name":"Product","type":"text","required":true},{"name":"Quantity","type":"number"}]}' \
  http://ESP32_IP/api/record-tables

# List its rows (100 per page)
curl "http://ESP32_IP/api/record-tables/1/rows?limit=100&offset=0"
```

```json
{
  "ok": true,
  "count": 2,
  "total": 150,
  "limit": 100,
  "offset": 0,
  "rows": [
    {"id": 150, "values": ["Keyboard", "3"], "created_at": 1793044586, "updated_at": 1793044586}
  ]
}
```

- `limit` is clamped to 500 and `offset` to 500; missing, invalid or negative values use the default (100 and 0).
- Rows are returned from newest to oldest.
- Lists are sent **in chunks** (`Transfer-Encoding: chunked`): with hundreds of rows, building the whole JSON in memory would exhaust the ESP32 heap and the request would fail without a response.
- `400 invalid_table` / `400 invalid_row` if the definition or the values are not valid, `404 not_found` if the table or row does not exist, `409 too_many_tables` / `409 too_many_rows` if a limit is exceeded and `507 database_full` if the database partition is full.

### Database backups

Protected. The endpoint table is in [Records (SQLite)](#api). In short:

```bash
# Database status
curl -H 'Authorization: Bearer YOUR_TOKEN' http://ESP32_IP/api/database

# Download the backup (records-YYYYMMDD-HHMMSS.db file)
curl -H 'Authorization: Bearer YOUR_TOKEN' \
  -o backup.db http://ESP32_IP/api/database/backup

# Restore a backup
curl -X POST -H 'Authorization: Bearer YOUR_TOKEN' \
  -H 'Content-Type: application/octet-stream' \
  --data-binary @backup.db http://ESP32_IP/api/database/restore
```

```json
{
  "ok": true,
  "size": 69632,
  "free_bytes": 339968,
  "records": 12,
  "tables": 2
}
```

- The download is binary and sent in chunks (`Transfer-Encoding: chunked`), with `Content-Disposition: attachment`.
- The restore accepts the raw binary body (`Content-Type: application/octet-stream`) and answers `{"ok": true, "restored": true, "size": 69632}`.
- `400 invalid_backup` if the file is not a valid SQLite database, `400 incomplete_upload` if the upload is cut short, `413 backup_too_large` if it exceeds 512 KiB and `507 database_full` if there is no room on the partition.
- Restoring **replaces** all the data: it is the operation behind the panel's "Restore backup" button, after confirmation.

### `GET /api/tunnel`

Protected. Returns the state of the [remote tunnel](#remote-tunnel-pinggy).

```bash
curl -H 'Authorization: Bearer YOUR_TOKEN' http://ESP32_IP/api/tunnel
```

```json
{
  "ok": true,
  "enabled": true,
  "state": "connected",
  "url": "https://aabbcc.a.free.pinggy.io",
  "attempts": 2,
  "last_error": ""
}
```

- `enabled`: whether the tunnel was compiled in enabled (`PINGGY_ENABLED`).
- `state`: `disabled`, `starting`, `connected`, `reconnecting` or `stopped`.
- `url`: the public URL. It only has a value while the state is `connected`; it changes on reconnect.
- `attempts`: number of connection attempts since boot.
- `last_error`: name of the last ESP-IDF error (`ESP_ERR_TIMEOUT`, ...). It is not translatable text: it is meant for diagnostics.

## Authentication

If `ADMIN_TOKEN` has a value, these operations require the token in one of these two headers:

```http
X-Admin-Token: YOUR_TOKEN
```

```http
Authorization: Bearer YOUR_TOKEN
```

`X-Admin-Token` is the one used by the interface: through the Pinggy tunnel the `Authorization` header is consumed by the proxy for its basic authentication and the browser cannot send both at once. The firmware accepts both and compares the value in constant time.

Protected are `GET /api/system`, `GET /api/files`, `GET /api/files/download`, `PUT /api/files/*`, `DELETE /api/files/*`, `POST /api/directories`, `GET/PUT /api/modules`, `GET/POST/PUT/DELETE /api/schedules*`, `GET/PUT /api/scheduler/settings`, `GET/POST /api/terminal`, `GET/POST/PUT/DELETE /api/records*`, `GET/POST/PUT/DELETE /api/record-tables*`, `GET /api/database`, `GET /api/database/backup`, `POST /api/database/restore`, `GET /api/tunnel` and `PUT /api/settings/locale`. `GET /api/health`, `GET /api/settings/locale` and the static assets remain public.

```bash
curl -H 'X-Admin-Token: YOUR_TOKEN' \
  http://ESP32_IP/api/files
```

The interface stores the token only in the `sessionStorage` of the current tab.

`GET /api/health` reports whether the API requires a token (`authentication_required`). If it does not, the panel **does not ask for the token**: the Settings field is disabled and the panel states that the firmware does not need one.

## Structure

```text
src/
├── main.cpp
├── app_config.h
├── assets/
│   ├── index.html                includes the cameras and bluetooth sections
│   ├── css/app.css
│   └── js/
│       ├── app.js
│       └── sweetalert2.all.min.js
├── bluetooth/
│   ├── bluetooth_service.h
│   └── bluetooth_service.cpp  BLE peripheral (NimBLE) with a custom GATT service
├── camera/
│   ├── camera_service.h
│   └── camera_service.cpp     ONVIF discovery, RTSP probe and H.264 keyframe capture
├── database/
│   ├── database_service.h
│   └── database_service.cpp
├── modules/
│   ├── module_service.h
│   ├── module_service.cpp     registry of the panel's fixed modules
│   ├── module_catalog.h
│   ├── module_catalog.cpp     package and native section catalog: manifest, permissions, NVS
│   ├── module_runtime.h
│   └── module_runtime.cpp     limited actions a module can request
├── network/
│   ├── wifi_service.h
│   ├── wifi_service.cpp
│   ├── tunnel_service.h
│   └── tunnel_service.cpp
├── scheduler/
│   ├── cron_expression.h
│   ├── cron_expression.cpp
│   ├── scheduler_service.h
│   └── scheduler_service.cpp
├── settings/
│   ├── settings_service.h
│   └── settings_service.cpp
├── terminal/
│   ├── terminal_service.h
│   └── terminal_service.cpp
├── storage/
│   ├── filesystem_service.h
│   └── filesystem_service.cpp
├── system/
│   ├── system_metrics.h
│   └── system_metrics.cpp
└── http/
    ├── http_server.h
    └── http_server.cpp

components/
├── esp32_sqlite/          official SQLite amalgamation + custom VFS over FAT
│   ├── CMakeLists.txt
│   ├── sqlite3.c
│   ├── sqlite3.h
│   └── sqlite_flash_vfs.c  SQLite POSIX VFS for the FAT partition
└── esp32_ssh/             minimal SSH client for the Pinggy reverse tunnel
    ├── CMakeLists.txt
    ├── include/
    │   └── ssh_client.h    client configuration and entry point
    ├── ssh_client.cpp      authentication, port forwarding and TCP proxy
    ├── ssh_crypto.h        PSA Crypto: ECDH, RSA, AES-CTR, HMAC-SHA256
    ├── ssh_crypto.cpp
    ├── ssh_transport.h     SSH packet framing and channel management
    ├── ssh_transport.cpp
    └── ssh_kex.cpp         key exchange and signature verification

scripts/
├── load_env.py             loads .env and generates the embedded headers
├── minify_assets.py        minifies HTML, CSS and JavaScript
├── publish_assets.py       publishes the minified assets to the device
├── check_assets.py         static validation of the assets
└── check_files_panel.js    functional tests against a simulated DOM

docs/
└── MODULE_SYSTEM.md
```

The services are separated so the interface can evolve without coupling the metrics, Wi-Fi, modules or storage logic to the HTTP server.

Project conventions: **headers** use the `.h` extension and **sources** `.cpp`. The files generated by `scripts/load_env.py` (`app_config_generated.h` and `embedded_assets.h`) follow the same convention.

## Notes on the current version

- Files are organized under `/littlefs/www` with relative paths and folders; the system assets live in `index.html`, `css/app.css`, `js/app.js` and `js/sweetalert2.all.min.js`.
- **Any file type is published**: there is no extension allowlist. The only limit is size (512 KB per file, `MAX_UPLOAD_BYTES`).
- Paths with `..`, hidden components, control characters and file names with disallowed characters are rejected.
- The database is **not** in LittleFS: it lives on the `db` partition (FAT with wear-levelling) and is mounted at `/db`. LittleFS keeps the web files.
- The site name comes from `SITE_NAME` (environment variable, with a default value) and is applied to the tab title, the sidebar brand and the terminal header.
- CPU load is a cumulative estimate based on the idle task time of each core.
- The first boot installs the embedded `index.html`, `css/app.css`, `js/app.js` and `js/sweetalert2.all.min.js`. The `.defaults-installed` marker prevents overwriting customized files on reboot and allows migrating the previous flat layout to the folder-based one.
- If `index.html`, `css/app.css`, `js/app.js` or `js/sweetalert2.all.min.js` are deleted, the server can answer with the equivalent embedded copy. Since files published to LittleFS take priority, they must be republished after every change in `src/assets/`: `python3 scripts/publish_assets.py` minifies and uploads them.
- The system folders (`css` and `js`) and the files they contain cannot be deleted: the API answers `409 protected_file`.
- NVS uses several namespaces: `nvs` for the Wi-Fi credentials, `scheduler` for the scheduled tasks, `modules` for the module state, `modcat` for the installed package catalog, `settings` for the interface language and `sec_cameras`/`sec_bluetooth` for the JSON documents of the panel sections.
- Cron expressions are evaluated with the usual rule: when both day-of-month and day-of-week are restricted, matching either one is enough.
- The queue of manual runs is served from the scheduler task, so the HTTP server is never blocked during an external request.
- The remote tunnel is configured **only** at build time (`PINGGY_*` in `.env`). The interface only reports the state: there is no control that pretends to change it at runtime.
- The tunnel runs on its own FreeRTOS task (8 KB stack; the PSA Crypto stack needs more than 4 KB) and reconnects on its own with progressive backoff (5 s, 10 s, 20 s, 40 s maximum). The HTTP server is never blocked by the tunnel.
- Bluetooth is configured **only** at build time (`BLUETOOTH_ENABLED` and `BLUETOOTH_DEVICE_NAME` in `.env`). The panel reports the link state, but does not turn it on or off.
- The built-in sections of the panel (IP cameras and Bluetooth) are **not** packages: their interface lives in `index.html`, `app.css` and `app.js` and their descriptor is defined in C++ (`native_sections[]` in `src/modules/module_catalog.cpp`). There is nothing to seed into LittleFS: their private data lives in `private/<id>/data/`, outside the web root.
- The `modules/` folder is reserved for the packages the user installs and is protected for the file manager (packages are deleted from the catalog), but each module can delete its own data with the `storage.delete` action. The `private/` folder is protected too (409 `protected_file`): its data belongs to the panel sections and is managed from them.
- LittleFS does not support two tasks using it at once: the storage service serializes operations with a recursive mutex, because now the HTTP server, the terminal and the BLE host touch it.
