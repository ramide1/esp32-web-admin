# Sistema de módulos instalables

Diseño e implementación del sistema que permite añadir módulos al panel sin
recompilar el firmware. El documento describe el estado actual, las
alternativas viables para cada lenguaje, el modelo de seguridad, los riesgos
medidos en el hardware validado y las fases propuestas.

> Estado: **implementado** en sus dos primeras fases. El firmware ya tiene un
> backend de módulos instalables (catálogo, runtime con permisos, API e
> instalador) y dos secciones integradas en el panel: **Cámaras IP** y
> **Bluetooth**. El runtime de scripts con QuickJS está integrado y se activa
> con `QUICKJS_ENABLED`; en la placa validada (sin PSRAM) no se activa porque
> no cabe en RAM (ver 4.3).

## 1. Estado actual

El panel separa la interfaz de la lógica del dispositivo:

| Capa | Implementación actual | Ubicación |
|---|---|---|
| Frontend | HTML/CSS/JS estático embebido y republicable en LittleFS | `src/assets/` |
| Backend | Servicios C++ separados (Wi-Fi, métricas, almacenamiento, programador, BLE, cámaras) | `src/` |
| Navegación | Ocho secciones: `metrics`, `files`, `cron`, `terminal`, `records`, `cameras`, `bluetooth`, `settings` | `src/assets/index.html` |
| Estado de módulos | Registro en NVS con interruptores en Configuración | `src/modules/module_service.cpp` |
| Catálogo de paquetes | Manifiestos validados y estado en NVS (`modcat` / `state`) | `src/modules/module_catalog.cpp` |
| Runtime de acciones | Acciones limitadas con permisos por módulo | `src/modules/module_runtime.cpp` |
| Secciones del panel | Descriptores definidos en C++ (`native_sections[]`), sin paquete ni iframe | `src/modules/module_catalog.cpp` |

### Qué puede hacer hoy un módulo

- Un paquete frontend se instala en caliente desde **Configuración → Módulos
  instalados**: el navegador abre el ZIP, sube cada fichero con
  `PUT /api/files/modules/<id>/…` y el firmware valida el manifiesto con
  `POST /api/modules/install`.
- El módulo se monta en un `iframe` aislado (`sandbox="allow-scripts"`) y pide
  acciones al panel anfitrión por `postMessage`. El padre comprueba el origen
  del mensaje y ejecuta la acción con el token de administración.
- Cada acción exige el permiso que declara el manifiesto: `storage`, `http`,
  `metrics`, `schedule`, `log`, `bluetooth` y `camera`.
- Las secciones del panel (`cameras`, `bluetooth`) **no son paquetes**: su
  interfaz vive directamente en `index.html`, `app.css` y `app.js`, su
  descriptor está definido en C++ y no se pueden desinstalar
  (`origin: "builtin"`). En la interfaz se comportan como cualquier otra
  sección: entrada propia en el menú lateral e interruptor en
  **Configuración → Módulos**; su estado lo guarda el registro de módulos
  (`NVS: modules`), no el catálogo de paquetes (`NVS: modcat`). Para hablar con
  el firmware usan el mismo runtime de acciones que los paquetes
  (`POST /api/modules/<id>/invoke`), sin puente de `postMessage`.
- La carpeta `modules/` de LittleFS queda **reservada a los paquetes que
  instala el usuario**: las secciones del panel no viven ahí y sus datos
  privados están en el área privada del firmware (`private/<id>/data/`), fuera
  de la raíz web (`/littlefs/private`). El gestor de archivos no las muestra y
  la API de archivos responde `409 protected_file` si se intenta listar,
  subir o crear dentro de `private/`. Los **documentos JSON** de esas
  secciones se guardan en NVS (un espacio de nombres por sección), como las
  tareas programadas.

### Límites medidos en el hardware validado

NodeMCU-32S (ESP32-D0WD-V3 rev 3.1), 4 MB de flash, 320 KB de RAM:

| Recurso | Valor actual | Disponible |
|---|---:|---:|
| Flash de la partición `factory` (2,5 MiB) | 2.099.563 B (80,1 %) con BLE | ~521 KB |
| Flash de la partición `factory` (2,5 MiB) | 1.911.019 B (72,9 %) sin BLE | ~710 KB |
| RAM estática | 56.920 B (17,4 %) con BLE · 52.624 B (16,1 %) sin BLE | ~270 KB |
| Partición LittleFS (896 KiB) | recursos del panel + paquetes (~440 KiB usados) | ~456 KiB |
| RAM libre en ejecución | ~211 KB (mínimo histórico ~104 KB) | — |

Estos números se obtuvieron tras reequilibrar las particiones, tras integrar
el sistema de módulos, tras añadir el periférico BLE y tras añadir el
servicio de cámaras (descubrimiento ONVIF y sonda RTSP). **La flash sigue
siendo el recurso escaso**: la diferencia entre la build con BLE y la build
sin él es de 158.412 B de flash y 4.296 B de RAM estática (el periférico
NimBLE con su pila y el servicio GATT en C++; el módulo frontend va embebido
en las dos builds). Por eso la partición `factory` se agrandó a 2,5 MiB: con
BLE activo quedan ~494 KB de margen, suficiente para añadir otro servicio
grande sin volver a tocar el mapa de particiones.

### Límites medidos en el hardware validado

NodeMCU-32S (ESP32-D0WD-V3 rev 3.1), 4 MB de flash, 320 KB de RAM:

| Recurso | Valor | Disponible |
|---|---:|---:|
| Flash de la partición `factory` (2,5 MiB), con BLE | 2.127.247 B (81,1 %) | ~494.193 B (18,9 %) |
| RAM estática, con BLE | 56.984 B (17,4 %) | ~270.696 B |
| Partición LittleFS (896 KiB) | `index.html`, `css/`, `js/` | ~440 KiB usados |
| RAM libre en ejecución | ~211 KB (mínimo histórico ~104 KB) | — |

Estos números se obtuvieron tras reequilibrar las particiones (la aplicación
pasó de 1,5 MiB con un 87,8 % ocupado a 2,5 MiB) y tras reducir la RAM
estática. El detalle está en
[`README.md`](../README.md#consumo-de-recursos).

Hoy el margen de la aplicación es de **~474 KB** con el túnel SSH y el
periférico BLE activados, y de **~652 KB** sin BLE: un runtime pequeño como
QuickJS **cabe** en flash. Lo que sigue sin caber es **WAMR**, que además de
su código pide reservas de cientos de KB de RAM (ver el riesgo 2 de la
sección 6): la flash ya no es el único límite.

## 2. Requisitos que debe cumplir el sistema

1. El usuario debe poder instalar, actualizar y quitar módulos sin usar un
   entorno de compilación.
2. Un módulo puede aportar interfaz (frontend) y/o lógica (backend).
3. La instalación no debe permitir el acceso arbitrario a la flash, a la NVS,
   a las credenciales de Wi-Fi ni al token de administración.
4. El consumo de RAM, CPU y flash debe estar acotado por módulo.
5. La interfaz debe seguir funcionando si un módulo falla o es incompatible.
6. Los módulos deben poder activarse y desactivarse en caliente (el registro
   en NVS ya lo permite).

## 3. Matriz de viabilidad

La matriz se ordena según cómo se distribuye el módulo. «Instalable» significa
que el usuario lo añade sin recompilar el firmware.

### 3.1 Por lenguaje y forma de distribución

| Lenguaje | Runtime | Instalable en caliente | Tamaño estimado | Aíslamiento | Viabilidad en este hardware |
|---|---|---|---:|---|---|
| HTML/CSS/JS | JavaScript del navegador | **Sí** (paquete declarativo) | 5–50 KB por paquete | `iframe` + CSP + `postMessage` | **Alta**: es el primer paso lógico |
| C/C++ | Nativo (firmware) | **No**: exige recompilar | 10–80 KB por módulo | Nulo (mismo proceso) | **Alta** para periféricos; es la única vía para GPIO, ADC, I2C |
| C/C++ | WASM (clang + wasi-sdk) | **Sí** (módulo `.wasm`) | 20–150 KB + runtime | Muy bueno (WASI, `fuel`, memoria acotada) | **Media-alta** a medio plazo |
| JavaScript | QuickJS | **Sí** (módulo `.js`/`.qjsc`) | 150–400 KB de runtime | Bueno (contexto, `interrupt handler`, timeout) | **Media-alta**: ahora cabe en la app |
| JavaScript | V8 / JerryScript | **Sí** | 400 KB–1,2 MB | Variable | **Baja**: no entra con margen |
| Python | MicroPython | **Sí** en teoría | 600 KB–1,2 MB | Débil (la API C no aísla) | **Baja**: descartada en esta placa |
| Python | Módulo remoto (HTTP al programador) | **Sí** (solo configuración) | 0 en el dispositivo | Nulo (proceso externo) | **Alta** si el objetivo es «consultar una API cada 15 min» |
| Lua | Lua 5.4 | **Sí** | 150–250 KB | Medio | **Media**: opción intermedia si QuickJS no convence |

### 3.2 Resumen por criterio

| Criterio | Frontend declarativo | C++ nativo | WASM (WAMR) | QuickJS | MicroPython |
|---|---|---|---|---|---|
| Se instala sin compilar | Sí | No | Sí | Sí | Sí |
| Acceso a periféricos | No | **Sí** | No | No | No |
| Coste de flash en el dispositivo | ~0 | 10–80 KB | 300–600 KB (runtime) | 150–400 KB | 600 KB–1,2 MB |
| Coste de RAM en ejecución | 0 (navegador) | según el módulo | 64–256 KB por instancia | 32–128 KB por instancia | 100–300 KB por instancia |
| Riesgo para el firmware | Bajo | Alto (forma parte del binario) | Bajo | Medio | Alto |
| Estado | **primera fase** | segunda fase | tercera fase | segunda fase | descartado |

### 3.3 Caso particular de Python

MicroPython no es viable **dentro** del ESP32 con el espacio actual. Pero hay
dos formas de cubrir la necesidad:

1. **Módulo remoto**: la «tarea programada» del panel ya es un cliente HTTP. Un
   módulo Python se ejecuta en el PC o en un contenedor de la LAN y el ESP32
   solo lo llama por HTTP cada cierto intervalo. El panel gana una entrada de
   configuración (URL, intervalo, cabeceras) sin coste de flash.
2. **Variante de firmware con MicroPython**: recompilar con el intérprete
   incluido. Ocupa la mayor parte de la aplicación, por lo que obliga a
   renunciar a otras funciones o a usar una imagen de firmware aparte.

---

## 4. Arquitectura propuesta (modelo híbrido)

### 4.1 Paquetes frontend declarativos

Un módulo de interfaz es un paquete en LittleFS:

```text
/littlefs/www/modules/<id>/
├── module.json      # manifiesto: id, versión, título, permisos, puntos de entrada
├── index.html       # interfaz del módulo (contenido de un iframe)
├── module.css       # estilos opcionales
└── module.js        # lógica de la interfaz
```

- El manifiesto declara `id`, `label`, `version`, `permissions` y los puntos de
  entrada.
- La interfaz se monta en un `iframe` con `sandbox="allow-scripts"`; el padre
  expone una API mínima (`postMessage` con validación del origen del mensaje y
  del esquema).
- El frontend actual carga el catálogo desde la API y renderiza la entrada en
  el menú; así los paquetes añadidos aparecen sin tocar el firmware.
- Ventajas: coste de flash mínimo, actualización por HTTP, reversibilidad
  inmediata. Límites: sin acceso directo a la NVS ni a tareas programadas; solo
  a las acciones del runtime que declara su manifiesto.

### 4.2 Módulos C++ compilados

- Se implementan como componentes ESP-IDF con una interfaz estable, por ejemplo
  `ModuleDescriptor` con `id`, `label`, `permissions`, `on_register()`,
  `on_unregister()` y `routes()`.
- El registro de módulos (`ModuleService`) los conoce al compilar; cada módulo
  nativo aporta sus rutas y se puede activar o desactivar en caliente.
- Son la única opción con acceso directo a periféricos, y por tanto la que
  exige confianza: se compilan con el firmware y no se distribuyen de forma
  independiente.

### 4.3 Runtime de scripts (QuickJS o WAMR)

Es la pieza que hace posible «instalar un módulo escrito en JS o WASM» sin
recompilar. El diseño común es:

1. **Carga**: el bytecode se lee de LittleFS, se valida (tamaño, versión,
   firma opcional) y se instancia en un runtime por módulo.
2. **Aislamiento**: cada módulo recibe una instancia propia con límites de
   memoria, un timeout por llamada y una tabla de funciones de anfitrión
   autorizadas por el manifiesto de permisos.
3. **Funciones de anfitrión**: `http.request`, `storage.read/write` (con ámbito
   limitado al directorio del módulo), `schedule.create`, `log.write` y
   `metrics.read`. Cada una exige el permiso correspondiente y valida sus
   argumentos.
4. **Ciclo de vida**: `install`, `enable`, `disable`, `uninstall`; el runtime se
   destruye al desactivar el módulo y se liberan sus recursos.

Diferencias entre runtimes:

- **QuickJS**: más pequeño y con integración sencilla (`esp_http_client` como
  API C). Su límite de memoria por contexto y el `interrupt handler` permiten
  acotar CPU. **Integrado** (`components/quickjs/` + `QuickJsService`, acción
  `script.run` del runtime de módulos, que expone `module.call` con las mismas
  comprobaciones de permisos). Medido en el hardware validado:
  - Flash: ~422 KB (el firmware pasa de 2,15 MB a 2,57 MB, el 98 % de
    `factory`). Cabe, pero consume casi todo el margen.
  - RAM: **149 KB** solo para crear el contexto (medido con
    `JS_ComputeMemoryUsage`, 32 y 64 bits), con 52 KB libres en la placa. Por
    eso `QUICKJS_ENABLED` está desactivado por defecto: hace falta una placa
    con más RAM (PSRAM) para ejecutar scripts en el dispositivo. Con la
    bandera apagada el enlazador descarta el motor y no cuesta flash.
  - El límite duro es la RAM, no la flash: un intérprete o un WASM más
    pequeño tampoco resolvería el contexto base de QuickJS.
- **WAMR**: formato WASM interoperable, WASI para sistema de archivos limitado
  y `fuel`/timeouts para cotas de ejecución. Es la opción con mejor
  perspectiva a largo plazo y con menor coste de mantenimiento del sandbox,
  pero ocupa más flash.

### 4.4 MicroPython

- MicroPython ofrece la mejor experiencia para el usuario final, pero el
  núcleo ocupa entre 600 KB y 1,2 MB de flash. **Descartado** como módulo
  instalable en caliente: con el margen actual (~474 KB con BLE y túnel) ni
  siquiera entra, y comerse casi toda la aplicación dejaría sin margen ni
  para un runtime más pequeño ni para el cliente del túnel.
- Además, su aislamiento es débil: el código Python puede llamar a módulos C
  sin un sandbox real.
- Alternativa realista para quien quiera Python: el **módulo remoto** descrito
  en 3.3 (el Python se ejecuta fuera y el ESP32 solo lo llama por HTTP) o una
  variante de firmware con MicroPython compilado dentro.

### 4.5 Manifiesto y API propuesta de instalación

#### Manifiesto (`module.json`)

```json
{
  "id": "termostato",
  "version": "1.2.0",
  "label": "Termostato",
  "description": "Control de temperatura del ambiente",
  "author": "usuario local",
  "type": "frontend",
  "entry": "index.html",
  "style": "module.css",
  "script": "module.js",
  "icon": "icon.svg",
  "permissions": ["storage", "http", "schedule", "metrics"],
  "http": {
    "allowed_hosts": ["192.168.0.10"],
    "max_response_bytes": 65536
  },
  "storage": {
    "max_bytes": 16384
  },
  "api": {
    "base": "/api/modules/termostato"
  }
}
```

Campos obligatorios: `id` (identificador único, `[a-z0-9-]`), `version`
(semver), `label` y `type` (hoy solo `frontend`). El resto es opcional y
define los límites del módulo.

Campo obsoleto, conservado por compatibilidad con los manifiestos ya
instalados:

| Campo | Efecto |
|---|---|
| `same_origin` (booleano, por defecto `false`) | **Ignorado.** El marco del módulo se monta siempre con `sandbox="allow-scripts"` (origen opaco): con `allow-same-origin` el marco podría leer el token de administración y el DOM del panel. El firmware avisa en el log cuando un manifiesto lo pide. Web Bluetooth solo está disponible en la sección **Bluetooth** del panel (que no es un marco); un paquete consulta el periférico con la acción `bluetooth.status`. |

#### API

| Método | Ruta | Descripción |
|---|---|---|
| `GET` | `/api/modules/catalog` | Lista los paquetes instalados y su estado |
| `GET` | `/api/modules/{id}` | Devuelve el descriptor de un módulo |
| `GET` | `/api/modules/{id}/asset?path=…` | Sirve un fichero del directorio privado del módulo (la ruta es relativa a ese directorio) |
| `POST` | `/api/modules/install` | Registra un paquete ya subido (`{"id": "…"}`) |
| `PUT` | `/api/modules/{id}` | Vuelve a validar el manifiesto tras actualizar sus archivos |
| `DELETE` | `/api/modules/{id}` | Desinstala el módulo y sus datos |
| `POST` | `/api/modules/{id}/enable` | Activa el módulo |
| `POST` | `/api/modules/{id}/disable` | Desactiva el módulo |
| `POST` | `/api/modules/{id}/invoke` | Invoca una acción del módulo (`action`, `params`) |

Reglas de la API:

- Todas las rutas exigen el token de administración si `ADMIN_TOKEN` está
  configurado (`X-Admin-Token` o `Authorization: Bearer`).
- `install` devuelve `201 Created` con el descriptor; si el `id` ya existe,
  `409 already_installed` y hay que usar `PUT`.
- Un módulo que viola su manifiesto (por ejemplo, pedir un permiso no
  declarado) se rechaza con `403 module_permission_denied`.
- Un módulo integrado no se puede desinstalar: `403 builtin_module`.
- El registro de módulos ya existente (`GET/PUT /api/modules`) se mantiene para
  las secciones **del panel**; los paquetes instalados aparecen en la misma
  lista, con `origin: "builtin"` o `origin: "installed"`.
- `GET /api/modules/catalog` lista **solo** los paquetes del usuario: las
  secciones del panel no son paquetes y no aparecen en el catálogo.

#### Acciones del runtime

El backend expone un conjunto **cerrado** de acciones. Cada una comprueba el
permiso del manifiesto antes de ejecutarse:

| Acción | Permiso | Qué hace |
|---|---|---|
| `storage.list` | `storage` | Lista los ficheros del directorio privado del módulo |
| `storage.read` | `storage` | Lee un fichero del directorio privado |
| `storage.write` | `storage` | Escribe un fichero (texto o base64) |
| `storage.delete` | `storage` | Borra un fichero del directorio privado |
| `http.request` | `http` | Petición HTTP a un host permitido por el manifiesto |
| `metrics.read` | `metrics` | Lee las métricas del dispositivo |
| `schedule.list` | `schedule` | Lista las tareas programadas |
| `log.write` | `log` | Escribe una línea en el log del dispositivo |
| `bluetooth.status` | `bluetooth` | Estado del periférico BLE |
| `camera.discover` | `camera` | Descubre cámaras ONVIF por WS-Discovery (multicast UDP) |
| `camera.rtsp_probe` | `camera` | Sondea un stream RTSP (`OPTIONS` + `DESCRIBE`) y devuelve los datos del SDP |
| `camera.capture` | `camera` | Captura un fotograma clave H.264 de un stream RTSP y lo guarda en el directorio privado del módulo (Annex-B, tope de 160 KiB) |

La acción `asset` la resuelve **el panel**, no el firmware: devuelve un `data
URL` con el contenido del fichero para que el navegador lo use sin gastar RAM
del ESP32. El fichero lo pide el panel al firmware con
`GET /api/modules/{id}/asset?path=…`, que solo sirve ficheros del **directorio
privado del propio módulo**: la ruta es relativa a ese directorio y no puede
salir de él. Las secciones del panel no la usan: descargan sus ficheros con
`GET /api/files/download?path=…` y los convierten a URL de datos en el
navegador.

#### Flujo de instalación

1. El navegador abre el ZIP (el firmware no descomprime: no hay ninguna
   biblioteca de ZIP en la flash) y normaliza las rutas.
2. Cada fichero se sube con `PUT /api/files/modules/<id>/<ruta>` (cuerpo
   binario), que escribe en LittleFS con reemplazo atómico.
3. `POST /api/modules/install` con `{"id": "…"}` valida el manifiesto: campos
   obligatorios, `id` válido, versión, lista de permisos y límites
   (`max_bytes`, `allowed_hosts`), y comprueba que los ficheros declarados
   existen.
4. El módulo se registra en la NVS (`modcat` / `state`) con su estado.
5. El frontend recarga el catálogo y muestra la entrada nueva en el menú.

Desinstalar quita el módulo del registro y borra su directorio completo
(incluida su carpeta `data/`).

#### Secciones del panel

Las secciones que vienen con el firmware **no son paquetes**: su interfaz vive
directamente en `src/assets/index.html`, `src/assets/css/app.css` y
`src/assets/js/app.js`, y su descriptor (identificador, nombre, versión,
descripción, permisos y cuotas) está definido en C++ en la tabla
`native_sections[]` de `src/modules/module_catalog.cpp`. No hay manifiesto en
LittleFS ni iframe: son secciones del panel como `metrics` o `records`.

- No se pueden instalar ni desinstalar desde el panel (`403 builtin_module`).
- Se activan y desactivan desde **Configuración → Módulos**, como cualquier
  otra sección; su estado lo guarda el registro de módulos (`NVS: modules`).
- Para hablar con el firmware usan el runtime de acciones
  (`POST /api/modules/<id>/invoke` con `{"action":…,"params":…}`), que exige
  los permisos que declara su descriptor.
- Sus datos privados viven en el **área privada del firmware**
  (`private/<id>/data/`, es decir `/littlefs/private/<id>/data` en el volumen),
  fuera de la raíz web: el gestor de archivos no los muestra y la API de
  archivos responde `409 protected_file` si se intenta listar, subir o crear
  dentro de `private/`. La descarga (`GET /api/files/download`) sí está
  permitida: es la vía que usa la sección de Bluetooth para leer los ficheros
  recibidos.
- Sus **documentos** (ficheros JSON de nombre plano) no van a LittleFS: se
  guardan en **NVS**, igual que las tareas programadas. Cada sección tiene su
  espacio de nombres (`sec_cameras`, `sec_bluetooth`) y un blob JSON con la
  clave `state` que contiene todos sus documentos (`src/modules/section_store.{h,cpp}`).
  El runtime (`storage.list`, `storage.read`, `storage.write`, `storage.delete`)
  enruta a NVS los documentos de las secciones integradas y al almacenamiento
  el resto (binarios, carpetas). Al arrancar, el firmware mueve a NVS los
  documentos que quedaron en LittleFS y borra las copias antiguas.

- `cameras`: cámaras HTTP, descubrimiento ONVIF (WS-Discovery por multicast y
  difusión), perfiles, instantáneas, control PTZ, sonda RTSP y **vista previa**:
  el firmware captura un fotograma clave H.264 del stream (`camera.capture`) y
  lo guarda en `private/cameras/data/capturas/<nombre>.h264` (Annex-B, tope de
  160 KiB); el navegador lo decodifica con WebCodecs y lo pinta en un
  `<canvas>`. Las capturas son transitorias: el panel borra el fichero en
  cuanto lo descarga y el firmware borra las capturas H.264 anteriores antes de
  capturar otra. El ESP32 no decodifica vídeo: la reproducción en directo queda
  en el navegador.
- `bluetooth`: enlace BLE con el móvil, envío de ficheros y reproductor.

La carpeta `modules/` de LittleFS queda reservada a los paquetes que instala
el usuario. Al arrancar, el firmware borra los ficheros heredados de
`native/<id>/` (los que se sembraban en versiones anteriores), **muda** sus
datos privados (`native/<id>/data/` → `private/<id>/data/`, con renombrado y
copia recursiva como plan B) y elimina la carpeta `native/` vacía.

---

## 5. Seguridad

| Superficie | Riesgo | Mitigación implementada |
|---|---|---|
| Instalación remota | Subir un paquete arbitrario | Solo por API autenticada; el manifiesto se valida en el backend (campos, tipos, permisos conocidos, ficheros declarados) |
| Marco del módulo | Acceder al DOM y a los datos del panel | `iframe` con `sandbox="allow-scripts"` (origen opaco, **siempre**: el campo `same_origin` ya no se concede) y `referrerpolicy="no-referrer"`; el padre valida `event.source` de cada mensaje |
| Secciones del panel | Un paquete suplantar una sección integrada | Los identificadores de las secciones están en la tabla `native_sections[]` del firmware: `install` los rechaza y nunca se sustituyen por un paquete |
| Puente de acciones | Pedir acciones sin permiso | Cada acción comprueba el permiso del manifiesto antes de ejecutarse (`403 module_permission_denied`) |
| Acceso a secretos | Leer `ADMIN_TOKEN`, contraseña Wi-Fi o claves NVS | Nunca se exponen; el puente solo expone las acciones de la tabla anterior |
| Sistema de archivos | Escribir fuera del directorio del módulo | Rutas relativas al directorio privado del módulo, sin `..`, sin componentes ocultos |
| Lectura de datos ajenos | Leer los datos privados de otro módulo o del área privada del firmware | El firmware resuelve la ruta de `GET /api/modules/{id}/asset` y `storage.*`: siempre dentro del directorio privado del módulo que pregunta. El terminal tampoco lista ni lee esas rutas |
| Red | Peticiones a destinos internos o metadatos | Lista de hosts permitidos por el manifiesto (las secciones del panel la guardan en su configuración privada), tiempo y tamaño de respuesta acotados |
| Rendimiento | Hambruna de las tareas del sistema | Las acciones se ejecutan de forma síncrona y acotada dentro de la tarea del servidor HTTP; la cola del programador no se usa |
| Almacenamiento compartido | Que dos tareas usen LittleFS a la vez | Mutex recursivo en el servicio de archivos: el servidor HTTP, la terminal y el host BLE se serializan |

> Las mitigaciones de los runtimes de scripts (límite de memoria, gas de
> instrucción, tiempo máximo por llamada) siguen siendo de diseño: no hay
> ningún runtime de terceros integrado.

## 6. Riesgos

1. **Flash de la aplicación**: la partición `factory` es de 2,5 MiB y con el
   túnel SSH y el periférico BLE activados ocupa 2.146.447 B (81,9 %): quedan
   **~474 KB**. Un runtime de scripts pequeño (QuickJS) entra, pero el margen
   es estrecho: WAMR no cabe, y un runtime mayor obligaría a redimensionar las
   particiones (la flash es de 4 MB, `littlefs` ocupa 896 KiB y `db` 512 KiB)
   o a aceptar una build sin Bluetooth.
2. **RAM**: sigue siendo el recurso escaso. WAMR necesita reservas de cientos
   de KB; el presupuesto real del dispositivo es de ~211 KB libres en
   ejecución y ~104 KB como mínimo histórico. Un módulo con varias instancias
   simultáneas puede agotarlo, de modo que las cuotas por módulo son
   obligatorias.
3. **Actualización**: no hay particiones OTA; hoy la actualización exige USB.
   Un sistema de módulos serio exige decidir entre OTA, doble partición de
   LittleFS o reinstalación por USB.
4. **Fragmentación**: muchos módulos en LittleFS y RAM dinámica pueden degradar
   el sistema; conviene un asignador de tamaño fijo para las instancias.
5. **Mantenimiento**: cada runtime de terceros añade una dependencia que hay
   que revalidar contra cada versión de ESP-IDF.

## 7. Hoja de ruta por fases

### Fase 0 — Registro de módulos (completada en esta versión)

- `ModuleService` con persistencia en NVS.
- API `GET/PUT /api/modules`.
- Panel «Módulos» en Configuración con interruptores.
- Los módulos desactivados se ocultan del menú y su API responde `403`.

### Fase 1 — Paquetes frontend instalables (completada en esta versión)

- Manifiesto `module.json` y validación en el backend (`ModuleCatalog`).
- Endpoint `GET /api/modules/catalog` con los paquetes instalados.
- Montaje en `iframe` con `sandbox="allow-scripts"` (siempre con origen opaco:
  el campo `"same_origin"` del manifiesto ya no se concede).
- Bridge `postMessage` con permisos mínimos (`storage`, `http`, `metrics`,
  `schedule`, `log`, `bluetooth`, `camera`).
- Instalación desde la interfaz: el navegador abre el ZIP y sube los ficheros;
  el firmware valida el manifiesto y registra el módulo.
- Dos secciones integradas en el panel que ya usan el sistema: `cameras` y
  `bluetooth` (con su interfaz en `index.html` / `app.css` / `app.js` y su
  descriptor en C++, sin iframe ni paquete).

### Fase 2 — Runtime de scripts (QuickJS primero)

- Añadir el runtime como componente ESP-IDF y medir el tamaño real.
- **El presupuesto de flash ya está resuelto**: la partición `factory` es de
  2,5 MiB y, con el túnel y Bluetooth activados, quedan ~532 KB (la flash son
  4 MB: `littlefs` ocupa 896 KiB y `db` 512 KiB). Sigue siendo el recurso
  escaso: un runtime de scripts consumirá la mayor parte de ese margen.
- Anfitrión con funciones `http`, `storage`, `schedule`, `metrics` y `log`.
- Cuotas por módulo: memoria, tiempo de ejecución, número de instancias.

### Fase 3 — WASM (WAMR) y migración

- Mismo modelo de anfitrión sobre WASI.
- Migración de los módulos JS al formato WASM cuando el ecosistema lo justifique.

### Fase 4 — Módulos C++ instalables (opcional)

- Registro de módulos compilados en el firmware.
- Distribución de binarios firmados con verificación de integridad en el
  arranque.

## 8. Decisiones pendientes

1. ¿Ampliar la partición `factory` o mantener una build separada con el
   runtime? **Resuelto**: `factory` ya es de 2,5 MiB y sobran ~550 KB con BLE
   y túnel activados.
2. ¿QuickJS o WAMR como primer runtime? (Recomendación: QuickJS por tamaño;
   WAMR como destino a medio plazo. Falta medir el tamaño real de QuickJS
   compilado contra ESP-IDF 6.1.0.)
3. ¿MicroPython como variante de firmware o descartar? (Recomendación:
   **descartar** en esta placa; ofrecer el módulo remoto HTTP como
   alternativa.)
4. ¿El paquete de un módulo puede contener código nativo? (Recomendación: no;
   el código nativo solo mediante compilación del firmware.)

## 9. Exposición del panel fuera de la LAN: cloudflared y Quick Tunnels

> **Decisión tomada: Quick Tunnels quedan DESCARTADOS.** No se va a implementar
> ni el alta del túnel sin cuenta, ni el cliente nativo del edge, ni ninguna
> variante de `cloudflared` dentro del ESP32. Esta sección se conserva como
> documentación del análisis y de las alternativas reales (host en la LAN,
> `frxbg/esp-cf-tunnel` con túnel nombrado, SSH/Pinggy), no como hoja de ruta.
> Lo que sí queda vigente es la recomendación final de la sección
> **«Veredicto»**: ejecutar `cloudflared` en un equipo de la red local.

La pregunta habitual al instalar un panel en un dispositivo doméstico es cómo
acceder a él desde Internet **sin abrir puertos** en el router. Cloudflare
Tunnel (y su variante Quick Tunnels) es la respuesta estándar.

### Qué es Quick Tunnels

- `cloudflared` es el agente que establece el túnel. Es un binario escrito en
  Go de unos 30 MB, pensado para PC, servidores y contenedores.
- Un Quick Tunnel no necesita cuenta, dominio ni credenciales: al ejecutarlo
  se obtiene una URL aleatoria del tipo
  `https://<aleatorio>.trycloudflare.com` que apunta al servicio local.
- La documentación oficial es de Cloudflare y lo marca explícitamente como
  herramienta de **pruebas y desarrollo**, no de producción.
- Límites conocidos: sin SLA, la URL cambia en cada reinicio, sin soporte de
  Server-Sent Events, y un máximo de 200 peticiones en vuelo.

### Por qué no se puede ejecutar `cloudflared` en el ESP32

| Requisito | ESP32 | `cloudflared` |
|---|---|---|
| Binario | firmware C/C++ | binario Go de ~30 MB |
| Flash | 2,5 MiB de aplicación (47,1 % usado) | ~30 MB |
| RAM | 320 KB | cientos de MB |
| Sistema de archivos | POSIX mínimo (newlib/picolibc) | Linux/macOS/Windows |

No cabe ni de lejos. La pregunta interesante no es si cabe el binario, sino si
cabe **el protocolo**, y esa pregunta se responde en la sección siguiente.

### Protocolo real del Quick Tunnel (leído en el código Go de `cloudflared`)

El protocolo **no está documentado por Cloudflare**: se ha deducido del código
fuente del agente (`connection/`, `tunnelrpc/`, `cmd/cloudflared/tunnel/`).

#### 1. Alta del túnel (sin cuenta)

`POST https://api.trycloudflare.com/tunnel` (el `quick-service` por defecto).
El cuerpo puede ir vacío o ser `{"auth_mode":"otp"}`. La respuesta es:

```json
{
  "success": true,
  "result": {
    "id": "...",
    "name": "...",
    "hostname": "<aleatorio>.trycloudflare.com",
    "account_tag": "...",
    "secret": "<base64>"
  },
  "errors": []
}
```

El campo `secret` es la credencial del túnel y hay que enviarla después al
edge en el registro.

#### 2. Conexión con el edge

| Modo | Nombre TLS (SNI / ALPN) | Puerto | ALPN |
|---|---|---|---|
| HTTP/2 | `h2.cftunnel.com` | 7844 (TCP) | `h2` |
| QUIC | `quic.cftunnel.com` | 7844 (UDP) | `argotunnel` |

Detalle importante, verificado contra el DNS público: `h2.cftunnel.com` y
`quic.cftunnel.com` **no se resuelven** (no existen como nombres públicos). Son
solo el *SNI* y el *ALPN* del TLS. La dirección a la que hay que conectarse es
la del **edge regional**:

```text
region1.v2.argotunnel.com   ->  198.41.192.7, .47, .27, .67, .37, .57, .77, .107, .167, .227
region2.v2.argotunnel.com   ->  (misma familia, otras IP)
```

Es decir, el flujo real es: resolver `region1.v2.argotunnel.com`, abrir TCP al
puerto 7844 y hacer el handshake TLS con `ServerName = h2.cftunnel.com` y
`NextProtos = ["h2"]`.

El cliente anuncia `MaxConcurrentStreams = math.MaxUint32`: el edge no limita
el número de streams concurrentes del cliente.

**Obstáculo adicional discovered en el edge**: en el puerto 7844 el edge no
presenta un certificado público, sino uno de tipo *origin*:

```text
subject=O=CloudFlare, Inc., OU=CloudFlare Origin CA, CN=CloudFlare Origin Certificate
issuer=C=US, ..., OU=CloudFlare Origin SSL ECC Certificate Authority
```

Esa CA no está en ningún bundle público, así que un cliente del ESP32 no
podría validar el edge con el bundle de mbedTLS: necesitaría el *Origin SSL ECC
CA* de Cloudflare, un anclaje explícito o validación débil **para esa
conexión**. (En el puerto 443 con el mismo SNI, el edge responde con un
certificado DV caducado de COMODO para `ssl881653.cloudflaressl.com`, o sea
que 443 no es el puerto correcto para el tunnel.)


#### 3. El rol está invertido

Este es el punto decisivo: **el edge de Cloudflare es el cliente HTTP/2 y
`cloudflared` se comporta como el servidor**. En el código Go, `cloudflared`
levanta un `http2.Server` y llama a `ServeConn` sobre la conexión TLS ya
establecida. Las peticiones del edge hacia el origen llegan como streams
HTTP/2 normales (con cabeceras HTTP/2 nativas, sin serializar).

Es decir: el ESP32 no necesitaría un *cliente* HTTP/2, sino un **servidor
HTTP/2**.

#### 4. Stream de control y RPC

El edge abre un stream HTTP/2 con la cabecera interna:

```text
Cf-Cloudflared-Proxy-Connection-Upgrade: control-stream
```

(`InternalUpgradeHeader` + `ControlStreamUpgrade` en `connection/http2.go`).

Dentro de ese stream viaja el registro, y aquí está la corrección importante
respecto a una primera versión de este documento: **el RPC no es ConnectRPC,
es Cap'n Proto RPC** (`zombiezen.com/go/capnproto2/rpc`), con la definición de
mensajes en `tunnelrpc/proto/tunnelrpc.capnp`.

La llamada de registro es:

```text
RegistrationServer.registerConnection(
    auth:      TunnelAuth{accountTag, tunnelSecret},
    tunnelId:  uuid,
    options:   ConnectionOptions,
    connIndex: uint8,
    edgeAddress: net.IP) -> ConnectionDetails
```

y se transporta sobre `rpc.StreamTransport`, que empaqueta el stream de control
como un mensaje Cap'n Proto de longitud delimitada.

#### 5. Proxy de las peticiones del usuario

- El edge envía cada petición HTTP del visitante como un stream HTTP/2
  hacia el ESP32, con sus cabeceras HTTP/2 nativas.
- La respuesta del ESP32 **no viaja como cuerpo del stream**: se serializa en
  la cabecera `cf-cloudflared-response-headers`, un base64 de pares
  `nombre:valor;` separados por punto y coma. La cabecera
  `cf-cloudflared-response-meta` lleva metadatos (origen de la respuesta y si
  está limitada por flujo).
- `cf-cloudflared-request-headers` está definida en `connection/header.go`
  pero **no se usa** en la versión actual del código.
- Los WebSockets se negocian con
  `Cf-Cloudflared-Proxy-Connection-Upgrade: websocket`.

### Coste de una reimplementación mínima en C

| Componente | Qué hay que escribir | Tamaño estimado |
|---|---|---|
| Servidor HTTP/2 | Frames (SETTINGS, HEADERS, DATA, WINDOW_UPDATE, RST_STREAM, GOAWAY) y **HPACK completo**: tabla estática, tabla dinámica y decodificación Huffman | 2.500–4.500 líneas |
| Cap'n Proto | Segmentos, punteros, estructura de mensajes, bootstrap/call/return del RPC | 1.000–2.500 líneas |
| TLS con ALPN `h2` | `esp_tls`/mbedTLS ya lo soporta; solo hay que pedir el ALPN | ~200 líneas |
| Conexión al edge | Registro, asignación de streams, traducción de cabeceras | ~800 líneas |
| **Total** | | **4.000–8.000 líneas, 100–150 KB de flash, 60–100 KB de RAM** |

Restricciones importantes:

- **HPACK no se puede recortar**: HTTP/2 exige la tabla estática completa y
  las actualizaciones de la tabla dinámica. No hay un subconjunto "mínimo"
  válido.
- **QUIC es inviable**: implicaría implementar el protocolo completo con su
  cifrado de paquetes y su recuperación de pérdida.
- El protocolo **no es una API pública**: puede cambiar sin aviso y no hay
  garantía de compatibilidad. Es el mismo riesgo que depender de un binario
  de un tercero, pero con el trabajo de mantenimiento añadido.
- El bundle de certificados debe ser el **completo** y además incluir una raíz
  que el IDF no trae: la cadena de `api.trycloudflare.com` termina en
  *GlobalSign Root CA* (WE1 de Google Trust Services → GTS Root R4 cruzado →
  GlobalSign Root CA) y esa raíz **no está** ni en el conjunto reducido de 40
  autoridades ni en `cacrt_all.pem` (145), porque se retiró del almacén NSS. Con
  el bundle del IDF la respuesta es `No matching trusted root certificate
  found` y la conexión falla con `ESP_ERR_HTTP_CONNECT`. Solución aplicada en
  este firmware: `CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE` con
  `certs/globalsign_root_ca.pem` (bundle final de 148 anclas, +384 B de flash).
- La conexión con el **edge** tiene otro problema de confianza: en el puerto
  7844 el edge presenta un *CloudFlare Origin Certificate*, cuya CA no es
  pública. Para esa conexión haría falta el *Origin SSL ECC CA* de Cloudflare,
  un anclaje explícito o validación débil y aislada.

### Alternativa A — `frxbg/esp-cf-tunnel`: cliente nativo ya escrito

Existe un proyecto que resuelve **exactamente** el problema del cliente nativo
del edge, en C y para ESP-IDF:

- <https://github.com/frxbg/esp-cf-tunnel> — MIT, v0.3.2.
- Cliente nativo en C que habla el protocolo de Cloudflare Tunnel: **nghttp2 +
  HPACK** para el HTTP/2 y **cJSON** para el JSON.
- Apunta a **ESP-IDF 6.1**, la misma versión que usa este proyecto.
- Incluye `patches/esp-idf-v6.1` y `tools/prepare_idf_tls.py`.
- Probado en un **ESP32-S3** (el ejemplo usa una flash de 16 MiB y 8 MB de
  PSRAM), no en el ESP32 clásico de este panel.

Qué aporta y qué le falta:

| | `frxbg/esp-cf-tunnel` | Lo que necesita este panel |
|---|---|---|
| Tipo de túnel | **Nombrado** (cuenta, token y hostname) | Quick Tunnel (sin cuenta) |
| HTTP/2 + HPACK | Implementado | — |
| TLS contra el edge | Preparado | El edge presenta un *CloudFlare Origin Certificate* (CA no pública), no una cadena pública |
| Target probado | ESP32-S3 con PSRAM | NodeMCU-32S, ESP32-D0WD-V3, 4 MB de flash, **sin PSRAM** |

Conclusión: el proyecto es **la referencia correcta del lado del cliente**, y
ahorra todo el trabajo de Reverse Engineering descrito en las secciones
anteriores. Pero **no implementa Quick Tunnels** (exige cuenta de Cloudflare,
token y un hostname configurado) y está probado sobre un ESP32-S3 con PSRAM,
mientras que este panel corre en un ESP32 de 320 KB de RAM y 4 MB de flash. Por
eso se documenta como referencia y no se integra: el coste de portar (adaptar el
almacenamiento del certificado *origin* al ESP32 clásico y revalidar el
consumo de RAM) no compensa frente a ejecutar `cloudflared` en la LAN.

### Alternativa B — túnel SSH (Pinggy y similares)

Otra vía es un túnel SSH estándar en lugar del protocolo de Cloudflare:

- Protocolo SSH bien documentado: KEX `curve25519-sha256`, cifrado
  `chacha20-poly1305`, host key `rsa-sha2-512`, autenticación por clave pública
  o contraseña, y las extensiones `tcpip-forward` + `forwarded-tcpip` para
  reenviar puertos.
- Un cliente SSH **mínimo** (el que necesita este panel: solo `direct-tcpip`)
  se estima en **1.500–3.000 líneas**, **50–80 KB de flash** y **15–25 KB de
  RAM**. Con `libssh2` el código propio baja, pero el peso total sube a unos
  **70 KB**.
- El ESP32 necesitaría resolver y validar el certificado del servidor SSH con
  **SNI/ALPN**, y el edge de Cloudflare presenta un certificado *origin* (CA no
  pública) en lugar de una cadena pública, lo que complica la validación.

Veredicto: es **técnicamente viable** y mucho menos frágil que reimplementar
Cap'n Proto sobre HTTP/2, pero el coste de desarrollo sigue siendo alto para el
beneficio que aporta frente a `cloudflared` en un host de la LAN.

### Veredicto

Con el rebalanceo de particiones el cliente en C pasa de «inviable» a
**«posible pero frágil»**: el espacio de flash y de RAM da de sí, pero el
trabajo son varios miles de líneas de protocolo no documentado que hay que
mantener sincronizadas con Cloudflare.

**Recomendación: ejecutar `cloudflared` en un host de la LAN.** Es la opción
práctica, robusta y con muy poco trabajo:

```bash
# En cualquier equipo de la red local (Raspberry Pi, PC, NAS, contenedor)
cloudflared tunnel --url http://192.168.0.189
```

- El equipo de la LAN es quien sale a Internet; **no hay que abrir ningún
  puerto** en el router.
- El ESP32 sigue sirviendo el panel por HTTP en la red local: no requiere
  cambios de firmware.
- Con `ADMIN_TOKEN` configurado, el túnel queda protegido por el token Bearer
  del panel.

Alternativas equivalentes en esa misma posición: `tailscale funnel`, `ngrok`,
`zrok`, `localhost.run` o un servidor de WireGuard en un VPS.

La implementación en C del cliente del edge tiene sentido solo como ejercicio
técnico o si el dispositivo **no** tiene ningún host de la LAN al que
engancharse (por ejemplo, un dispositivo aislado que deba abrir el túnel por
sí mismo). En ese caso, el orden de trabajo razonable es: primero el alta del
túnel por HTTP (`POST /tunnel`), después el stream de control con el registro
Cap'n Proto y, por último, el proxy de peticiones.

### Requisito previo de seguridad

En el dispositivo validado `ADMIN_TOKEN` está vacío, de modo que
`GET /api/health` responde `authentication_required: false`. **Antes de exponer
el panel por un túnel hay que configurar `ADMIN_TOKEN` en `.env`, recompilar y
flashear**, además de:

- poner el token en la sesión del navegador (Configuración → Acceso);
- desactivar los módulos que no se necesiten desde Internet;
- recordar que un Quick Tunnel es público: cualquiera con la URL llega al panel
  (el token es lo único que lo protege).

## 10. Referencias

- Registro y API de módulos: `src/modules/module_service.cpp`,
  `src/http/http_server.cpp`.
- Particiones y sizes: `partitions.csv`, `sdkconfig.defaults`.
- Análisis del sistema de archivos actual: `src/storage/filesystem_service.cpp`.
- Quick Tunnels: <https://developers.cloudflare.com/tunnel/get-started/quick-tunnels/>
- Cliente nativo del edge ya escrito en C para ESP-IDF:
  <https://github.com/frxbg/esp-cf-tunnel> (MIT, v0.3.2; nghttp2 + HPACK +
  cJSON; `patches/esp-idf-v6.1`, `tools/prepare_idf_tls.py`; probado en
  ESP32-S3; **no implementa Quick Tunnels**).
- Túneles SSH: <https://pinggy.io/> y la especificación OpenSSH de las
  extensiones `tcpip-forward` / `forwarded-tcpip`.
- Código de `cloudflared`: <https://github.com/cloudflare/cloudflared>
  (paquetes `connection`, `quic`, `tunnelrpc`, `quicktunnelauth`, `proxy`,
  `ingress`).
- Ficheros concretos usados para caracterizar el protocolo:
  `cmd/cloudflared/tunnel/quick_tunnel.go` (alta del túnel),
  `connection/protocol.go` (servidores y ALPN), `connection/http2.go`
  (rol invertido y stream de control), `connection/header.go` (cabeceras
  internas), `tunnelrpc/registration_client.go` y
  `tunnelrpc/proto/tunnelrpc.capnp` (RPC Cap'n Proto).
- Bundle de certificados: `components/mbedtls/esp_crt_bundle/` de ESP-IDF
  (`cacrt_all.pem`, 145 raíces, y `cmn_crt_authorities.csv`, 40 raíces).
