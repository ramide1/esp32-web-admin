// Functional checks for the web panel: it executes src/assets/js/app.js against
// a simulated DOM (happy-dom) and a fake fetch() that mimics the ESP32 API.
//
// Usage:
//     bun install
//     bun run scripts/check_files_panel.js [assets-dir]
//
// The optional directory allows to run the same checks against the minified
// assets (the default is src/assets).
import { Window } from "happy-dom";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const PROJECT_DIR = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const ASSETS_DIR = process.argv[2]
  ? path.resolve(process.argv[2])
  : path.join(PROJECT_DIR, "src", "assets");
const html = fs.readFileSync(path.join(ASSETS_DIR, "index.html"), "utf8");
const script = fs.readFileSync(path.join(ASSETS_DIR, "js", "app.js"), "utf8");

const window = new Window({ url: "http://192.168.0.189/#files" });
const document = window.document;
document.write(html);
document.close();

window.scrollTo = () => {};
window.confirm = () => true;
window.prompt = () => window.__promptAnswer ?? null;

const files = {
  "": [
    { name: "css", path: "css", type: "directory", size: 0, modified_at: 0, protected: true },
    { name: "js", path: "js", type: "directory", size: 0, modified_at: 0, protected: true },
    {
      name: "index.html",
      path: "index.html",
      type: "file",
      size: 23783,
      modified_at: 1792994532,
      protected: true,
    },
    {
      name: "notas.txt",
      path: "notas.txt",
      type: "file",
      size: 42,
      modified_at: 1792994532,
      protected: false,
    },
  ],
  css: [
    {
      name: "app.css",
      path: "css/app.css",
      type: "file",
      size: 33625,
      modified_at: 1792995260,
      protected: true,
    },
    {
      name: "tema",
      path: "css/tema",
      type: "directory",
      size: 0,
      modified_at: 0,
      protected: false,
    },
  ],
  "css/tema": [
    {
      name: "oscuro.css",
      path: "css/tema/oscuro.css",
      type: "file",
      size: 120,
      modified_at: 1792997000,
      protected: false,
    },
  ],
};

const calls = [];
let currentLocale = "es";
const availableLocales = ["es", "en", "pt"];
const records = [];
const recordTables = [];
const recordRows = new Map();

// Fotograma H.264 de ejemplo (Annex-B) para probar la vista previa: el
// primer SPS/PPS es el antiguo (el del SDP) y el segundo es el del stream,
// que es el que describe el fotograma. La resolucion del SPS es 1280x720.
const previewSample = Uint8Array.from([
  0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xe0, 0x1f, 0x00, 0x00, 0x03, 0x00, 0x10, 0x00, 0x00,
  0x03, 0x03, 0x20, 0xf1, 0x83, 0x19, 0x60,
  0x00, 0x00, 0x00, 0x01, 0x68, 0xce, 0x38, 0x80,
  0x00, 0x00, 0x00, 0x01, 0x27, 0x4d, 0xe0, 0x28, 0x8d, 0x68, 0x05, 0x00, 0x5b, 0xa1, 0x00,
  0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x28, 0x0f, 0x14, 0x22, 0xa0,
  0x00, 0x00, 0x00, 0x01, 0x28, 0xee, 0x03, 0x12, 0x48,
  0x00, 0x00, 0x00, 0x01, 0x25, 0xb8, 0x00, 0x00, 0xe1, 0xff, 0x83, 0xac, 0x11, 0x22, 0x33,
  0x44, 0x55, 0x66, 0x77,
]);
const previewCapturePath = "private/cameras/data/capturas/portatil.h264";

// Decodificador de video simulado: comprueba la configuracion y entrega un
// fotograma, como haria el navegador con WebCodecs.
const decoderCalls = [];
window.VideoDecoder = class {
  constructor({ output, error }) {
    this.output = output;
    this.error = error;
    this.state = "unconfigured";
    decoderCalls.push(this);
  }
  configure(config) {
    this.config = config;
    this.state = "configured";
  }
  decode(chunk) {
    this.chunk = chunk;
  }
  async flush() {
    this.output({
      displayWidth: this.config?.codedWidth || 640,
      displayHeight: this.config?.codedHeight || 360,
      close() {},
    });
  }
  close() {
    this.state = "closed";
  }
};
window.EncodedVideoChunk = class {
  constructor(init) {
    Object.assign(this, init);
  }
};

// Modulos instalados en caliente que publica el firmware. Las pruebas los
// cambian para comprobar el catalogo, el menu y el puente.
let installedModules = [];
let lastInvocation = null;
// Estado del tunel remoto simulado. Las pruebas lo cambian para comprobar
// los distintos estados que puede informar el firmware.
let tunnelStatus = {
  ok: true,
  enabled: true,
  state: "connected",
  url: "https://ejemplo.a.free.pinggy.io",
  attempts: 2,
  last_error: "",
};

// El firmware publica si la API exige token. Por defecto no lo exige: el
// panel no debe pedirlo en ese caso.
let authenticationRequired = false;

// Ajustes del programador de tareas. El desfase se guarda en minutos, pero el
// panel lo muestra en horas.
const schedulerSettings = { timezone_offset_minutes: -180 };

// Resultado de "liberar memoria": lo que devuelve el firmware y si conviene
// reiniciar el dispositivo.
const memoryRelease = { released: 1024, advised: true };

// Fuerza una respuesta 401 en la API para comprobar como se informa del
// error cuando el token no es el problema.
let forceUnauthorized = false;

// Stub de SweetAlert2: permite comprobar que los avisos y las
// confirmaciones pasan por la biblioteca sin depender del navegador.
const swalCalls = [];
window.Swal = {
  fire: async (params = {}) => {
    swalCalls.push(params);
    if (params.toast) {
      return { isConfirmed: false, isDismissed: false };
    }
    if (params.input) {
      return { isConfirmed: true, value: window.__promptAnswer ?? "" };
    }
    return { isConfirmed: true, isDismissed: false };
  },
};

window.fetch = async (url, options = {}) => {
  calls.push({ url, method: options.method || "GET", body: options.body });
  const target = String(url);
  const respond = (payload, status = 200) => ({
    ok: status < 400,
    status,
    json: async () => payload,
  });
  const respondBinary = (content, headers = {}) => ({
    ok: true,
    status: 200,
    json: async () => ({}),
    blob: async () => new window.Blob([content]),
    headers: {
      get: (name) => headers[String(name).toLowerCase()] ?? null,
    },
  });

  if (target.startsWith("/api/files/download")) {
    const requested = new URL(target, "http://panel").searchParams.get("path") || "";
    const name = requested.split("/").pop() || "archivo";
    if (requested.endsWith(".h264")) {
      // Fotograma H.264: el contenido va en binario.
      return respondBinary(previewSample, {
        "content-disposition": `attachment; filename="${name}"`,
      });
    }
    return respondBinary(`contenido de ${requested}`, {
      "content-disposition": `attachment; filename="${name}"`,
    });
  }
  if (target.startsWith("/api/files")) {
    const requested = new URL(target, "http://panel").searchParams.get("path") || "";
    const entries = files[requested];
    if (!entries) {
      return respond({ error: "not_found", message: "no existe" }, 404);
    }
    return respond({ ok: true, path: requested, parent: "", count: entries.length, entries });
  }
  if (target === "/api/settings/site") {
    return respond({ ok: true, site_name: "Panel de pruebas" });
  }
  if (target === "/api/system/memory/free") {
    return respond({
      ok: true,
      free_before: 90000,
      free_after: 91000,
      released: memoryRelease.released,
      largest_free_block: 60000,
      minimum_free: 50000,
      restart_advised: memoryRelease.advised,
    });
  }
  if (target === "/api/system/restart") {
    return respond({ ok: true, restarting: true });
  }
  if (target === "/api/scheduler/settings") {
    if (options.method === "PUT") {
      const body = JSON.parse(options.body || "{}");
      schedulerSettings.timezone_offset_minutes = Number(body.timezone_offset_minutes ?? 0);
    }
    return respond({ ok: true, ...schedulerSettings });
  }
  if (target === "/api/settings/locale") {
    if (options.method === "PUT") {
      const body = JSON.parse(options.body || "{}");
      if (availableLocales.includes(body.locale)) {
        currentLocale = body.locale;
      }
    }
    return respond({ ok: true, locale: currentLocale, available: availableLocales });
  }
  if (target === "/api/modules") {
    if (forceUnauthorized) {
      return respond({ error: "unauthorized", message: "Se requiere un token de administración válido" }, 401);
    }
    return respond({
      ok: true,
      count: 8,
      modules: [
        { id: "metrics", label: "Resumen", required: false, enabled: true, origin: "builtin" },
        { id: "files", label: "Archivos", required: false, enabled: true, origin: "builtin" },
        { id: "cron", label: "Tareas programadas", required: false, enabled: true, origin: "builtin" },
        { id: "terminal", label: "Terminal", required: false, enabled: true, origin: "builtin" },
        { id: "records", label: "Registros", required: false, enabled: true, origin: "builtin" },
        { id: "cameras", label: "Cámaras IP", required: false, enabled: true, origin: "builtin", entry: "index.html", permissions: { http: true, storage: true, camera: true }, same_origin: false },
        { id: "bluetooth", label: "Bluetooth", required: false, enabled: true, origin: "builtin", entry: "index.html", permissions: { storage: true, bluetooth: true }, same_origin: true },
        { id: "settings", label: "Configuración", required: true, enabled: true, origin: "builtin" },
      ],
    });
  }
  if (target === "/api/modules/catalog") {
    if (forceUnauthorized) {
      return respond({ error: "unauthorized", message: "Se requiere un token de administración válido" }, 401);
    }
    return respond({ ok: true, count: installedModules.length, modules: installedModules });
  }
  if (target.startsWith("/api/modules/") && new URL(target, "http://panel").pathname.endsWith("/asset")) {
    // Recurso privado del modulo: lo sirve el firmware desde su propio
    // directorio de datos.
    const url = new URL(target, "http://panel");
    const requested = url.searchParams.get("path") || "";
    const name = requested.split("/").pop() || "archivo";
    return respondBinary(`contenido de ${requested}`, {
      "content-disposition": `attachment; filename="${name}"`,
    });
  }
  if (target.startsWith("/api/modules/") && target.endsWith("/invoke")) {
    const body = JSON.parse(options.body || "{}");
    lastInvocation = { module: target.split("/")[3], action: body.action, params: body.params };
    // Respuestas del runtime de acciones: cada seccion nativa y cada paquete
    // instalado reciben la respuesta que corresponde a su accion.
    const module = target.split("/")[3];
    if (body.action === "storage.read") {
      if (body.params?.path === "cameras.json") {
        return respond({
          ok: true,
          result: {
            content: JSON.stringify([
              {
                id: "portatil-1",
                name: "Portátil",
                type: "rtsp",
                url: "rtsp://192.168.0.129/live/ch00_0/track1",
                user: "",
                password: "",
              },
            ]),
          },
        });
      }
      return respond({ ok: true, result: { content: body.params?.path === "cameras.json" ? "[]" : "" } });
    }
    if (body.action === "storage.write") {
      return respond({ ok: true, result: { size: 0 } });
    }
    if (body.action === "camera.discover") {
      return respond({ ok: true, result: { devices: [] } });
    }
    if (body.action === "camera.capture") {
      return respond({
        ok: true,
        result: {
          path: previewCapturePath,
          bytes: previewSample.length,
          codec: "H264",
          profile: "H264/90000",
          profile_level_id: "",
          width: 0,
          height: 0,
          framerate: 10,
        },
      });
    }
    if (body.action === "bluetooth.status") {
      return respond({
        ok: true,
        result: {
          state: "advertising",
          advertising: true,
          connected: false,
          device_name: "ESP32 Admin",
          files_received: 0,
          bytes_received: 0,
          maximum_chunk_bytes: 20,
          service_uuid: "7d8f0001-4e2b-4c9e-9c1a-1f0d2b3c4d5e",
          files: [],
        },
      });
    }
    if (module === "cameras") {
      return respond({ ok: true, result: { status: 200, echo: body.params || {} } });
    }
    return respond({ ok: true, result: { status: 200, echo: body.params || {} } });
  }
  if (target.startsWith("/api/modules/") && (target.endsWith("/enable") || target.endsWith("/disable"))) {
    const id = target.split("/")[3];
    const enabled = target.endsWith("/enable");
    installedModules = installedModules.map((module) =>
      module.id === id ? { ...module, enabled } : module,
    );
    return respond({ ok: true, module: { id, enabled } });
  }
  if (target.startsWith("/api/modules/") && options.method === "DELETE") {
    const id = target.split("/")[3];
    installedModules = installedModules.filter((module) => module.id !== id);
    return respond({ ok: true, id });
  }
  if (target === "/api/modules/install") {
    const body = JSON.parse(options.body || "{}");
    installedModules = [
      ...installedModules,
      {
        id: body.id,
        label: "Módulo instalado",
        version: "1.0.0",
        entry: "index.html",
        permissions: { storage: true },
        enabled: true,
      },
    ];
    return respond({ ok: true, module: installedModules.at(-1) }, 201);
  }
  if (target === "/api/records") {
    if (options.method === "POST") {
      const body = JSON.parse(options.body || "{}");
      const record = {
        id: records.length + 1,
        name: body.name || "",
        category: body.category || "",
        quantity: Number(body.quantity) || 0,
        notes: body.notes || "",
        created_at: 1792994532,
        updated_at: 1792994532,
      };
      records.push(record);
      return respond({ ok: true, record });
    }
    return respond({ ok: true, count: records.length, records });
  }
  if (target.startsWith("/api/records/")) {
    const id = Number(target.slice("/api/records/".length));
    const index = records.findIndex((record) => record.id === id);
    if (index < 0) {
      return respond({ error: "not_found", message: "no existe" }, 404);
    }
    if (options.method === "DELETE") {
      records.splice(index, 1);
      return respond({ ok: true, deleted: id });
    }
    if (options.method === "PUT") {
      const body = JSON.parse(options.body || "{}");
      records[index] = { ...records[index], ...body, updated_at: 1792999999 };
      return respond({ ok: true, record: records[index] });
    }
  }
  if (target === "/api/record-tables") {
    if (options.method === "POST") {
      const body = JSON.parse(options.body || "{}");
      const table = {
        id: recordTables.length + 1,
        name: body.name || "",
        description: body.description || "",
        version: 1,
        fields: Array.isArray(body.fields) ? body.fields : [],
        row_count: 0,
        created_at: 1792994532,
        updated_at: 1792994532,
      };
      recordTables.push(table);
      recordRows.set(table.id, []);
      return respond({ ok: true, table });
    }
    return respond({ ok: true, count: recordTables.length, tables: recordTables });
  }
  if (target.startsWith("/api/record-tables/")) {
    const url = new URL(target, "http://panel");
    const parts = url.pathname.slice("/api/record-tables/".length).split("/");
    const table = recordTables.find((item) => item.id === Number(parts[0]));
    if (!table) {
      return respond({ error: "not_found", message: "no existe" }, 404);
    }
    const rows = recordRows.get(table.id) || [];

    if (parts[1] === "rows") {
      if (parts.length === 2) {
        if (options.method === "POST") {
          const body = JSON.parse(options.body || "{}");
          const row = {
            id: rows.length + 1,
            values: Array.isArray(body.values) ? body.values : [],
            created_at: 1792994532,
            updated_at: 1792994532,
          };
          rows.push(row);
          recordRows.set(table.id, rows);
          table.row_count = rows.length;
          return respond({ ok: true, row });
        }
        // Listado paginado: el API acepta "limit" y "offset" y devuelve el
        // total de filas de la tabla.
        const limit = Number(url.searchParams.get("limit")) || 100;
        const offset = Number(url.searchParams.get("offset")) || 0;
        const ordered = [...rows].sort((a, b) => b.id - a.id);
        const page = ordered.slice(offset, offset + limit);
        return respond({
          ok: true,
          count: page.length,
          total: rows.length,
          limit,
          offset,
          rows: page,
        });
      }
      const rowId = Number(parts[2]);
      const index = rows.findIndex((row) => row.id === rowId);
      if (index < 0) {
        return respond({ error: "not_found", message: "no existe" }, 404);
      }
      if (options.method === "DELETE") {
        rows.splice(index, 1);
        table.row_count = rows.length;
        return respond({ ok: true, deleted: true, id: rowId });
      }
      if (options.method === "PUT") {
        const body = JSON.parse(options.body || "{}");
        rows[index] = { ...rows[index], ...body, updated_at: 1792999999 };
        return respond({ ok: true, row: rows[index] });
      }
    }

    if (options.method === "DELETE") {
      const index = recordTables.findIndex((item) => item.id === table.id);
      recordTables.splice(index, 1);
      recordRows.delete(table.id);
      return respond({ ok: true, deleted: true, id: table.id });
    }
    if (options.method === "PUT") {
      const body = JSON.parse(options.body || "{}");
      table.name = body.name ?? table.name;
      table.description = body.description ?? table.description;
      table.fields = Array.isArray(body.fields) ? body.fields : table.fields;
      return respond({ ok: true, table });
    }
    return respond({ ok: true, table });
  }
  if (target === "/api/database") {
    return respond({
      ok: true,
      size: 20480,
      free_bytes: 301056,
      records: records.length,
      tables: recordTables.length,
    });
  }
  if (target === "/api/database/backup") {
    return respondBinary("SQLite format 3\0contenido", {
      "content-disposition": 'attachment; filename="records-20260101-101010.db"',
    });
  }
  if (target === "/api/database/restore" && options.method === "POST") {
    return respond({ ok: true, restored: true, size: 1024 });
  }
  if (target === "/api/terminal") {
    if (options.method === "POST") {
      const body = JSON.parse(options.body || "{}");
      const command = String(body.command || "");
      if (command === "clear") {
        return respond({ ok: true, exit_code: 0, output: "", clear: true });
      }
      if (command === "error") {
        return respond({ ok: false, exit_code: 1, output: "Comando desconocido", clear: false });
      }
      return respond({
        ok: true,
        exit_code: 0,
        output: `salida de ${command}`,
        clear: false,
      });
    }
    return respond({
      ok: true,
      commands: [
        { name: "help", description_key: "cmd_help" },
        { name: "ls [ruta]", description_key: "cmd_ls" },
      ],
    });
  }
  if (target === "/api/health") {
    return respond({
      status: "ok",
      uptime_ms: 1000,
      authentication_required: authenticationRequired,
      wifi: { state: "connected", ip: "192.168.0.189" },
    });
  }
  if (target === "/api/tunnel") {
    return respond(tunnelStatus);
  }
  if (target === "/api/system") {
    return respond({ device: {}, memory: {}, storage: {}, runtime: {} });
  }
  if (target === "/api/directories") {
    return respond({ ok: true, created: true, path: "nueva" }, 201);
  }
  return respond({ error: "not_found", message: "sin implementar" }, 404);
};

window.eval(script);

const wait = (ms = 40) => new Promise((resolve) => setTimeout(resolve, ms));
// Espera a que se cumpla una condicion. Las respuestas del puente pasan por
// varias promesas encadenadas (peticion HTTP, lectura del cuerpo y FileReader),
// asi que un tiempo fijo puede quedarse corto si el proceso esta ocupado:
// con esta espera el resultado no depende de la carga de la maquina.
const waitFor = async (condition, timeoutMs = 3000) => {
  const deadline = Date.now() + timeoutMs;
  while (!condition()) {
    if (Date.now() >= deadline) {
      return false;
    }
    await wait(10);
  }
  return true;
};
const failures = [];

function check(label, condition, detail = "") {
  if (condition) {
    console.log(`  ok   ${label}`);
    return;
  }
  failures.push(`${label} ${detail}`);
  console.log(`  FAIL ${label} ${detail}`);
}

await wait(100);

console.log("Liberar memoria (Resumen)");
const freeMemoryButton = document.querySelector("#free-memory");
const restartButton = document.querySelector("#restart-device");
check("el botón de liberar memoria existe", Boolean(freeMemoryButton));
check("el botón de reiniciar empieza oculto", restartButton?.hidden === true);
freeMemoryButton?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
check(
  "se pide al firmware que libere memoria",
  calls.some((call) => call.url === "/api/system/memory/free" && call.method === "POST"),
  `(${JSON.stringify(calls.filter((call) => call.url.includes("memory")).map((call) => call.url))})`,
);
check(
  "se ofrece reiniciar cuando el firmware no recupera memoria",
  restartButton?.hidden === false,
  `(${restartButton?.hidden})`,
);
restartButton?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
check(
  "el reinicio pide confirmación",
  swalCalls.some((call) => call.title && !call.toast),
  `(${swalCalls.length} avisos)`,
);
check(
  "el reinicio se pide al firmware",
  calls.some((call) => call.url === "/api/system/restart" && call.method === "POST"),
);

const body = document.querySelector("#files-body");
const breadcrumb = document.querySelector("#file-breadcrumb");
const rows = () => Array.from(body.querySelectorAll("tr"));

console.log("Listado inicial de la raíz");
check("la tabla tiene 4 filas", rows().length === 4, `(${rows().length})`);
check("las carpetas se dibujan como carpetas", body.innerHTML.includes("file-badge--folder"));
check("las carpetas tienen un enlace", body.innerHTML.includes("file-link"));
check("index.html está marcado como Sistema", body.innerHTML.includes("Sistema"));
check(
  "las carpetas del sistema no muestran la x",
  body.querySelectorAll(".delete-button").length === 1,
  `(${body.querySelectorAll(".delete-button").length})`,
);
check(
  "los archivos tienen un botón de descarga",
  body.querySelectorAll(".download-button").length === 2,
  `(${body.querySelectorAll(".download-button").length})`,
);
check("en la raíz solo aparece la raíz en las migas", breadcrumb.textContent.trim() === "Raíz");

console.log("Descarga de un archivo");
const downloadButtons = Array.from(body.querySelectorAll(".download-button"));
downloadButtons[0]?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(120);
check(
  "se pide la descarga con la ruta del archivo",
  calls.some((call) => call.url === "/api/files/download?path=index.html"),
  `(${calls.filter((call) => call.url.includes("/api/files/download")).map((call) => call.url).join(", ")})`,
);

console.log("Navegación a una carpeta");
const folderLink = Array.from(body.querySelectorAll(".file-link")).find(
  (element) => element.textContent === "css",
);
check("existe el enlace de la carpeta css", Boolean(folderLink));
folderLink?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(100);
check("se solicita el listado de css", calls.some((call) => call.url === "/api/files?path=css"));
check("la tabla muestra 2 elementos de css", rows().length === 2, `(${rows().length})`);
check(
  "la ruta actual se marca en las migas",
  breadcrumb.querySelector('[aria-current="page"]')?.textContent === "css",
);

console.log("Subida dentro de la carpeta actual");
const input = document.querySelector("#file-input");
const file = new window.File(["contenido"], "nota.txt", { type: "text/plain" });
Object.defineProperty(input, "files", { value: [file], configurable: true });
input.dispatchEvent(new window.Event("change", { bubbles: true }));
await wait(150);
const upload = calls.find((call) => call.method === "PUT");
check("la subida usa la ruta de la carpeta actual", upload?.url === "/api/files/css/nota.txt", `(${upload?.url})`);

console.log("Subida de cualquier tipo de archivo");
const exoticFile = new window.File(["binario"], "datos.bin", { type: "application/octet-stream" });
Object.defineProperty(input, "files", { value: [exoticFile], configurable: true });
input.dispatchEvent(new window.Event("change", { bubbles: true }));
await wait(150);
const exoticUpload = calls.filter((call) => call.method === "PUT").at(-1);
check("se admite una extensión no listada antes", exoticUpload?.url === "/api/files/css/datos.bin", `(${exoticUpload?.url})`);

const noExtensionFile = new window.File(["texto"], "LICENSE", { type: "text/plain" });
Object.defineProperty(input, "files", { value: [noExtensionFile], configurable: true });
input.dispatchEvent(new window.Event("change", { bubbles: true }));
await wait(150);
const noExtensionUpload = calls.filter((call) => call.method === "PUT").at(-1);
check("se admite un archivo sin extensión", noExtensionUpload?.url === "/api/files/css/LICENSE", `(${noExtensionUpload?.url})`);

console.log("Borrado de una entrada");
const deleteButtons = Array.from(body.querySelectorAll(".delete-button"));
check("hay un botón de borrado", deleteButtons.length === 1, `(${deleteButtons.length})`);
const listingsBeforeDelete = calls.filter((call) => call.url.startsWith("/api/files?path=")).length;
deleteButtons[0]?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
const removal = calls.find((call) => call.method === "DELETE");
check("el borrado usa la ruta completa", removal?.url === "/api/files/css/tema", `(${removal?.url})`);
check(
  "el botón de borrado no abre la carpeta",
  !calls.some((call) => call.url === "/api/files?path=css/tema"),
);

console.log("Creación de carpeta");
window.__promptAnswer = "mi carpeta";
document.querySelector("#create-directory").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
const creation = calls.find((call) => call.url === "/api/directories");
check("se llama a la API de carpetas", Boolean(creation));
check(
  "la carpeta se crea dentro de la ruta actual",
  creation?.body === JSON.stringify({ path: "css/mi carpeta" }),
  `(${creation?.body})`,
);

console.log("Contador y destino de la subida");
check("el contador usa elementos", document.querySelector("#file-count").textContent.includes("elemento"));
check(
  "el destino de la subida refleja la carpeta",
  document.querySelector("#upload-destination").textContent === "/css",
  `(${document.querySelector("#upload-destination").textContent})`,
);

console.log("Vuelta a la raíz");
breadcrumb.querySelector(".breadcrumb-item").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(100);
check("se vuelve a solicitar la raíz", calls.some((call) => call.url === "/api/files"));

console.log("La fila completa de una carpeta abre el directorio");
const directoryRow = body.querySelector("tr.file-row.is-directory");
check("las carpetas tienen una fila navegable", Boolean(directoryRow));
directoryRow?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(120);
check(
  "un clic en la fila abre la carpeta",
  calls.some((call) => call.url === "/api/files?path=css"),
);
document.querySelector("#file-breadcrumb .breadcrumb-item").dispatchEvent(
  new window.Event("click", { bubbles: true }),
);
await wait(100);

console.log("Lista de módulos");
const moduleList = document.querySelector("#module-list");
const moduleSwitches = moduleList.querySelectorAll("input[type=checkbox]");
// Resumen, Archivos, Tareas programadas, Terminal, Registros, Cámaras IP y
// Bluetooth son desactivables: Configuración es obligatoria.
check("solo se listan los módulos desactivables", moduleSwitches.length === 7, `(${moduleSwitches.length})`);
check(
  "Configuración no aparece en la lista de interruptores",
  !moduleList.textContent.includes("Configuración"),
);
check("los demás módulos sí aparecen", moduleList.textContent.includes("Resumen"));
check(
  "los módulos nativos se listan con los demás",
  moduleList.textContent.includes("Cámaras IP") && moduleList.textContent.includes("Bluetooth"),
  `(${moduleList.textContent.trim()})`,
);
check(
  "no queda ningún aviso sobre el módulo Configuración",
  !document.querySelector("#settings").textContent.includes("no se puede desactivar"),
);

console.log("Terminal del panel");
const terminalInput = document.querySelector("#terminal-input");
const terminalOutput = document.querySelector("#terminal-output");
check("el terminal tiene entrada de texto", Boolean(terminalInput));
check("el terminal tiene salida", Boolean(terminalOutput));
check(
  "el terminal aparece en la navegación",
  Boolean(document.querySelector('[data-nav-section="terminal"]')),
);

document.querySelector('[data-nav-section="terminal"]').dispatchEvent(
  new window.Event("click", { bubbles: true }),
);
await wait(120);
check(
  "se piden los comandos del terminal",
  calls.some((call) => call.url === "/api/terminal" && call.method === "GET"),
);
check(
  "la lista de comandos se dibuja",
  document.querySelector("#terminal-commands").children.length === 2,
  `(${document.querySelector("#terminal-commands").children.length})`,
);

terminalInput.value = "uptime";
document.querySelector("#terminal-form").dispatchEvent(new window.Event("submit", { bubbles: true }));
await wait(120);
check(
  "se envía el comando al API",
  calls.some((call) => call.url === "/api/terminal" && call.method === "POST"),
);
check(
  "la salida del comando se muestra",
  terminalOutput.textContent.includes("salida de uptime"),
  `(${terminalOutput.textContent})`,
);
check(
  "el comando se refleja en la pantalla",
  terminalOutput.textContent.includes("esp32> uptime"),
);

terminalInput.value = "error";
document.querySelector("#terminal-form").dispatchEvent(new window.Event("submit", { bubbles: true }));
await wait(120);
check(
  "un comando fallido se marca como error",
  terminalOutput.querySelector('[data-kind="error"]') !== null,
);

console.log("Módulo de registros");
document.querySelector('[data-nav-section="records"]').dispatchEvent(
  new window.Event("click", { bubbles: true }),
);
await wait(150);
check("se piden los registros", calls.some((call) => call.url === "/api/records" && call.method === "GET"));
check("la vista de registros está activa", document.querySelector("#records").hidden === false);
check(
  "el formulario de registros está presente",
  Boolean(document.querySelector("#record-form") && document.querySelector("#record-name")),
);
check(
  "el panel de copia de seguridad está presente",
  Boolean(
    document.querySelector("#download-database-backup") &&
      document.querySelector("#restore-database-backup"),
  ),
);
check(
  "la información de la base de datos se muestra",
  document.querySelector("#database-backup-info").textContent.includes("20.0 KB"),
  `(${document.querySelector("#database-backup-info").textContent})`,
);

document.querySelector("#record-name").value = "Sensor exterior";
document.querySelector("#record-category").value = "Sensores";
document.querySelector("#record-quantity").value = "3";
document.querySelector("#record-notes").value = "Medición cada hora";
document.querySelector("#record-form").dispatchEvent(new window.Event("submit", { bubbles: true }));
await wait(150);
const recordCreation = calls.find((call) => call.url === "/api/records" && call.method === "POST");
check("se crea el registro", Boolean(recordCreation));
check(
  "la lista muestra el registro",
  document.querySelector("#records-list").textContent.includes("Sensor exterior"),
);
check(
  "el contador de registros se actualiza",
  document.querySelector("#record-count").textContent.includes("1"),
);
check(
  "el formulario se vacía después de guardar",
  document.querySelector("#record-name").value === "",
);

const editButton = document.querySelector("#records-list .record-actions .button");
editButton?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(60);
check(
  "el modo de edición carga los datos",
  document.querySelector("#record-name").value === "Sensor exterior",
);
check(
  "se muestra el botón de cancelar la edición",
  document.querySelector("#cancel-record-edit").hidden === false,
);
document.querySelector("#record-name").value = "Sensor interior";
document.querySelector("#record-form").dispatchEvent(new window.Event("submit", { bubbles: true }));
await wait(150);
check(
  "se actualiza el registro",
  calls.some((call) => call.url.startsWith("/api/records/") && call.method === "PUT"),
);

const recordDelete = document.querySelector("#records-list .delete-button");
recordDelete?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
check(
  "se elimina el registro",
  calls.some((call) => call.url.startsWith("/api/records/") && call.method === "DELETE"),
);
check(
  "la lista queda vacía",
  document.querySelector("#records-list").textContent.includes("Todavía no hay registros"),
);

console.log("Copia de seguridad de la base de datos");
document.querySelector("#download-database-backup").dispatchEvent(
  new window.Event("click", { bubbles: true }),
);
await wait(150);
check(
  "se descarga la copia de seguridad",
  calls.some((call) => call.url === "/api/database/backup" && call.method === "GET"),
);

const restoreInput = document.querySelector("#restore-database-backup");
const backupFile = new window.File(["SQLite format 3"], "copia.db", {
  type: "application/octet-stream",
});
Object.defineProperty(restoreInput, "files", { value: [backupFile], configurable: true });
restoreInput.dispatchEvent(new window.Event("change", { bubbles: true }));
await wait(200);
check(
  "se restaura la copia de seguridad",
  calls.some((call) => call.url === "/api/database/restore" && call.method === "POST"),
);

console.log("Tablas propias");
document.querySelector("#records-tab-tables").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
check("se piden las tablas propias", calls.some((call) => call.url === "/api/record-tables"));
check(
  "la vista de tablas propias está activa",
  document.querySelector("#records-tables").hidden === false &&
    document.querySelector("#records-general").hidden === true,
);
check(
  "la lista de tablas empieza vacía",
  document.querySelector("#record-tables-list").textContent.includes("Todavía no hay tablas propias"),
);

document.querySelector("#record-table-name").value = "Inventario";
document.querySelector("#record-table-description").value = "Material de la taller";
const fieldNames = document.querySelectorAll("#record-table-fields .table-field-name");
fieldNames[0].value = "Pieza";
fieldNames[0].dispatchEvent(new window.Event("input", { bubbles: true }));
const fieldTypes = document.querySelectorAll("#record-table-fields .table-field-type");
fieldTypes[0].value = "text";
fieldTypes[0].dispatchEvent(new window.Event("change", { bubbles: true }));
document.querySelector("#add-record-table-field").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(60);
check(
  "se puede añadir un campo",
  document.querySelectorAll("#record-table-fields .table-field-row").length === 2,
);
const secondName = document.querySelectorAll("#record-table-fields .table-field-name")[1];
secondName.value = "Cantidad";
secondName.dispatchEvent(new window.Event("input", { bubbles: true }));
const secondType = document.querySelectorAll("#record-table-fields .table-field-type")[1];
secondType.value = "number";
secondType.dispatchEvent(new window.Event("change", { bubbles: true }));

document.querySelector("#record-table-form").dispatchEvent(new window.Event("submit", { bubbles: true }));
await wait(200);
const tableCreation = calls.find(
  (call) => call.url === "/api/record-tables" && call.method === "POST",
);
check("se crea la tabla propia", Boolean(tableCreation));
check(
  "la tabla se envía con sus campos",
  tableCreation?.body ===
    JSON.stringify({
      name: "Inventario",
      description: "Material de la taller",
      fields: [
        { name: "Pieza", type: "text", required: false },
        { name: "Cantidad", type: "number", required: false },
      ],
    }),
  `(${tableCreation?.body})`,
);
check(
  "la lista muestra la tabla",
  document.querySelector("#record-tables-list").textContent.includes("Inventario"),
);

const openButton = document.querySelector("#record-tables-list .record-actions .button");
openButton?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
check(
  "se piden las filas de la tabla",
  calls.some(
    (call) =>
      call.method === "GET" &&
      call.url.startsWith("/api/record-tables/1/rows?") &&
      call.url.includes("limit=100") &&
      call.url.includes("offset=0"),
  ),
);
check(
  "el panel de filas se muestra",
  document.querySelector("#record-rows-layout").hidden === false,
);

document.querySelector("#add-record-row").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(60);
check(
  "el formulario de fila se muestra",
  document.querySelector("#record-row-form-panel").hidden === false,
);
const rowInputs = document.querySelectorAll("#record-row-fields .record-row-input");
check("el formulario tiene los campos de la tabla", rowInputs.length === 2, `(${rowInputs.length})`);
rowInputs[0].value = "Tornillo";
rowInputs[1].value = "12";
document.querySelector("#record-row-form").dispatchEvent(new window.Event("submit", { bubbles: true }));
await wait(200);
const rowCreation = calls.find(
  (call) => call.url === "/api/record-tables/1/rows" && call.method === "POST",
);
check("se guarda la fila", Boolean(rowCreation));
check(
  "la fila se envía con sus valores",
  rowCreation?.body === JSON.stringify({ values: ["Tornillo", "12"] }),
  `(${rowCreation?.body})`,
);
check(
  "la tabla muestra la fila",
  document.querySelector("#record-rows-body").textContent.includes("Tornillo"),
);
check(
  "la paginacion indica el total de filas",
  /^Filas 1-1 de 1$/.test(document.querySelector("#record-rows-pagination-info").textContent),
  `(${document.querySelector("#record-rows-pagination-info").textContent})`,
);
check(
  "la paginacion se oculta si no hay mas paginas",
  document.querySelector("#record-rows-pagination").hidden === true,
);

const rowEdit = document.querySelector("#record-rows-body .record-actions .button");
rowEdit?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(60);
check(
  "el modo de edición de la fila carga los valores",
  document.querySelectorAll("#record-row-fields .record-row-input")[0].value === "Tornillo",
);
document.querySelectorAll("#record-row-fields .record-row-input")[0].value = "Tuerca";
document.querySelector("#record-row-form").dispatchEvent(new window.Event("submit", { bubbles: true }));
await wait(200);
check(
  "se actualiza la fila",
  calls.some(
    (call) => call.url === "/api/record-tables/1/rows/1" && call.method === "PUT",
  ),
);

const rowDelete = document.querySelector("#record-rows-body .delete-button");
rowDelete?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(200);
check(
  "se elimina la fila",
  calls.some(
    (call) => call.url === "/api/record-tables/1/rows/1" && call.method === "DELETE",
  ),
);

console.log("Avisos con SweetAlert2");
check("los avisos se envían a SweetAlert2", swalCalls.some((call) => call.toast === true));
check(
  "las confirmaciones se envían a SweetAlert2",
  swalCalls.some((call) => call.showCancelButton === true && call.icon === "warning"),
);

console.log("Apariencia: tema y color de acento");
const lightOption = document.querySelector('[data-theme-option="light"]');
lightOption.dispatchEvent(new window.Event("click", { bubbles: true }));
check("se aplica el tema claro", document.documentElement.dataset.theme === "light");
check("el botón del tema queda marcado", lightOption.getAttribute("aria-pressed") === "true");

const accentOption = document.querySelector('[data-accent-option="emerald"]');
accentOption.dispatchEvent(new window.Event("click", { bubbles: true }));
check("se aplica el color de acento", document.documentElement.dataset.accent === "emerald");
check("el botón de acento queda marcado", accentOption.getAttribute("aria-pressed") === "true");
check(
  "el color de acento se guarda",
  window.localStorage.getItem("esp32-admin-accent") === "emerald",
);
check(
  "el resto de colores no queda marcado",
  document.querySelector('[data-accent-option="cyan"]').getAttribute("aria-pressed") === "false",
);

console.log("Túnel remoto");
const settingsNav = document.querySelector('[data-nav-section="settings"]');
settingsNav.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
check(
  "se pide el estado del túnel",
  calls.some((call) => call.url === "/api/tunnel" && call.method === "GET"),
);
const tunnelState = document.querySelector("#tunnel-state");
const tunnelUrl = document.querySelector("#tunnel-url");
const tunnelRow = document.querySelector("#tunnel-url-row");
check(
  "el estado indica que el túnel está conectado",
  tunnelState.textContent === "Conectado",
  `(${tunnelState.textContent})`,
);
check(
  "se muestra la URL pública",
  tunnelUrl.textContent === "https://ejemplo.a.free.pinggy.io",
  `(${tunnelUrl.textContent})`,
);
check("la URL queda visible", tunnelRow.hidden === false);
check(
  "el punto de estado refleja la conexión",
  document.querySelector("#tunnel-dot").dataset.state === "connected",
);
check(
  "se indica el número de intentos",
  document.querySelector("#tunnel-attempts").textContent.includes("2"),
  `(${document.querySelector("#tunnel-attempts").textContent})`,
);
check(
  "el enlace apunta a la URL pública",
  document.querySelector("#open-tunnel-url").getAttribute("href") ===
    "https://ejemplo.a.free.pinggy.io",
);

// El panel se sirve por HTTP: "navigator.clipboard" no existe fuera de un
// contexto seguro, asi que la copia usa el metodo alternativo.
document.execCommand = () => true;
document.querySelector("#copy-tunnel-url").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(120);
check(
  "se avisa de que la URL se copió",
  swalCalls.some((call) => call.title?.includes("copió")),
);

tunnelStatus = {
  ok: true,
  enabled: true,
  state: "reconnecting",
  url: "",
  attempts: 3,
  last_error: "ESP_ERR_TIMEOUT",
};
document.querySelector("#refresh-tunnel").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
check(
  "el estado pasa a reconectando",
  tunnelState.textContent === "Reconectando",
  `(${tunnelState.textContent})`,
);
check("la URL se oculta sin sesión activa", tunnelRow.hidden === true);
check(
  "se informa del error del firmware",
  document.querySelector("#tunnel-detail").textContent.includes("ESP_ERR_TIMEOUT"),
  `(${document.querySelector("#tunnel-detail").textContent})`,
);

console.log("Acceso administrativo");
const tokenInput = document.querySelector("#token-input");
const tokenStatus = document.querySelector("#token-status");
const accessPanel = document.querySelector("#access-panel");
check(
  "el token no se pide si el firmware no lo exige",
  tokenInput.disabled === true,
);
check(
  "el boton de guardar el token queda deshabilitado",
  document.querySelector("#save-token").disabled === true,
);
check(
  "se explica que el firmware no exige token",
  tokenStatus.hidden === false && tokenStatus.textContent.includes("no exige"),
  `(${tokenStatus.textContent})`,
);
const settingsPanels = Array.from(document.querySelectorAll(".settings-grid > .panel"));
check(
  "el panel del token va junto al resto de ajustes",
  settingsPanels.indexOf(accessPanel) === settingsPanels.length - 1,
  `(${settingsPanels.indexOf(accessPanel)} de ${settingsPanels.length - 1})`,
);
const tunnelNote = document.querySelector("#tunnel-security-note");
check(
  "la nota del túnel avisa de que solo hay una capa sin token",
  tunnelNote.textContent.includes("solo exige las credenciales básicas"),
  `(${tunnelNote.textContent})`,
);

// Un 401 sin token no debe pedir el token: el firmware no lo exige.
forceUnauthorized = true;
const toastCallsBefore = swalCalls.length;
document.querySelector("#refresh-modules").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
const lastToast = swalCalls.slice(toastCallsBefore).filter((call) => call.toast === true).pop();
check(
  "un 401 sin token exigido no pide el token",
  Boolean(lastToast) && !lastToast.title.includes("Introduce el token"),
  `(${lastToast?.title})`,
);
check(
  "un 401 sin token exigido muestra el error de la API",
  Boolean(lastToast) && lastToast.title.includes("token de administración"),
  `(${lastToast?.title})`,
);
forceUnauthorized = false;

console.log("Secciones nativas (cameras, bluetooth)");
const nativeCamerasNav = document.querySelector('[data-nav-section="cameras"]');
const nativeBluetoothNav = document.querySelector('[data-nav-section="bluetooth"]');
check("cameras tiene entrada en el menu", Boolean(nativeCamerasNav));
check("bluetooth tiene entrada en el menu", Boolean(nativeBluetoothNav));
check(
  "el menu muestra el nombre de la seccion nativa",
  nativeCamerasNav?.textContent.includes("Cámaras IP"),
  `(${nativeCamerasNav?.textContent})`,
);
// Las secciones nativas son parte del panel: no hay marco ni pagina aparte.
check(
  "la seccion de camaras no monta ningun marco",
  document.querySelectorAll("#cameras iframe").length === 0,
);
check(
  "la seccion de bluetooth no monta ningun marco",
  document.querySelectorAll("#bluetooth iframe").length === 0,
);
check(
  "la seccion de camaras tiene su formulario",
  Boolean(document.querySelector("#camera-form") && document.querySelector("#camera-url")),
);
check(
  "la seccion de bluetooth tiene sus controles",
  Boolean(
    document.querySelector("#bluetooth-connect") &&
      document.querySelector("#bluetooth-file-input") &&
      document.querySelector("#bluetooth-audio"),
  ),
);
check(
  "los modulos nativos se listan con los demas",
  moduleList.textContent.includes("Cámaras IP") && moduleList.textContent.includes("Bluetooth"),
  `(${moduleList.textContent.trim()})`,
);

// La seccion de camaras pide sus datos al firmware con el runtime de
// acciones: se comprueba la llamada y la respuesta.
nativeCamerasNav?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
check(
  "la seccion de camaras lee su configuracion del firmware",
  calls.some(
    (call) =>
      call.url === "/api/modules/cameras/invoke" &&
      call.method === "POST" &&
      call.body?.includes("storage.read"),
  ),
  `(${JSON.stringify(calls.filter((call) => call.url.includes("cameras")).map((call) => call.body))})`,
);
check(
  "la seccion de camaras se dibuja en el panel",
  document.querySelector("#cameras").hidden === false,
);
check(
  "no hay ningun marco que cargar",
  document.querySelectorAll("[data-native-module-frame]").length === 0,
);

console.log("Vista previa de las cámaras");
const previewButton = Array.from(document.querySelectorAll("#cameras button")).find((button) =>
  button.textContent.includes("Vista previa"),
);
check("la cámara tiene un botón de vista previa", Boolean(previewButton));
previewButton?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(250);
check(
  "se pide al firmware la captura del fotograma",
  calls.some(
    (call) =>
      call.url === "/api/modules/cameras/invoke" && call.body?.includes("camera.capture"),
  ),
);
check(
  "se descarga el fotograma capturado",
  calls.some(
    (call) =>
      call.url.startsWith("/api/files/download") &&
      call.url.includes(encodeURIComponent(previewCapturePath)),
  ),
);
const decoder = decoderCalls.at(-1);
check("el navegador configura un decodificador", Boolean(decoder?.config));
check(
  "el codec es el del SPS del stream",
  decoder?.config?.codec === "avc1.4DE028",
  `(${decoder?.config?.codec})`,
);
check(
  "el decodificador recibe la resolución del SPS",
  decoder?.config?.codedWidth === 1280 && decoder?.config?.codedHeight === 720,
  `(${decoder?.config?.codedWidth}x${decoder?.config?.codedHeight})`,
);
const previewCanvas = document.querySelector("#cameras canvas.camera-preview");
check("el fotograma se pinta en un lienzo", Boolean(previewCanvas));
check(
  "el lienzo tiene el tamaño del vídeo",
  previewCanvas?.width === 1280 && previewCanvas?.height === 720,
  `(${previewCanvas?.width}x${previewCanvas?.height})`,
);
const chunkData = decoder?.chunk?.data;
// El NAL del fotograma de ejemplo ocupa 15 bytes: con su longitud delante
// son 19.
check(
  "el fotograma se pasa con la longitud delante (formato AVCC)",
  chunkData?.length === 4 + 15,
  `(${chunkData?.length} bytes)`,
);
check(
  "el NAL que se decodifica es el fotograma clave",
  chunkData?.[4] === 0x25 && (chunkData[4] & 0x1f) === 5,
);
check(
  "la captura se borra de la flash cuando ya no hace falta",
  calls.some(
    (call) =>
      call.url === "/api/modules/cameras/invoke" &&
      call.body?.includes("storage.delete") &&
      call.body?.includes("capturas/portatil.h264"),
  ),
);

// Sin WebCodecs (contexto no seguro) se usa el decodificador nativo de
// <video>: el fotograma se empaqueta como MP4.
const savedVideoDecoder = window.VideoDecoder;
const savedCreateObjectURL = window.URL.createObjectURL;
const savedRevokeObjectURL = window.URL.revokeObjectURL;
const savedCanPlayType = window.HTMLMediaElement.prototype.canPlayType;
const savedPlay = window.HTMLMediaElement.prototype.play;
const createdBlobs = [];
delete window.VideoDecoder;
window.URL.createObjectURL = (blob) => {
  createdBlobs.push(blob);
  return "blob:vista-previa";
};
window.URL.revokeObjectURL = () => {};
window.HTMLMediaElement.prototype.canPlayType = () => "probably";
window.HTMLMediaElement.prototype.play = async () => {};
previewButton?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(250);
const previewVideo = document.querySelector("#cameras video.camera-preview");
check("sin WebCodecs se usa un vídeo nativo", Boolean(previewVideo));
check(
  "el vídeo apunta al MP4 generado",
  previewVideo?.src === "blob:vista-previa",
  `(${previewVideo?.src})`,
);
// El panel espera a que el vídeo cargue: se simula el evento del navegador.
previewVideo?.dispatchEvent(new window.Event("loadeddata"));
const mp4Blob = createdBlobs.at(-1);
check("el MP4 se genera como blob", Boolean(mp4Blob) && mp4Blob.size > 0, `(${mp4Blob?.size} bytes)`);
if (mp4Blob && typeof mp4Blob.arrayBuffer === "function") {
  const mp4Bytes = new Uint8Array(await mp4Blob.arrayBuffer());
  const view = new DataView(mp4Bytes.buffer);
  const ascii = (offset, length) =>
    String.fromCharCode(...mp4Bytes.subarray(offset, offset + length));
  check("el MP4 empieza por la caja ftyp", ascii(4, 4) === "ftyp", `(${ascii(4, 4)})`);
  // Las cajas deben encadenar exactamente hasta el final del fichero.
  let boxOffset = 0;
  const boxNames = [];
  while (boxOffset + 8 <= mp4Bytes.length) {
    const size = view.getUint32(boxOffset);
    boxNames.push(ascii(boxOffset + 4, 4));
    if (size < 8) break;
    boxOffset += size;
  }
  check(
    "las cajas del MP4 encadenan",
    boxOffset === mp4Bytes.length && boxNames.includes("moov") && boxNames.includes("mdat"),
    `(${boxNames.join(", ")} ${boxOffset}/${mp4Bytes.length})`,
  );
}
window.VideoDecoder = savedVideoDecoder;
window.URL.createObjectURL = savedCreateObjectURL;
window.URL.revokeObjectURL = savedRevokeObjectURL;
window.HTMLMediaElement.prototype.canPlayType = savedCanPlayType;
window.HTMLMediaElement.prototype.play = savedPlay;

console.log("Modulos instalados en caliente");
installedModules = [
  {
    id: "termostato",
    label: "Termostato",
    version: "1.2.0",
    description: "Control de temperatura",
    entry: "index.html",
    permissions: { http: true, storage: true },
    // El campo "same_origin" ya no se concede: el marco se monta siempre con
    // un origen opaco.
    same_origin: true,
    enabled: true,
    origin: "installed",
  },
];
document.querySelector("#refresh-installed-modules").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
const installedList = document.querySelector("#installed-module-list");
check(
  "se pide el catalogo de modulos",
  calls.some((call) => call.url === "/api/modules/catalog" && call.method === "GET"),
);
check(
  "el modulo instalado aparece en la lista",
  installedList.textContent.includes("Termostato") && installedList.textContent.includes("1.2.0"),
  `(${installedList.textContent.trim()})`,
);
check(
  "se muestran los permisos declarados",
  installedList.textContent.includes("red") && installedList.textContent.includes("almacenamiento"),
  `(${installedList.textContent.trim()})`,
);
check(
  "los modulos nativos no aparecen en la lista de instalados",
  !installedList.textContent.includes("Cámaras IP") && !installedList.textContent.includes("Bluetooth"),
  `(${installedList.textContent.trim()})`,
);
const installedNav = document.querySelector('[data-installed-nav="termostato"]');
check("el modulo aparece en el menu", Boolean(installedNav));
check(
  "el menu muestra el nombre del modulo",
  installedNav?.textContent.includes("Termostato"),
  `(${installedNav?.textContent})`,
);
const installedView = document.querySelector('[data-installed-module="termostato"]');
check("se crea la vista del modulo", Boolean(installedView));
const installedFrame = installedView?.querySelector("iframe");
check("la vista carga un marco", Boolean(installedFrame));
check(
  "el marco va aislado sin acceso al mismo origen",
  installedFrame?.getAttribute("sandbox") === "allow-scripts",
  `(${installedFrame?.getAttribute("sandbox")})`,
);
check(
  "el marco no pide acceso al mismo origen aunque el modulo lo solicite",
  !(installedFrame?.getAttribute("sandbox") || "").includes("allow-same-origin"),
  `(${installedFrame?.getAttribute("sandbox")})`,
);
check(
  "el marco apunta al paquete instalado",
  installedFrame?.getAttribute("src") === "/modules/termostato/index.html",
  `(${installedFrame?.getAttribute("src")})`,
);
installedNav?.dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(80);
check("el modulo se abre al pulsar en el menu", installedView?.hidden === false);
check("la direccion apunta al modulo", window.location.hash === "#termostato");

// Puente: el marco pide una accion y el panel la ejecuta con el token.
// El simulador no carga los marcos: se sustituye su ventana por una falsa
// para poder observar los mensajes que el panel devuelve.
const bridgeMessages = [];
const fakeFrameWindow = { postMessage: (message) => bridgeMessages.push(message) };
Object.defineProperty(installedFrame, "contentWindow", {
  value: fakeFrameWindow,
  configurable: true,
});
const messageEvent = new window.Event("message");
Object.defineProperty(messageEvent, "data", {
  value: { source: "esp32-module", type: "request", id: "req-1", action: "http.request", params: { url: "http://192.168.0.10/snapshot.jpg" } },
});
Object.defineProperty(messageEvent, "source", { value: fakeFrameWindow });
window.dispatchEvent(messageEvent);
await waitFor(() => bridgeMessages.some((message) => message.id === "req-1"));
check(
  "el puente ejecuta la accion del modulo",
  lastInvocation?.action === "http.request" && lastInvocation?.module === "termostato",
  `(${JSON.stringify(lastInvocation)})`,
);
check(
  "el puente devuelve el resultado al marco",
  bridgeMessages.some((message) => message.id === "req-1" && message.ok === true),
  `(${JSON.stringify(bridgeMessages)})`,
);

// La accion "asset" la resuelve el panel, pero el fichero lo sirve el
// firmware desde el directorio privado del modulo: el panel no pide ninguna
// ruta libre al API de ficheros.
const assetMessage = new window.Event("message");
Object.defineProperty(assetMessage, "data", {
  value: {
    source: "esp32-module",
    type: "request",
    id: "req-2",
    action: "asset",
    params: { path: "capturas/foto.jpg" },
  },
});
Object.defineProperty(assetMessage, "source", { value: fakeFrameWindow });
window.dispatchEvent(assetMessage);
await waitFor(() => bridgeMessages.some((message) => message.id === "req-2"));
check(
  "el recurso privado se pide al firmware, no al API de ficheros",
  calls.some(
    (call) =>
      call.url === "/api/modules/termostato/asset?path=capturas%2Ffoto.jpg" &&
      call.method === "GET",
  ),
  `(${JSON.stringify(calls.filter((call) => call.url.includes("asset")).map((call) => call.url))})`,
);
check(
  "el puente no pide ficheros por la ruta libre del API de ficheros",
  !calls.some(
    (call) =>
      call.url.startsWith("/api/files/download") &&
      call.url.includes(encodeURIComponent("capturas/foto.jpg")),
  ),
  `(${JSON.stringify(calls.filter((call) => call.url.includes("foto")).map((call) => call.url))})`,
);
check(
  "el puente devuelve el recurso al marco",
  bridgeMessages.some((message) => message.id === "req-2" && message.ok === true),
  `(${JSON.stringify(bridgeMessages)})`,
);

console.log("Nombre del sitio");
check(
  "se pide el nombre del sitio",
  calls.some((call) => call.url === "/api/settings/site" && call.method === "GET"),
);
check(
  "el titulo usa el nombre del sitio",
  document.title.startsWith("Panel de pruebas"),
  `(${document.title})`,
);
check(
  "la marca usa el nombre del sitio",
  document.querySelector(".brand-copy strong").textContent === "Panel de pruebas",
  `(${document.querySelector(".brand-copy strong").textContent})`,
);

console.log("Idioma del panel");
const localeSelect = document.querySelector("#locale-select");
check("el selector de idioma existe", Boolean(localeSelect));
check("el selector ofrece tres idiomas", localeSelect?.options.length === 3, `(${localeSelect?.options.length})`);
check("el documento empieza en español", document.documentElement.lang === "es");
check("la interfaz arranca en español", document.querySelector("#files-title").textContent === "Archivos web");

localeSelect.value = "en";
localeSelect.dispatchEvent(new window.Event("change", { bubbles: true }));
await wait(120);
check(
  "se guarda el idioma en la API",
  calls.some((call) => call.url === "/api/settings/locale" && call.method === "PUT"),
);
check("el atributo lang se actualiza", document.documentElement.lang === "en");
check(
  "los títulos se traducen",
  document.querySelector("#files-title").textContent === "Web files",
  `(${document.querySelector("#files-title").textContent})`,
);
check(
  "las migas se traducen",
  document.querySelector("#file-breadcrumb").textContent.trim() === "Root",
  `(${document.querySelector("#file-breadcrumb").textContent.trim()})`,
);
check(
  "la lista de módulos usa el idioma activo",
  moduleList.textContent.includes("Overview") && !moduleList.textContent.includes("Resumen"),
);
check(
  "los marcadores se traducen",
  document.querySelector("#schedule-name").placeholder === "Example: read-sensor",
  `(${document.querySelector("#schedule-name").placeholder})`,
);

localeSelect.value = "pt";
localeSelect.dispatchEvent(new window.Event("change", { bubbles: true }));
await wait(120);
check(
  "el idioma se puede cambiar a portugués",
  document.querySelector("#files-title").textContent === "Ficheiros web",
  `(${document.querySelector("#files-title").textContent})`,
);

console.log("Desfase respecto de UTC (en horas)");
// El firmware guarda el desfase en minutos (-180) pero el panel lo muestra en
// horas (-3) y lo vuelve a convertir al guardar.
document.querySelector('[data-nav-section="settings"]').dispatchEvent(
  new window.Event("click", { bubbles: true }),
);
await wait(200);
const timezoneOffset = document.querySelector("#timezone-offset");
check(
  "el desfase se muestra en horas",
  timezoneOffset.value === "-3",
  `(${timezoneOffset.value})`,
);
check(
  "el campo permite fracciones de hora",
  timezoneOffset.getAttribute("step") === "0.25" && timezoneOffset.getAttribute("min") === "-12",
  `(${timezoneOffset.getAttribute("step")}, ${timezoneOffset.getAttribute("min")})`,
);
timezoneOffset.value = "-5.5";
document.querySelector("#timezone-form").dispatchEvent(
  new window.Event("submit", { bubbles: true }),
);
await wait(200);
check(
  "el desfase se guarda en minutos",
  schedulerSettings.timezone_offset_minutes === -330,
  `(${schedulerSettings.timezone_offset_minutes})`,
);
check(
  "el campo vuelve a mostrar las horas",
  timezoneOffset.value === "-5.5",
  `(${timezoneOffset.value})`,
);

console.log("Token de administración exigido");
// Firmware con ADMIN_TOKEN: sin token guardado no se llama a la API
// protegida (el navegador anotaría cada 401 en la consola).
authenticationRequired = true;
tokenInput.value = "";
tokenInput.disabled = false;
document.querySelector("#save-token").disabled = false;
// Primer ciclo de salud para que el panel sepa que el firmware exige token.
document.querySelector("#save-token").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(250);
const callsBeforeGuardedLoad = calls.length;
document.querySelector("#refresh-modules").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(150);
const guardedCalls = calls
  .slice(callsBeforeGuardedLoad)
  .filter((call) => !String(call.url).startsWith("/api/health"));
check(
  "sin token no se pide la API protegida",
  guardedCalls.length === 0,
  `(${guardedCalls.length} peticiones)`,
);
const callsBeforeTokenSave = calls.length;
tokenInput.value = "token-de-prueba";
document.querySelector("#save-token").dispatchEvent(new window.Event("click", { bubbles: true }));
await wait(250);
check(
  "al guardar el token se recarga el panel",
  calls.slice(callsBeforeTokenSave).some((call) => call.url === "/api/modules"),
);

if (failures.length > 0) {
  console.error(`\n${failures.length} comprobaciones han fallado`);
  process.exit(1);
}
console.log(`\nTodas las comprobaciones del panel han pasado (${ASSETS_DIR})`);
process.exit(0);
