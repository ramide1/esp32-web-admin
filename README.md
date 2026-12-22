# Panel web experimental para ESP32

Proyecto de ejemplo construido con **PlatformIO**, **ESP-IDF nativo** y **C++**. No utiliza Arduino IDE ni APIs de Arduino.

El ESP32 se conecta a una red Wi-Fi configurada, publica una interfaz web de administración y expone una API REST para consultar sus métricas, administrar los archivos almacenados en LittleFS (cualquier tipo de archivo), programar peticiones HTTP y activar o desactivar módulos del panel.

## Características

- Wi-Fi configurable mediante `.env`.
- Nombre del sitio configurable mediante la variable `SITE_NAME`.
- Política regulatoria de Wi-Fi configurable por país.
- Diagnóstico de visibilidad del SSID y de reconexión en el monitor serie.
- Servidor HTTP nativo de ESP-IDF (`esp_http_server`).
- Almacenamiento persistente en una partición LittleFS.
- Gestor de archivos con carpetas, rutas relativas, subida por streaming, reemplazo atómico, descarga y borrado recursivo.
- Interfaz responsive sin CDN ni dependencias externas.
- Métricas de RAM, PSRAM, CPU, uptime, tareas, flash y particiones.
- Token de administración opcional para las APIs protegidas (`X-Admin-Token` o `Authorization: Bearer`).
- Particiones reproducibles para NodeMCU-32S con 4 MB de flash.
- Programador de tareas HTTP con expresiones cron de cinco campos.
- Hora del dispositivo sincronizada por SNTP con `pool.ntp.org`.
- Activación y desactivación de módulos desde Configuración, con estado persistente.
- Interfaz multiidioma (español, inglés y portugués) con preferencia persistida en NVS.
- Módulo **Registros** con base de datos SQLite incrustada en el firmware, en una partición FAT independiente con wear-levelling.
- **Tablas propias**: el usuario define sus propias tablas y campos y guarda filas en ellas, con paginación.
- **Copias de seguridad**: descarga de la base de datos SQLite como fichero `.db` y restauración de una copia anterior.
- Tema claro/oscuro y cinco colores de acento, con preferencia persistida en el navegador.
- Avisos y confirmaciones con SweetAlert2, servido desde los propios assets del panel.
- **Túnel remoto**: cliente SSH inverso propio que publica el panel en Internet sin abrir puertos, con verificación de la clave del servidor, doble autenticación y el puerto reenviado enlazado solo en `localhost` del servidor remoto.
- **Sistema de módulos**: paquetes frontend instalables en caliente (ZIP), con manifiesto, permisos por módulo y puente de acciones limitadas.
- **Módulo integrado Cámaras IP**: descubrimiento ONVIF, perfiles, instantáneas, PTZ, sonda RTSP y vista previa (fotograma H.264 capturado por el ESP32 y decodificado en el navegador); además de cámaras HTTP simples.
- **Módulo integrado Bluetooth**: enlace BLE con el móvil (Web Bluetooth), envío de archivos al ESP32 y reproductor con la Media Session API.
- Recursos web minificados al publicarse: occupy menos espacio en LittleFS y en la flash.

## Interfaz

La navegación principal se divide en módulos y un módulo de configuración:

| Entrada | Identificador | Contenido |
|---|---|---|
| Resumen | `metrics` | Rendimiento del dispositivo: CPU, RAM, flash y uptime. |
| Archivos | `files` | Explorador de carpetas: listado, subida, descarga, creación y borrado de archivos y directorios de LittleFS. |
| Tareas programadas | `cron` | Alta, edición, pausa, borrado y ejecución manual de peticiones HTTP. |
| Terminal | `terminal` | Consola con una lista cerrada de comandos de diagnóstico del dispositivo. |
| Registros | `records` | Alta, edición y borrado de registros en SQLite, creación de tablas propias con sus campos y sus filas, y copias de seguridad de la base de datos. |
| Cámaras IP | `cameras` | Descubrimiento ONVIF, perfiles, instantáneas, PTZ, sonda RTSP, vista previa (fotograma H.264) y cámaras HTTP. |
| Bluetooth | `bluetooth` | Enlace BLE con el móvil, envío de archivos y reproductor multimedia. |
| Configuración | `settings` | Módulos, acceso administrativo, [túnel remoto](#túnel-remoto-pinggy), idioma, apariencia y desfase horario del programador. |

`Configuración` vive en la parte inferior del menú lateral, justo encima del selector de tema, y no se puede desactivar: es el acceso a la lista de módulos. Los demás módulos se pueden activar o desactivar desde el panel **Módulos** de Configuración; los desactivados desaparecen del menú y su API responde `403`.

El propio módulo `Configuración` **no aparece** en esa lista de interruptores, porque no se puede desactivar: siempre está disponible desde el pie del menú lateral.

### Módulos instalables

Además de las secciones del panel, este admite **paquetes frontend instalables en caliente**. Un paquete es una carpeta con un manifiesto `module.json` y sus recursos (HTML, CSS, JavaScript), que se instala desde **Configuración → Módulos instalados** subiendo un ZIP.

| Concepto | Comportamiento |
|---|---|
| Catálogo | `GET /api/modules/catalog` lista solo los paquetes instalados por el usuario y su estado. |
| Instalación | El navegador abre el ZIP y sube sus ficheros con `PUT /api/files/modules/{id}/…`; después `POST /api/modules/install` valida el manifiesto y da de alta el módulo. |
| Manifiesto | `module.json` declara `id`, `version`, `label`, `type`, `entry`, `style`, `script`, permisos y límites. |
| Permisos | `storage`, `http`, `metrics`, `schedule`, `log`, `bluetooth` y `camera`; el backend los comprueba antes de ejecutar cada acción. |
| Almacenamiento | Cada módulo tiene una carpeta privada (`modules/<id>/data/` para los paquetes y `private/<id>/data/` para las secciones del panel, fuera de la raíz web), con la cuota que declara el manifiesto. Los documentos JSON de las secciones del panel se guardan además en NVS. |
| Puente | El módulo se ejecuta en un `iframe` aislado y pide acciones al panel anfitrión con `postMessage`; el panel las ejecuta con el token de administración. |
| Altas y bajas | `GET /api/modules` unifica ambos: `origin: "builtin"` (secciones del panel, no desinstalables) e `origin: "installed"` (paquetes del usuario, que se pueden quitar). |

El marco del módulo se ejecuta con `sandbox="allow-scripts"`, sin acceso al mismo origen: no puede tocar el panel ni sus datos, solo hablar por el puente. El campo `"same_origin": true` del manifiesto **ya no se concede** (se ignora y se avisa en el log): con `allow-same-origin` el marco podría leer el token de administración y el DOM del panel. **Web Bluetooth** solo está disponible en la sección **Bluetooth** del panel, que no es un marco; un paquete usa la acción `bluetooth.status` para consultar el periférico.

La carpeta `modules/` de LittleFS queda reservada a los paquetes que instala el usuario. Al instalarlos aparecen en el menú lateral, como cualquier otra sección, y se quitan desde **Configuración → Módulos instalados**.

Dos secciones vienen **integradas** en el panel: su interfaz vive directamente en `index.html`, `app.css` y `app.js` (no hay iframe ni ficheros aparte), su descriptor está definido en C++ y no se pueden desinstalar. Se activan y desactivan desde el panel **Módulos** de Configuración, como las demás:

- **Cámaras IP** (`cameras`): descubrimiento ONVIF por WS-Discovery, perfiles, instantáneas (`GetSnapshotUri`), control PTZ y URL RTSP (`GetStreamUri`); además de cámaras HTTP simples, de la sonda RTSP y de la vista previa (el ESP32 captura un fotograma clave H.264 y el navegador lo decodifica). El ESP32 no decodifica vídeo: la reproducción queda en el navegador.
- **Bluetooth** (`bluetooth`): enlace BLE con el móvil, envío de archivos al ESP32 y reproductor multimedia.

Las dos hablan con el firmware con el runtime de acciones (`POST /api/modules/{id}/invoke` con `{"action":…,"params":…}`), igual que los paquetes del usuario, y guardan sus datos privados en `private/<id>/data/`, **fuera de la raíz web** (`/littlefs/private`): el gestor de archivos no las muestra y solo se llega a ellas con el token del panel.

Sus **documentos** (los ficheros JSON: la lista de cámaras, los hosts permitidos, la caché de Bluetooth y la lista de reproducción) se guardan en **NVS**, igual que las tareas programadas: un espacio de nombres por sección (`sec_cameras`, `sec_bluetooth`) y un blob JSON con la clave `state`. Al arrancar, el firmware mueve a NVS los documentos que quedaron en LittleFS. Los ficheros binarios (las instantáneas de las cámaras y el buzón de Bluetooth) siguen en `private/<id>/data/`.

El diseño, la API y la hoja de ruta están en [`docs/MODULE_SYSTEM.md`](docs/MODULE_SYSTEM.md).

### Bluetooth (BLE)

El firmware puede actuar como **periférico BLE** (NimBLE, sin emparejamiento) y publicar un servicio GATT propio:

| Característica | UUID (sufijo `7d8f000N-4e2b-4c9e-9c1a-1f0d2b3c4d5e`) | Uso |
|---|---|---|
| Servicio | `0001` | Servicio principal del dispositivo. |
| Comandos | `0002` | Escritura y notificación: órdenes JSON y sus respuestas. |
| Estado | `0003` | Lectura y notificación: estado del enlace y contadores. |
| Ficheros | `0004` | Escritura: cabecera JSON `{"name","size"}` y bloques binarios. |
| Lista de ficheros | `0005` | Lectura: ficheros recibidos por el ESP32. |

- El ESP32 se anuncia como `BLUETOOTH_DEVICE_NAME` (por defecto `ESP32 Admin`).
- Los ficheros recibidos se guardan en el almacenamiento privado de la sección (`private/bluetooth/data/inbox`).
- **Web Bluetooth exige un contexto seguro**: el enlace solo se puede establecer desde el túnel HTTPS o desde `localhost`. Con la IP de la red local el navegador no expone la API, aunque el ESP32 esté anunciándose.

Se activa en tiempo de compilación con `BLUETOOTH_ENABLED=true`; con `false` el compilador elimina toda la ruta BLE (0 B de flash).

### Cámaras IP (ONVIF y RTSP)

El módulo **Cámaras IP** trabaja con tres tipos de cámara: `http` (una imagen o un stream MJPEG), `onvif` y `rtsp`. El ESP32 **no decodifica vídeo**: descubre, consulta y fotografía; la reproducción en directo queda en el navegador.

| Pieza | Dónde se ejecuta | Qué hace |
|---|---|---|
| `camera.discover` | firmware | WS-Discovery por UDP: envía un `Probe` al grupo multicast `239.255.255.250:3702` **y a la dirección de difusión** `255.255.255.255:3702` (hay cámaras que solo contestan a la difusión) y recoge los `XAddrs` de las que responden. |
| `camera.rtsp_probe` | firmware | Sonda RTSP: `OPTIONS` y `DESCRIBE`, con autenticación **Basic** o **Digest** (MD5 propio), y lectura del SDP (códec, resolución, fotogramas, transporte). |
| `camera.capture` | firmware | Captura de un **fotograma clave**: `DESCRIBE`, `SETUP` (RTP sobre TCP intercalado), `PLAY` y reconstrucción del stream H.264 en Annex-B hasta el primer NAL de tipo IDR. El fichero queda en el almacenamiento privado de la sección. |
| ONVIF (SOAP) | la sección del panel (JavaScript) | `GetServices`, `GetProfiles`, `GetStreamUri`, `GetSnapshotUri` y control PTZ (`ContinuousMove`, `ContinuousZoom`, `Stop`), todo con la acción `http.request` del runtime. |
| Vista previa | la sección del panel (JavaScript) | Descarga el fotograma capturado y lo decodifica con **WebCodecs** (`VideoDecoder`): el NAL se pasa en formato AVCC y la descripción `avcC` se construye con el SPS y el PPS del propio stream. |

- El SOAP ONVIF se autentica con **WS-Security UsernameToken** (`PasswordDigest` con SHA-1). El sello se calcula en JavaScript puro porque `crypto.subtle` no existe en un contexto no seguro (el panel servido por la IP de la red local). Las cámaras que piden autenticación HTTP Basic/Digest sobre el propio SOAP no son compatibles: el módulo lo indica con un mensaje claro.
- El descubrimiento, la sonda RTSP y la captura viven en el firmware (`src/camera/camera_service.cpp`) porque necesitan sockets UDP multicast y TCP crudos, que no caben en la acción `http.request`.
- El digest RTSP usa un MD5 implementado en el propio servicio: mbedtls 4.x solo expone MD5 como API privada y el hash por PSA no es fiable en este ESP32.
- Las instantáneas se descargan con `http.request` (`binary` + `save_as`) al almacenamiento privado de la sección y se muestran como URL de datos: la imagen no pasa por la memoria del ESP32.
- Al dar de alta una cámara ONVIF el panel **captura su primera instantánea** y la pinta en la tarjeta. Si la cámara no la entrega (su servicio responde con un error), la tarjeta y el estado muestran el motivo en vez de quedarse con el marcador «Sin imagen».
- El descubrimiento tarda hasta **6 s**: la respuesta de la segunda cámara llegó 2,8 s después de la sonda.
- Cada cámara declara sus credenciales en su configuración privada; el ESP32 solo descarga de los **hosts permitidos** que guarda la sección.

#### Vista previa (fotograma H.264)

El botón **Vista previa** de cada cámara RTSP u ONVIF pide al ESP32 un fotograma y lo pinta en la tarjeta:

1. El firmware abre la sesión RTSP (`SETUP` con `Transport: RTP/AVP/TCP;unicast;interleaved=0-1`) y reconstruye el stream en **Annex-B** con el mismo criterio que `ffmpeg` (`rtpdec_h264`): los NAL simples y los agregados (STAP-A) se copian tal cual y los fragmentos (FU-A) se unen recoupriendo la cabecera del NAL. Hay cámaras que meten el Annex-B **dentro** de los fragmentos, así que el fotograma clave se detecta por el código de inicio, no por el tipo del fragmento.
2. La captura se corta en el primer NAL de tipo **IDR** y se guarda en `private/cameras/data/capturas/<nombre>.h264` (tope: **160 KiB**; un IDR de 720p ocupa unos 115 KiB).
3. El navegador descarga el fichero, lee el SPS y el PPS, monta la descripción `avcC` y decodifica el fotograma con `VideoDecoder`; la imagen se pinta en un `<canvas>`.

- Las capturas son **transitorias**: el panel borra el fichero en cuanto lo ha descargado y el firmware borra las capturas H.264 anteriores antes de capturar otra, así que la flash no se llena (queda solo la última).
- La captura ocupa la tarea HTTP del servidor unos **2–4 s** (igual que la sonda RTSP).
- Si el navegador no admite WebCodecs, el panel lo dice y no intenta nada más.


### Idioma de la interfaz

El panel habla español, inglés y portugués. El idioma se elige en **Configuración → Idioma** y se guarda en NVS (`settings` / `locale`), de modo que el dispositivo conserva la preferencia entre reinicios.

- El valor almacenado en el dispositivo es el que manda: al cargar la página, el panel consulta `GET /api/settings/locale` y adopta ese idioma.
- `localStorage` guarda el último idioma usado como caché, para que la interfaz no parpadee en español antes de responder el dispositivo.
- El HTML conserva el texto español como contenido de reserva: si el diccionario no tiene una clave, se muestra el texto original y el panel sigue siendo utilizable.
- El diccionario y el runtime (`t()`, `applyTranslations()`) viven dentro de `src/assets/js/app.js`, sin archivos adicionales, para no romper los dispositivos ya aprovisionados.

### Terminal

El módulo **Terminal** expone una consola con un subconjunto de comandos de diagnóstico. **No hay shell detrás**: la línea se divide en palabras y se despacha a una lista cerrada de comandos, de modo que el dispositivo nunca entrega la línea a un intérprete del sistema. No se admiten tuberías, redirecciones, comodines ni sustitución de variables.

| Comando | Qué hace |
|---|---|
| `help` | Lista los comandos admitidos. |
| `echo <texto>` | Repite el texto indicado. |
| `clear` | Limpia la pantalla (lo aplica la interfaz). |
| `uptime` | Tiempo de funcionamiento y frecuencia de CPU. |
| `memory` | Heap total, libre, mínimo y bloque mayor; PSRAM si existe. |
| `disk` | Uso de LittleFS. |
| `system` | Chip, revisión, cores, carga de CPU, flash y tareas. |
| `tasks` | Número de tareas FreeRTOS. |
| `partitions` | Mapa de particiones de la flash. |
| `ls [ruta]` | Lista el contenido de una carpeta. |
| `cat <ruta>` | Muestra un archivo (máximo 2 KB). |
| `mkdir <ruta>` | Crea una carpeta. |
| `rm <ruta>` | Elimina un archivo o una carpeta (los recursos del sistema están protegidos). |
| `modules` | Estado de los módulos del panel. |
| `schedules` | Tareas programadas configuradas. |
| `timezone` | Desfase horario del programador. |
| `locale` | Idioma de la interfaz. |
| `date` | Fecha y hora del dispositivo. |
| `version` | Versión de ESP-IDF con la que se compiló el firmware. |

La API está **protegida** con el mismo token Bearer que el resto del panel y responde `403 module_disabled` si el módulo Terminal está desactivado.

### Registros (SQLite)

El módulo **Registros** guarda filas en una base de datos SQLite real, incrustada en el firmware como componente propio (`components/esp32_sqlite`). La base de datos vive en una **partición FAT independiente** (`db`, 512 KiB) montada en `/db`, con el fichero de datos en `/db/records.db`. Al estar fuera de la raíz web, no se puede publicar ni descargar desde el explorador de archivos.

#### Por qué la base de datos no está en LittleFS

La primera versión guardaba `records.db` dentro de LittleFS y era inservible: LittleFS es *copy-on-write*, así que **cada escritura aleatoria copia el resto del fichero**. Un `UPDATE` sobre una base de 88 KiB tardaba 3,4 s y el coste crecía con el tamaño de la base; con cientos de filas el módulo se quedaba bloqueado y el sistema de archivos se corrompía al llenarse.

La solución es una partición FAT con *wear-levelling* (`esp_vfs_fat_spiflash_mount_rw_wl`): las escrituras van directamente al sector y el wear-levelling reparte el desgaste entre los bloques de la flash. El volumen FAT usa sectores de 4096 B, el mismo tamaño que el sector del wear-levelling.

| Partición | Antes (LittleFS) | Ahora (FAT + wear-levelling) |
|---|---|---|
| Escritura de 4 KiB | copia el resto del fichero | escribe solo el sector |
| `UPDATE` de una fila | 3,4 s (y growing) | ~0,9 s |
| Migración de una tabla | 4,8 s | ~1,9 s |
| Integridad ante corte de luz | se corrompe | diario de rollback en disco |

El VFS de SQLite sobre FAT es propio (`components/esp32_sqlite/sqlite_flash_vfs.c`) porque el de ESP-IDF no sirve: al leer más allá del final del fichero, `vfs_fat_pread` deja el puntero al final y el resto sale como `0xFF`, que SQLite interpreta como una cabecera corrupta («file is not a database»). El VFS propio comprueba el tamaño con `fstat` antes de leer y devuelve `SQLITE_IOERR_SHORT_READ` si el offset se sale.

#### Modo de diario y transacciones

- `journal_mode=PERSIST`: el diario de rollback se guarda **en disco**, así que un corte de luz en mitad de una transacción deja la base coherente. En modo `PERSIST` el fichero del diario se crea una vez y se reutiliza, de modo que no hay que borrarlo al terminar cada transacción (borrar ficheros de nombre largo —`records.db-journal`— en esta FAT es frágil).
- `synchronous=NORMAL` y `temp_store=MEMORY`: la página modificada se sincroniza al final de la transacción.
- Cada operación del CRUD se envuelve en **una única transacción explícita** (`BEGIN IMMEDIATE` … `COMMIT`). Sin esto SQLite abre y cierra una transacción por sentencia, y cada una paga su diario y su sincronización: en FAT eso multiplicaba por más de dos el coste de crear o editar una tabla.

#### Tablas propias

Además de la tabla `records` fija, el usuario puede crear sus propias tablas con los campos que necesite (texto, número, booleano y fecha) y gestionarlas desde **Registros → Tablas propias**:

- Cada tabla tiene nombre, descripción y hasta 8 campos; cada campo, nombre, tipo y si es obligatorio.
- Editar los campos de una tabla **migra** el esquema: se crea la tabla nueva con los datos copiados y se conserva la versión anterior, sin perder filas.
- Límites: 8 tablas, 8 campos por tabla, 500 filas por tabla y 256 caracteres por valor de texto.
- Las filas se listan **paginadas** (`limit`/`offset`, 100 por página), de modo que se pueden recorrer tablas con hasta 500 filas.

El esquema de las tablas propias se guarda en SQLite (`record_tables` y `record_table_fields`) y los datos de cada tabla en una tabla física propia (`rt_<id>_<versión>`), con columnas `c1`, `c2`…: la definición lógica (nombre y tipo de cada campo) vive en el esquema, no en los nombres de columna.

#### Copias de seguridad

El panel **Registros → Copia de seguridad** permite descargar la base de datos del dispositivo y restaurar una copia anterior.

- **Descarga** (`GET /api/database/backup`): se copia el fichero `/db/records.db` con el mutex del servicio tomado, de modo que el contenido corresponde siempre a una base coherente. La respuesta es binaria (`application/octet-stream`) con `Content-Disposition: attachment` y el nombre `records-AAAAMMDD-HHMMSS.db`; si el reloj todavía no está sincronizado por SNTP, el nombre es `records.db`. Se envía por partes (`Transfer-Encoding: chunked`), sin `Content-Length`.
- **Restauración** (`POST /api/database/restore`): el cuerpo es el binario de la copia. La subida se guarda primero en `/db/restore-upload.db` y después se sustituye la base de datos en vivo.

El proceso de restauración, en detalle:

1. Se comprueba la **estructura** del fichero (cabecera `SQLite format 3`, tamaño de página válido y número de páginas coherente con el tamaño). Si no la supera, la base actual se queda intacta y la API responde `400 invalid_backup`.
2. Se cierra la conexión y se borra el diario `records.db-journal`, que pertenece a la base anterior.
3. La base actual se aparta con un **renombrado** a `/db/records.previous` (no ocupa espacio: es el mismo fichero) y la copia subida se renombra a `/db/records.db`.
4. Se abre la base restaurada con la conexión normal del servicio. Si no se puede abrir, se deshace el cambio: se borra la base nueva, se renombra `records.previous` de vuelta y se reabre la anterior.
5. Si todo va bien, se borra `records.previous`.

La copia **no se valida con una segunda conexión SQLite**: la biblioteca está compilada sin soporte de hilos (`SQLITE_THREADSAFE=0`) y el servicio garantiza una sola conexión activa. Abrir la copia en paralelo provocaba un Guru Meditation (`Core 1 LoadProhibited`) dentro de `btreeCursor`. Por eso la validación se hace con la estructura del fichero y, si el contenido está corrupto, se detecta al abrir la base restaurada, que es el momento en que se puede volver atrás sin perder datos.

Si el dispositivo se apaga entre los dos renombrados, al arrancar se recupera: si falta `records.db` pero existe `records.previous`, se renombra de vuelta. La copia temporal `restore-upload.db` se borra al arrancar, porque una subida interrumpida no sirve para nada.

Restaurar necesita espacio libre en la partición: el tamaño de la copia más 16 KiB de reserva. Si no hay sitio, la API responde `507 database_full`.

#### API

| Método | Ruta | Descripción |
|---|---|---|
| `GET` | `/api/records` | Lista los registros de la tabla fija. |
| `POST` | `/api/records` | Crea un registro. |
| `GET/PUT/DELETE` | `/api/records/{id}` | Consulta, actualiza y elimina un registro. |
| `GET` | `/api/record-tables` | Lista las tablas propias. |
| `POST` | `/api/record-tables` | Crea una tabla propia. |
| `GET` | `/api/record-tables/{id}` | Devuelve la definición de una tabla propia. |
| `PUT` | `/api/record-tables/{id}` | Edita la tabla (migración del esquema). |
| `DELETE` | `/api/record-tables/{id}` | Elimina la tabla y sus filas. |
| `GET` | `/api/record-tables/{id}/rows?limit=&offset=` | Lista las filas de una tabla (paginado). |
| `POST` | `/api/record-tables/{id}/rows` | Inserta una fila. |
| `GET` | `/api/record-tables/{id}/rows/{rowId}` | Devuelve una fila concreta. |
| `PUT` | `/api/record-tables/{id}/rows/{rowId}` | Actualiza una fila. |
| `DELETE` | `/api/record-tables/{id}/rows/{rowId}` | Elimina una fila. |
| `GET` | `/api/database` | Estado de la base de datos: tamaño, espacio libre, registros y tablas. |
| `GET` | `/api/database/backup` | Descarga la base de datos como fichero `.db`. |
| `POST` | `/api/database/restore` | Restaura una copia (cuerpo binario). |

Errores: `400 invalid_record` / `400 invalid_table` / `400 invalid_row` / `400 invalid_backup`, `404 not_found`, `409 too_many_records` / `409 too_many_rows` / `409 too_many_tables`, `503 database_unavailable` y `507 database_full` (la partición de 512 KiB está llena).

#### Otros detalles

- Una sola conexión con mutex: el servidor HTTP nunca entra en conflicto con el resto de servicios.
- Tabla `records(id, name, category, quantity, notes, created_at, updated_at)` con `PRAGMA user_version`; si cambia la versión, la tabla se recrea (SQLite se compila sin `ALTER TABLE`).
- Límites de la tabla fija: nombre de 64 caracteres, categoría de 32, notas de 256, cantidad entre 0 y 1.000.000, 500 registros en total y 100 por consulta.
- Las consultas usan una conexión sin hebras (`SQLITE_THREADSAFE=0`) y una pila de 8 KB en la tarea principal: el analizador de SQLite necesita unos 3,5 KB de pila.
- La biblioteca se compila recortada (`SQLITE_OMIT_*`): sin WAL, sin `VACUUM`, sin carga de extensiones, sin funciones de fecha locales y sin UTF-16.
- **Tope de tamaño**: la base no puede pasar de 80 páginas de 4 KiB (320 KiB) gracias a `PRAGMA max_page_count`. Así siempre queda sitio en la partición de 512 KiB para el diario y las copias, y el error es un claro `507 database_full` en lugar de un volumen FAT incoherente.
- **Recuperación**: si la partición se queda incoherente (por ejemplo, tras un apagón mientras SQLite escribía el diario) y la base no se puede abrir, el firmware **formatea la partición y reintenta**: el panel sigue funcionando con una base vacía en lugar de quedarse sin base de datos.
- La partición `db` se formatea sola en el primer arranque (`format_if_mount_failed = true`). Para empezar de cero hay que borrarla antes de flashear:
  ```bash
  esptool.py erase-region 0x210000 0x80000
  ```

### Apariencia y avisos

- **Configuración → Apariencia** permite elegir entre tema claro y tema oscuro y entre cinco colores de acento (azul, verde, violeta, ámbar y rosa). La preferencia se guarda en `localStorage`, junto al tema, y se aplica al cargar la página.
- Los avisos y las confirmaciones (borrar una tarea, un registro o un archivo, crear una carpeta) usan **SweetAlert2**. La biblioteca se sirve desde `/js/sweetalert2.all.min.js`, es decir, desde los propios assets del panel: el dispositivo no necesita acceso a Internet para mostrar los diálogos. Si la biblioteca no está disponible, la interfaz recurre a `window.confirm`, `window.prompt` y al aviso propio del panel.

## Hardware objetivo y validado

- NodeMCU-32S o ESP32 DevKit equivalente.
- ESP32 clásico de dos núcleos.
- 4 MB de flash.
- 320 KB de RAM interna.

La versión actual se validó en una NodeMCU-32S con ESP32-D0WD-V3 revisión 3.1, flash BOYA de 4 MB y adaptador CP2102 en `/dev/ttyUSB0`.

El proyecto no usa PSRAM, pero las métricas lo detectan si se añade en una variante compatible.

## Configuración

Copia la plantilla y edita los valores locales:

```bash
cd esp32-web-admin
cp .env.example .env
```

Variables disponibles:

```dotenv
WIFI_SSID=mi-red
WIFI_PASSWORD=mi-contrasena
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

- `WIFI_SSID`: nombre de la red; hasta 32 bytes UTF-8.
- `WIFI_PASSWORD`: contraseña; hasta 64 bytes UTF-8. Puede estar vacía para redes abiertas.
- `HTTP_PORT`: puerto del servidor, entre 1 y 65535.
- `MAX_UPLOAD_BYTES`: límite por archivo, hasta 2 MiB.
- `ADMIN_TOKEN`: si está vacío, la API no exige autenticación.
- `SITE_NAME`: nombre del sitio; hasta 48 bytes UTF-8. Aparece en el título de la pestaña, en la marca de la barra lateral y en la cabecera del terminal.
- `BLUETOOTH_ENABLED`: activa el periférico BLE. Con `false` el compilador elimina la ruta BLE del binario.
- `BLUETOOTH_DEVICE_NAME`: nombre con el que se anuncia el ESP32 por BLE; hasta 29 bytes (el límite del campo deAdvertising).
- `PINGGY_*`: configuración del [túnel remoto](#túnel-remoto-pinggy). Se compilan en el firmware y no se pueden cambiar en caliente.

Los límites de SSID y contraseña se validan al compilar. Un valor inválido detiene el build sin imprimir el contenido de `.env`.

Las variables de entorno del proceso tienen prioridad sobre los valores de `.env`. El script `scripts/load_env.py` genera una cabecera privada en `.pio/build/`; no imprime los valores.

> `.env` evita guardar secretos en el repositorio, pero los valores terminan compilados dentro del firmware y podrían extraerse del binario. Para producción conviene mover la configuración a NVS cifrado o a un mecanismo de aprovisionamiento seguro.

## Acceso desde fuera de la red local

El ESP32 no abre puertos: publica el panel en la LAN y el acceso desde
Internet se resuelve con un túnel saliente. La opción recomendada es ejecutar
`cloudflared` en cualquier equipo de la red local (Raspberry Pi, PC, NAS o
contenedor):

```bash
cloudflared tunnel --url http://ESP32_IP
```

- No hay que abrir ningún puerto en el router: es quien sale a Internet.
- El ESP32 no necesita cambios de firmware.
- Antes de exponerlo hay que configurar `ADMIN_TOKEN` en `.env`, recompilar y
  flashear: un Quick Tunnel es público y el token es lo único que protege el
  panel.

Cloudflare Quick Tunnels son una herramienta de pruebas (URL aleatoria que
cambia al reiniciar, sin SLA). Para producción conviene un Cloudflare Tunnel
con cuenta y dominio, o alternativas como Tailscale Funnel, ngrok o WireGuard
en un VPS. El análisis completo, la viabilidad de implementar el cliente del
edge dentro del ESP32 y las referencias están en
[`docs/MODULE_SYSTEM.md`](docs/MODULE_SYSTEM.md).

## Túnel remoto (Pinggy)

Si no hay ningún equipo disponible en la red local, el propio ESP32 puede
publicar el panel en Internet. El firmware incluye un cliente SSH de uso
acotado (`components/esp32_ssh/`) que mantiene una **sesión SSH inversa** con
`pinggy.io`: el dispositivo sale a Internet, el servidor remoto abre un
canal por cada conexión entrante y el ESP32 reenvía ese tráfico a su propio
servidor HTTP.

La URL pública se anuncia en la sesión SSH y se muestra en **Configuración →
Túnel remoto**, junto con un botón para copiarla y otro para abrirla.

### Puesta en marcha

Todo se configura en `.env` y se compila en el firmware. No hay ningún control
en la interfaz que parezca cambiarlo en caliente: si no se habilitó al
compilar, el túnel no se abre nunca.

```dotenv
ADMIN_TOKEN=un-token-largo-y-aleatorio
PINGGY_ENABLED=true
PINGGY_HOST=free.pinggy.io
PINGGY_PORT=443
PINGGY_SSH_USER=http
PINGGY_SSH_PASSWORD=
PINGGY_BASIC_USER=usuario
PINGGY_BASIC_PASSWORD=una-clave-larga
PINGGY_HOST_KEY_FINGERPRINT=SHA256:nFd5rfJMGuZXvfeRzJ/BtT3TfksAxTWMajcrHRcI7AM
```

Después, compilar y flashear como de costumbre.

Reglas que aplica el build (`scripts/load_env.py`):

- `PINGGY_ENABLED=true` **exige** `PINGGY_BASIC_USER` y
  `PINGGY_BASIC_PASSWORD`: la URL pública se protege con autenticación básica
  de HTTP.
- `PINGGY_ENABLED=true` **exige** `PINGGY_HOST_KEY_FINGERPRINT`: el cliente
  comprueba la clave del servidor y aborta la conexión si no coincide. Sin
  huella, un intermediario podría suplantar el servidor.
- `PINGGY_SSH_USER` no puede contener `:` y `PINGGY_BASIC_USER` /
  `PINGGY_BASIC_PASSWORD` tampoco: esos caracteres son separadores del
  protocolo.
- `ADMIN_TOKEN` es **opcional**: si está vacío, el panel no pide token y la
  URL pública queda protegida solo por la autenticación básica del túnel. El
  build lo avisa por pantalla y el firmware lo avisa en el log serie.

La huella de `free.pinggy.io` verificada el 27 de octubre de 2026 es
`SHA256:nFd5rfJMGuZXvfeRzJ/BtT3TfksAxTWMajcrHRcI7AM`. Si cambia, el túnel
dejará de conectar y el log série explicará el motivo; hay que actualizar la
variable y volver a compilar.

### Seguridad

Sobre la URL pública hay autenticación básica del túnel y, si se configura
`ADMIN_TOKEN`, el token del panel:

1. La autenticación básica que impone el túnel (`PINGGY_BASIC_USER` /
   `PINGGY_BASIC_PASSWORD`): sin ellas, el servidor remoto responde `401`.
2. El token de administración del panel (`ADMIN_TOKEN`): protege la API, que es
   lo que contiene la información sensible. Si `ADMIN_TOKEN` está vacío, esta
   segunda capa no existe y el panel queda además abierto en la red local.

El token del panel viaja en su propia cabecera, `X-Admin-Token`, no en
`Authorization`: el proxy de Pinggy usa `Authorization` para su autenticación
básica y reenvía las cabeceras del visitante, así que el navegador no puede
mandar las dos a la vez. El firmware acepta ambas (`X-Admin-Token` tiene
prioridad) para que `Authorization: Bearer` siga siendo cómodo en la LAN.

El puerto reenviado se enlaza **solo en `localhost` del servidor de Pinggy**,
igual que hace el cliente OpenSSH oficial con `-R0:localhost:8080`: el
`tcpip-forward` pide la dirección `localhost` y no la cadena vacía (que el
servidor interpretaría como `0.0.0.0`). Así el puerto asignado no es
alcanzable desde Internet y solo se accede a él a través de la URL pública,
con sus dos capas de autenticación.

Además, el túnel solo reenvía al servidor HTTP local; no da acceso a la
consola serie, a la partición de la base de datos ni a NVS.

### Cabeceras de seguridad

Todas las respuestas del servidor llevan `X-Content-Type-Options: nosniff`,
`Cache-Control: no-store` y un conjunto de cabeceras de seguridad:

| Cabecera | Valor |
|---|---|
| `Content-Security-Policy` | `default-src 'self'` con `script-src 'self'`, `frame-ancestors 'self'` y sin `object-src` ni `base-uri`. Los paquetes instalados por el usuario pueden llevar scripts en línea, así que su política es la misma pero con `'unsafe-inline'` en `script-src`. |
| `X-Frame-Options` | `SAMEORIGIN` en los recursos del panel. No se envía en los paquetes instalados: se montan en un marco con sandbox (origen opaco) y la cabecera heredada puede impedir que se carguen; la protección la da `frame-ancestors` de la CSP. |
| `Referrer-Policy` | `no-referrer` |
| `Permissions-Policy` | `bluetooth=(self), geolocation=(), microphone=()` |

Limitaciones:

- El túnel gratuito de Pinggy caduca a los **60 minutos**. Al caer, el
  firmware reconecta solo, pero la **URL cambia**: hay que volver a leerla
  en la interfaz.
- El tráfico va cifrado por SSH, pero termina en el servidor de Pinggy: es un
  servicio de terceros, no un sustituto de una VPN propia.
- Si se pierde la conexión Wi-Fi, el túnel se cierra y se reintenta al
  recuperar la red.

### Estado y diagnóstico

`GET /api/tunnel` informa del estado del túnel (ver [API](#api)). La
interfaz lo muestra en Configuración y el log serie detalla cada fase:
conexión TCP, intercambio de claves, autenticación, apertura del canal y
reenvío.

El cliente usa PSA Crypto de mbedtls con el perfil SSH
`ecdh-sha2-nistp256` + `rsa-sha2-256` + `aes128-ctr` + `hmac-sha2-256` y
compresión `none`. El coste en flash es de unos **20 KB** (la pila criptográfica
ya estaba en el firmware por el TLS del programador de tareas).

El túnel se verificó **en hardware** el 27 de octubre de 2026: intercambio de
claves con `free.pinggy.io` (huella verificada), autenticación por contraseña,
apertura del reenvío (`Pinggy assigned remote TCP port N`) y acceso a la URL
pública con `401` sin credenciales, `200` con la autenticación básica del túnel
y `401` de la API sin el token del panel.

> `psa_verify_hash` está roto en este ESP32 con ESP-IDF 6.1 (mbedtls 4.1.0):
> devuelve `-149` (`PSA_ERROR_INVALID_SIGNATURE`) incluso con vectores
> válidos. La verificación de la firma RSA del servidor se hace en
> `components/esp32_ssh/ssh_rsa.cpp`, con aritmética propia sobre limbs de
> 32 bits, y se validó contra 24 vectores generados con Python.

## Compilar

PlatformIO Core 6.2 y la plataforma `platformio/espressif32 @ 8.0.0` son las versiones fijadas por este proyecto:

```bash
/home/ramiro/.platformio/penv/bin/pio run
```

El build utiliza ESP-IDF 6.1.0 y genera:

- `firmware.bin` dentro de `.pio/build/nodemcu-32s/`.
- El mapa de particiones indicado en `partitions.csv`.

La última build validada en hardware usa **56.976 bytes de RAM estática (17,4 %)** y **2.125.063 bytes de flash (81,1 % de la partición de 2,5 MiB)** para la aplicación con Bluetooth habilitado; sin BLE son **52.680 B de RAM (16,1 %)** y **1.966.687 B de flash (75,0 %)**. El detalle de las optimizaciones está en [Consumo de recursos](#consumo-de-recursos).

El paquete de certificados TLS usa el conjunto completo de autoridades (`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_FULL=y`, 145 raíces) porque la cadena de `api.trycloudflare.com` no valida con el conjunto reducido de 40 autoridades. El bundle del IDF tampoco incluye el ancla *GlobalSign Root CA* que cierra esa cadena, así que se añade con `CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE=y` y `CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE_PATH="certs/globalsign_root_ca.pem"` (copia oficial de `secure.globalsign.com`, SHA-256 `EB:D4:10:40:E4:BB:3E:C7:42:C9:E3:81:D3:1E:F2:A4:1A:48:B6:68:5C:96:E7:CE:F3:C1:DF:6C:D4:33:1C:99`). El bundle resultante tiene 148 anclas; el coste en flash es de 384 bytes y el anclaje se hace por nombre de emisor, así que **no** ocupa RAM adicional.

Hay que regenerar el bundle tras tocar el PEM (`rm -rf .pio/build/nodemcu-32s`) porque se compila dentro de la aplicación.

## Diagnóstico: `ESP_ERR_HTTP_CONNECT`

Síntoma: toda petición HTTPS del programador termina con `ESP_ERR_HTTP_CONNECT` y `last_status_code: 0`. En el monitor serie aparece:

```text
esp-x509-crt-bundle: No matching trusted root certificate found
mbedtls_ssl_handshake returned -0x3000
HTTP_CLIENT: Connection failed, sock < 0
```

Causa: `esp_crt_bundle_attach` busca en el bundle la autoridad cuyo **subject** coincide con el *issuer* del certificado recibido. La cadena de `api.trycloudflare.com` es:

```text
CN=trycloudflare.com
  └─ C=US, O=Google Trust Services, CN=WE1
       └─ C=US, O=Google Trust Services LLC, CN=GTS Root R4
            └─ C=BE, O=GlobalSign nv-sa, OU=Root CA, CN=GlobalSign Root CA   ← ancla que faltaba
```

`GTS Root R4` llega *cruzado* por GlobalSign, y la raíz clásica `GlobalSign Root CA` se retiró del almacén NSS: no está en `cacrt_all.pem` (145 raíces), ni en el conjunto reducido de 40, ni en los bundles actuales de curl o certifi. Sin ella, el handshake se corta con `-0x3000` (`MBEDTLS_ERR_X509_CERT_VERIFY_FAILED`).

Solución aplicada: añadir esa raíz al bundle (`certs/globalsign_root_ca.pem`, ver arriba). Tras el cambio, el monitor serie muestra `esp-x509-crt-bundle: Certificate validated` y la petición responde el código HTTP real (405 en `POST`-only, 200 en `www.cloudflare.com`).

Otros casos que producen el mismo error y **no** son de certificados:

- `getaddrinfo()` con `EAI_FAIL` (202): el nombre no existe en DNS. Es el caso de `h2.cftunnel.com` y `quic.cftunnel.com`, que son nombres de *SNI/ALPN* y no se resuelven; las direcciones reales del edge son `region1.v2.argotunnel.com` y `region2.v2.argotunnel.com` (puerto 7844).
- `select() timeout` en `esp-tls` (issue espressif/esp-idf#12328): ocurre si se reducen los buffers de lwIP o de Wi-Fi, porque la cadena de Cloudflare (~3,5 KB) llega en una sola ráfaga.

### Validación estática de los recursos web

```bash
python3 scripts/check_assets.py
```

El script valida el HTML, las referencias de identificadores entre el HTML y el JavaScript, los anclajes internos, el balance de la sintaxis CSS y las clases usadas por el script. No necesita navegador. Para comprobar la sintaxis del JavaScript se puede usar Bun:

```bash
bun build src/assets/js/app.js --target browser --outdir /tmp/opencode/js-check
```

### Minificación y publicación de los recursos

Los recursos que se publican en LittleFS (y los que se incrustan en el firmware) se **minifican** para ocupar menos espacio: el HTML y el CSS con `scripts/minify_assets.py` y el JavaScript con `bun build --minify`.

```bash
# Minifica los recursos y muestra el tamaño de cada uno
python3 scripts/minify_assets.py --out /tmp/opencode/minified

# Publica los recursos minificados en el dispositivo
python3 scripts/publish_assets.py --host 192.168.0.189
```

`publish_assets.py` lee `ADMIN_TOKEN` del archivo `.env` (sin mostrarlo) y sube `index.html`, `css/app.css`, `js/app.js` y `js/sweetalert2.all.min.js` con `PUT /api/files/...`. Con los recursos actuales el ahorro es de cerca del 22 % del total (316 KB → 247 KB).

El mismo minificador se usa en `scripts/load_env.py`, de modo que la copia incrustada en la imagen de fábrica también va minificada.

### Pruebas funcionales del panel (sin navegador)

El panel se puede ejercitar de forma automática contra un DOM simulado y una API falsa. La prueba comprueba el listado de carpetas, la navegación por la fila completa, las migas de pan, la subida dentro de la carpeta actual, el borrado y la creación de carpetas, el módulo de Terminal, el de Registros (incluidas las tablas propias y su paginación), los avisos de SweetAlert2, el color de acento y los tres idiomas:

```bash
bun install
bun run check
```

`bun run check` encadena la validación estática, la comprobación de sintaxis, las pruebas funcionales sobre los recursos originales y las mismas pruebas sobre los recursos **minificados**, para que una minificación que rompa el panel se detecte antes de publicar.

La dependencia `happy-dom` es solo de desarrollo y no forma parte del firmware.

## Subir y monitorizar

Con el ESP32 conectado por USB, indica el puerto serie si PlatformIO no lo detecta:

```bash
/home/ramiro/.platformio/penv/bin/pio run --target upload --upload-port /dev/ttyUSB0
/home/ramiro/.platformio/penv/bin/pio device monitor --port /dev/ttyUSB0 --baud 115200
```

En la placa validada el puerto es `/dev/ttyUSB0` y el monitor usa 115200 baudios, 8-N-1.

El objetivo `upload` de PlatformIO no incluye `phy_init_data.bin` por defecto. `sdkconfig.defaults` conserva la partición `phy_init` y activa `CONFIG_ESP_PHY_DEFAULT_INIT_IF_INVALID`, de modo que ESP-IDF regenera los datos PHY iniciales si la partición está vacía o dañada. No se debe eliminar esa partición del mapa de flash.

## Diagnóstico de Wi-Fi

Al iniciar, el servicio realiza un escaneo general que incluye redes ocultas. Si no encuentra el SSID configurado, ejecuta además un escaneo dirigido. El monitor informa la cantidad de AP detectados, si el SSID configurado está visible, canal, autenticación y RSSI, sin publicar el nombre de las redes vecinas.

En la placa validada se confirmó la política `AR` con canales 1–13, la visibilidad del SSID, la conexión WPA2 y la obtención de una dirección DHCP.

Para una investigación local temporal puede compilarse con `PLATFORMIO_BUILD_FLAGS='-D WIFI_DEBUG_LOG_SCAN_SSIDS'`. Esta opción imprime también los nombres de todas las redes detectadas y no forma parte de la build normal.

## Validación funcional en hardware

Se comprobó en la placa real:

- Arranque estable sin panic ni bootloop, con flash BOYA y recuperación PHY automática.
- Conexión Wi-Fi y acceso al servidor HTTP.
- Respuestas correctas de `/api/health`, `/api/system`, `/api/files`, `/api/modules`, `/api/schedules`, `/` y los recursos estáticos.
- Subida, reemplazo, descarga y borrado de archivos mediante la API.
- Descarga de un archivo del gestor (`GET /api/files/download`): adjunto con el nombre correcto, `404` si no existe, `400 not_a_file` si es una carpeta y `400 invalid_path` con rutas inválidas.
- Creación de carpetas anidadas, listado de su contenido y borrado recursivo.
- Publicación de archivos dentro de una carpeta y served de la ruta equivalente (`/carpeta/archivo.txt`).
- `409 protected_file` al intentar borrar `index.html`, `css/app.css`, `js/app.js` o las carpetas `css` y `js`.
- `409 protected_file` al listar, subir o crear dentro de `private/` (los datos privados de las secciones del panel).
- `400 invalid_path` al rechazar rutas con `..` o segments inválidos.
- Persistencia del contenido y del listado en LittleFS después de reiniciar el ESP32.
- Persistencia en NVS del estado de los módulos y de las tareas programadas después de reiniciar.
- Sincronización SNTP con `pool.ntp.org` y cálculo de la próxima ejecución de una tarea cron.
- Ejecución manual encolada (`202 Accepted`) y posterior registro del código de respuesta.
- Activación y desactivación de módulos desde la API, con `403 module_disabled` en las APIs del módulo desactivado.
- Módulo Registros: alta, listado, edición, borrado y persistencia de los registros en SQLite tras reiniciar.
- Tablas propias: creación, edición (migración del esquema conservando las filas), borrado y listado paginado de filas.
- Validaciones del CRUD de tablas propias: tipo de campo inválido, tabla sin campos, nombre duplicado, más de 8 campos, campo obligatorio vacío, tipo numérico o fecha inválidos y límite de 500 filas por tabla (`409 too_many_rows`).
- Persistencia de las tablas propias tras reiniciar (definición, versión y filas).
- Copias de seguridad: descarga de la base de datos (cabecera SQLite y esquema correctos), restauración de una copia (vuelven el registro borrado, la tabla propia y su fila, y desaparecen los cambios posteriores), escritura posterior sobre la base restaurada, rechazo de una copia inválida con `400 invalid_backup` sin tocar la base y estado (`GET /api/database`) con tamaño y espacio libre.
- Estabilidad del sistema de archivos: 50 ciclos completos de crear tabla, insertar, actualizar, leer y borrar filas (unas 300 escrituras) sin errores ni corrupción.
- Publicación de los recursos minificados y comprobación de que el panel los sirve desde LittleFS.

> El [túnel remoto](#túnel-remoto-pinggy) **todavía no se ha validado en el
> ESP32**: el cliente SSH se comprobó contra `pinggy.io` desde un equipo con
> Python, pero el intercambio de claves, la verificación de la huella y el
> cambio de claves dentro del ESP32 aún no se han ejecutado en la placa. Es
> el punto pendiente más importante del proyecto.

## Programador de tareas

- Expresiones cron de cinco campos: `minuto hora día-del-mes mes día-de-la-semana`.
- Valores admitidos: listas (`1,15`), rangos (`8-18`), pasos (`*/15`), alias de mes (`JAN`…`DEC`) y de día (`SUN`…`SAT`). El domingo también se acepta como `7`.
- Hasta 8 tareas; el límite se informa con `409 too_many_tasks`.
- Métodos `GET`, `POST`, `PUT`, `PATCH` y `DELETE`; cuerpo de hasta 512 bytes y hasta 4 cabeceras HTTP.
- La hora base se sincroniza por SNTP; el desfase respecto de UTC se configura en Configuración y se guarda en NVS. El panel lo muestra **en horas** (entre -12 y 14, con fracciones de 0,25 h) y el firmware lo guarda en minutos (`-3` → `-180`).
- Las tareas y sus resultados se guardan en NVS, en el espacio de nombres `scheduler`.
- Si el módulo «Tareas programadas» está desactivado, el programador no ejecuta las tareas automáticas y la API responde `403`.

## Módulos activables y desactivables

Configuración incluye un panel **Módulos** con un interruptor por módulo:

- `metrics` (Resumen), `files` (Archivos), `cron` (Tareas programadas), `terminal` (Terminal) y `records` (Registros) se pueden activar o desactivar.
- `settings` (Configuración) es obligatorio y no se puede desactivar.
- El estado se guarda en NVS, en el espacio de nombres `modules`, y sobrevive a los reinicios.
- Un módulo desactivado se oculta del menú lateral y su API responde `403 module_disabled`.

El mismo panel permite **instalar, actualizar y quitar paquetes frontend** en caliente (ver [Módulos instalables](#módulos-instalables)). Los paquetes instalados se gestionan desde el catálogo; las secciones del firmware (`cameras`, `bluetooth`) no se pueden desinstalar.

La hoja de ruta para extender el sistema (runtimes de JavaScript o WASM, seguridad y fases) está en [`docs/MODULE_SYSTEM.md`](docs/MODULE_SYSTEM.md).

## Particiones

| Partición | Offset | Tamaño | Uso |
|---|---:|---:|---|
| `nvs` | `0x9000` | 20 KiB | NVS |
| `phy_init` | `0xE000` | 4 KiB | calibración RF |
| `factory` | `0x10000` | 2,5 MiB | aplicación |
| `db` | `0x290000` | 512 KiB | base de datos SQLite (FAT con wear-levelling) |
| `littlefs` | `0x310000` | 896 KiB | archivos web |
| `coredump` | `0x3F0000` | 64 KiB | volcado de núcleo |

El mapa está reequilibrado dos veces: la aplicación pasó de 1,5 MiB a 2 MiB y luego a **2,5 MiB** (para dejar margen al servicio de cámaras y a los próximos módulos), se reservaron 512 KiB para la base de datos y LittleFS bajó de 2,375 MiB a 1,375 MiB y después a **896 KiB**, que sigue siendo suficiente para los archivos del panel (unos 343 KiB publicados).

**El mapa actual cambia la posición de `db` y de `littlefs`**: la base de datos pasa de `0x210000` a `0x290000` y LittleFS de `0x290000` a `0x310000`. Al migrar hay que flashear la tabla de particiones y borrar las dos regiones afectadas: la base de datos antigua (los registros se pierden, así que conviene bajar una copia antes) y el contenido viejo de LittleFS, que ahora ocupa la partición `db`:

```bash
# La base de datos antigua (0x210000/0x80000) queda dentro de "factory".
esptool.py erase-region 0x210000 0x80000
# LittleFS en su nueva posición: se borra y se vuelve a publicar.
esptool.py erase-region 0x310000 0xE0000
```

La partición `db` se formatea sola en el primer arranque si encuentra datos que no son un volumen FAT válido (los restos de LittleFS que quedan en `0x290000`). Para empezar de cero también se puede borrar a mano:

```bash
esptool.py erase-region 0x290000 0x80000
```

No se reservan particiones OTA. Incorporarlas más adelante requiere modificar el mapa y volver a flashear la partición de tabla.

## Consumo de recursos

Cifras medidas en la NodeMCU-32S validada (ESP32-D0WD-V3 rev 3.1, 4 MB de flash) con la versión actual:

| Recurso | Valor | Margen |
|---|---:|---:|
| Flash de la aplicación (sin BLE ni túnel) | 1.968.835 B (75,1 % de 2,5 MiB) | 652.605 B |
| Flash con el túnel y Bluetooth activados | 2.146.447 B (81,9 %) | 474.993 B |
| Flash con Bluetooth (BLE) habilitado | 2.127.247 B (81,1 %) | 494.193 B |
| RAM estática (sin BLE ni túnel) | 52.688 B (16,1 % de 320 KB) | 274.992 B |
| RAM estática (con BLE) | 56.984 B (17,4 %) | 270.696 B |
| Heap libre en ejecución | ~211.000 B | — |
| Heap mínimo histórico | ~104.000 B | — |
| Partición `db` | 512 KiB | formato FAT de 124 sectores de 4 KiB |
| LittleFS | 896 KiB; ~440 KiB usados (351 KiB de recursos publicados) | ~456 KiB libres |

El túnel remoto no se enlaza si `PINGGY_ENABLED` está desactivado: el
compilador elimina la ruta muerta y el coste es de **0 B**. Con el túnel
habilitado, la aplicación crece **19.200 B** (el cliente SSH y el servicio que
lo envuelve), sin aumento de RAM estática. La pila criptográfica de PSA
Crypto ya estaba en el firmware por el TLS del programador de tareas, así que
el coste real del SSH es bajo.

Bluetooth es la partida más grande: la diferencia entre la build con BLE y la
build sin él es de **158.412 B de flash** (2.127.247 − 1.968.835) y **4.296 B
de RAM estática**. Incluye el periférico NimBLE con su pila y el servicio GATT
en C++ (la interfaz del panel va embebida en las dos builds). Con
`BLUETOOTH_ENABLED=false` el compilador elimina toda la ruta y el coste es de
**0 B**.

Integrar las secciones de Cámaras IP y Bluetooth en el panel (antes eran
paquetes sembrados en LittleFS) no cambia el presupuesto: la interfaz sigue
embebida en la aplicación, pero ahora forma parte de `app.js` y `app.css`.

El servicio de cámaras (descubrimiento WS-Discovery y sonda RTSP) con su MD5
propio y el módulo ONVIF reescrito suman unos **34,5 KB de flash** frente a la
build anterior. Por eso la partición de la aplicación pasó de 2 MiB a **2,5 MiB**:
con BLE activo quedan unos **494 KB** de margen, suficiente para añadir otro
servicio sin volver a tocar el mapa de particiones.

El uso que informa LittleFS (`esp_littlefs_info`) incluye sus propios bloques de metadatos y el *copy-on-write*: los recursos publicados ocupan realmente unos **343 KiB** (`js/app.js` 178 KB, `js/sweetalert2.all.min.js` 77 KB, `css/app.css` 44 KB e `index.html` 43 KB) y el volumen usado en la placa ronda los **440 KiB**.

Qué se hizo:

- **Particiones reequilibradas**: la aplicación pasó de 1,5 MiB a 2 MiB y después a 2,5 MiB, se reservaron 512 KiB para la base de datos y LittleFS bajó de 2,375 MiB a 896 KiB.
- **Base de datos fuera de LittleFS**: la partición `db` con FAT y wear-levelling elimina el cuello de botella del *copy-on-write* de LittleFS (ver [Registros](#registros-sqlite)).
- **Transacciones explícitas** en el CRUD de SQLite: reduces a la mitad el tiempo de las operaciones de escritura.
- **Eliminados los `std::ostringstream`** de `cron_expression.cpp` y `scheduler_service.cpp`: arrastraban `std::locale` completo. −158 KB de flash y −4,5 KB de RAM estática.
- **Pilas ajustadas**: `main_task` 4096 → 8192 (el analizador de SQLite necesita ~3,5 KB de pila), `tcpip_task` 3072 → 2560, servidor HTTP 6144 → 10240 (sirve SQLite y las consultas de la base de datos), tarea de reconexión Wi-Fi 4096 → 3072.
- **Desactivados** SoftAP (`CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n`), IPv6 en lwIP (`CONFIG_LWIP_IPV6=n`) y el log del bootloader en modo `WARN`.
- `CONFIG_LIBC_NEWLIB` se descartó: ocupaba 38 KB más que picolibc.
- **Recursos minificados** antes de incrustarlos y de publicarlos: el panel ocupa 246.977 B en lugar de 315.650 B (−21,7 %).

El multiidioma añade unos 38 KB de flash y el terminal web unos 30 KB (servicio en C++ + panel y listas en el frontend): el diccionario y el runtime viajan dentro de `src/assets/js/app.js`, que se embebe en la imagen de fábrica. El consumo de RAM es irrelevante (todo es cadena constante en flash) y el margen sigue siendo amplio.

El módulo de Registros es el que más flash consume: la amalgama oficial de SQLite 3.54.1 recortada (`SQLITE_OMIT_*`) ocupa unos 290 KB de flash y no usa RAM estática apreciable. El presupuesto de heap sigue siendo el recurso escaso: ~211 KB libres, con un mínimo histórico de ~104 KB durante las operaciones de base de datos.

Límites que **no** conviene tocar:

- **Buffers TCP de lwIP** (`CONFIG_LWIP_TCP_WND_DEFAULT`, `CONFIG_LWIP_TCP_SND_BUF_DEFAULT`): bajarlos a 2920 rompe la cadena de certificados de Cloudflare, que llega en una ráfaga de ~3,5 KB.
- **Buffers de Wi-Fi** (`CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM`, `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM`, `CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM`): reducir el pool provoca la misma falla de handshake TLS. Se mantienen los valores por defecto del IDF.

Sobre las specifications del vendedor (448 KB de ROM, 520 KB de SRAM, 16 KB de SRAM RTC): en el ESP32 original la ROM es *mask ROM* del fabricante y no la usa la aplicación, y los 520 KB de SRAM se reparten entre 320 KB de DRAM, 64 KB de IRAM, 128 KB de IRAM/DRAM de instruction fetch y 16 KB de RTC. El presupuesto realmente disponible para el firmware es, por tanto, **~250 KB de heap** en ejecución, que es el número que condiciona cualquier runtime adicional.


## API

### `GET /api/health`

Público. Devuelve estado, uptime y datos básicos de Wi-Fi.

```bash
curl http://ESP32_IP/api/health
```

### `GET /api/system`

Devuelve CPU, RAM, PSRAM, flash, LittleFS, tareas y particiones.

```bash
curl http://ESP32_IP/api/system
```

### `GET /api/files`

Lista el contenido de un directorio de LittleFS. Sin parámetros devuelve la raíz.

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

- `type` es `file` o `directory`; las carpetas se devuelven antes que los archivos.
- `protected` marca los recursos del sistema (`index.html`, `css/app.css`, `js/app.js`) y sus carpetas (`css`, `js`).
- `404 not_found` si el directorio no existe y `400 not_a_directory` si la ruta es un archivo.
- El parámetro `path` es una ruta relativa con `/`; se rechazan `..` y los nombres con caracteres no permitidos.

### `GET /api/files/download?path={ruta}`

Protegido. Descarga un archivo de LittleFS como adjunto. La interfaz lo usa desde el botón de descarga de cada fila del gestor de archivos.

```bash
curl -H 'Authorization: Bearer TU_TOKEN' \
  -OJ "http://ESP32_IP/api/files/download?path=css/app.css"
```

- `Content-Disposition: attachment; filename="app.css"` y el `Content-Type` deducido de la extensión.
- `404 not_found` si el archivo no existe, `400 not_a_file` si la ruta es una carpeta y `400 invalid_path` si la ruta no es válida.
- La descarga **no** puede ser un enlace directo en el navegador: la API exige el token Bearer, así que el frontend la pide con `fetch` y entrega el contenido como un blob.

### `POST /api/directories`

Crea una carpeta, incluidas las carpetas padre que falten.

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{"path":"proyecto/sub"}' \
  http://ESP32_IP/api/directories
```

También se puede enviar el nombre y la carpeta padre por separado:

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{"name":"sub","parent":"proyecto"}' \
  http://ESP32_IP/api/directories
```

- `201 Created` con la ruta creada.
- `409 already_exists` si ya hay una entrada con ese nombre.
- `400 invalid_path` si la ruta no es válida.

### `PUT /api/files/{ruta}`

Sube o reemplaza un archivo. La ruta es relativa a la raíz de LittleFS y puede incluir carpetas; las carpetas padre se crean si no existen. El cuerpo es el contenido binario del archivo.

```bash
curl --upload-file ./app.css \
  -X PUT http://ESP32_IP/api/files/css/app.css
```

**Se admite cualquier tipo de archivo**: no hay lista blanca de extensiones. El nombre puede incluir o no extensión (`LICENSE`, `Makefile` o `datos.bin` son válidos). Las únicas restricciones son:

- `400 invalid_name` si el nombre tiene caracteres no permitidos, está vacío, es oculto (empieza por `.`) o termina en `.`.
- `400 invalid_path` si la ruta contiene `..` o caracteres no permitidos.
- `413 file_too_large` si el archivo supera `MAX_UPLOAD_BYTES` (512 KB por defecto, configurable en `.env`).

La escritura se realiza primero en un temporal y se publica mediante `rename`, por lo que una subida interrumpida no deja un recurso final parcial.

Al servir los archivos, el servidor deduce el `Content-Type` de la extensión. Los tipos conocidos (HTML, CSS, JS, JSON, SVG, PNG, JPEG, GIF, WebP, ICO, TXT y WOFF2) reciben su tipo real; el resto se sirve como `application/octet-stream`, de modo que el navegador los descarga en lugar de interpretarlos.

### `DELETE /api/files/{ruta}`

Elimina un archivo o una carpeta. Si es una carpeta, el borrado es recursivo.

```bash
curl -X DELETE http://ESP32_IP/api/files/css/app.css
curl -X DELETE http://ESP32_IP/api/files/proyecto
```

Los recursos del sistema están protegidos: el borrado de `index.html`, `css/app.css`, `js/app.js`, `js/sweetalert2.all.min.js`, `css` o `js` responde `409 protected_file`. También se rechaza el borrado de una carpeta que contenga un recurso protegido. Las carpetas `modules/` (paquetes del usuario) y `private/` (datos de las secciones del panel, que viven fuera de la raíz web) también están protegidas: no se listan, no se suben y no se borran desde el gestor de archivos.

### Recursos estáticos

Las rutas del servidor web se corresponden 1:1 con el sistema de archivos:

```text
/                       -> index.html
/css/app.css            -> css/app.css
/js/app.js              -> js/app.js
/js/sweetalert2.all.min.js -> js/sweetalert2.all.min.js
/mi_carpeta/archivo.txt -> mi_carpeta/archivo.txt
```

Si falta un recurso del sistema en LittleFS, el servidor responde con la copia embebida equivalente.

### `GET /api/modules`

Devuelve el catálogo de módulos con su estado actual: los módulos fijos del
panel (`origin: "builtin"`, sin `required`) y los paquetes instalados
(`origin: "installed"`), con sus permisos, sus límites y su campo
`same_origin` (siempre `false`: el marco de un módulo nunca comparte el
origen del panel).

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

Lista los **paquetes instalados** (los que se pueden actualizar o quitar). Las
secciones integradas del firmware no aparecen aquí: no se pueden desinstalar.

```bash
curl http://ESP32_IP/api/modules/catalog
```

### `POST /api/modules/install`

Registra un paquete ya subido en el dispositivo. El flujo completo es:

1. El navegador abre el ZIP, lo normaliza y sube cada fichero con
   `PUT /api/files/modules/{id}/{ruta}` (cuerpo binario). El firmware no
   necesita descomprimir ZIP: no hay ninguna biblioteca de ese tipo en la flash.
2. `POST /api/modules/install` con `{"id": "mi-modulo"}` valida el manifiesto
   `module.json`, comprueba que los ficheros declarados existen y da de alta el
   módulo. Responde `201 Created` con su descriptor.

```bash
# 1. Subir los ficheros del paquete
curl -X PUT --data-binary @module.json \
  -H 'Content-Type: application/octet-stream' \
  http://ESP32_IP/api/files/modules/mi-modulo/module.json

# 2. Registrar el modulo
curl -X POST -H 'Content-Type: application/json' \
  -d '{"id":"mi-modulo"}' \
  http://ESP32_IP/api/modules/install
```

Errores: `400 invalid_module` (identificador no válido), `409 already_installed`
(ya hay un paquete con ese `id`), `400 invalid_manifest` (manifiesto
incorrecto o ficheros declarados que no existen) y `404 package_not_found` (no
se han subido los archivos del paquete).

### `GET/PUT/DELETE /api/modules/{id}`

Consulta el descriptor de un módulo, vuelve a validar su manifiesto tras
actualizar sus archivos o lo desinstala (borrando también sus datos privados).
Las secciones integradas del firmware responden `403 builtin_module` al desinstalarlos.

### `GET /api/modules/{id}/asset?path={ruta}`

Sirve un fichero del **directorio privado** de un módulo. La ruta es relativa a
ese directorio (`modules/{id}/data/` para los paquetes y `private/{id}/data/`
para las secciones del panel) y el firmware la resuelve: no puede salir de él
(`..`, rutas absolutas o componentes ocultos se rechazan con
`400 invalid_path`). Un módulo sin permiso `storage` recibe
`403 module_permission_denied`, y uno desactivado `403 module_disabled`.

Es la vía que usa la acción `asset` del puente: el navegador pide el recurso
al firmware y lo convierte en una URL de datos, sin que el ESP32 tenga que
guardar el fichero en memoria.

```bash
curl 'http://ESP32_IP/api/modules/termostato/asset?path=capturas%2Ffoto.jpg'
```

### `POST /api/modules/{id}/enable`, `/disable` y `/invoke`

Activa, desactiva o ejecuta una acción de un módulo. Las acciones disponibles
son `storage.list`, `storage.read`, `storage.write`, `storage.delete`,
`http.request`, `metrics.read`, `schedule.list`, `log.write` y
`bluetooth.status`; cada una exige el permiso correspondiente en el manifiesto
(`403 module_permission_denied` si falta).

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

Activa o desactiva módulos. Solo se modifican los módulos indicados.

```bash
curl -X PUT -H 'Content-Type: application/json' \
  -d '{"modules":{"cron":false}}' \
  http://ESP32_IP/api/modules
```

- `404 unknown_module` si el identificador no existe.
- `400 required_module` si se intenta desactivar un módulo obligatorio.
- `400 invalid_modules` si el cuerpo no es un objeto de booleanos.

### `GET /api/settings/locale`

Público. Devuelve el idioma de la interfaz y los idiomas disponibles. No requiere token porque la interfaz tiene que poder conocer el idioma antes de que el administrador introduzca el token.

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

Cambia el idioma de la interfaz y lo guarda en NVS. **Protegido**: requiere el token Bearer si el firmware tiene `ADMIN_TOKEN` configurado.

```bash
curl -X PUT -H 'Content-Type: application/json' \
  -d '{"locale":"en"}' \
  http://ESP32_IP/api/settings/locale
```

- `400 invalid_locale` si falta la clave `locale` o el idioma no está entre los disponibles.
- `500 storage_error` si NVS no permite guardar la preferencia.

### `GET /api/schedules`

Devuelve las tareas programadas, la hora del dispositivo y el desfase aplicado.

```bash
curl http://ESP32_IP/api/schedules
```

### `POST /api/schedules`

Crea una tarea programada.

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{
        "name": "Consultar sensor",
        "url": "https://ejemplo.com/api/datos",
        "method": "POST",
        "body": "{\"id\":1}",
        "cron_expression": "*/15 * * * *",
        "enabled": true,
        "headers": [{"name": "Content-Type", "value": "application/json"}]
      }' \
  http://ESP32_IP/api/schedules
```

Las cabeceras también pueden enviarse como objeto: `{"Content-Type":"application/json"}`.

### `PUT /api/schedules/{id}` y `DELETE /api/schedules/{id}`

Actualizan o eliminan una tarea. `PUT` reemplaza todos los campos de la tarea.

### `POST /api/schedules/{id}/run`

Encola una ejecución manual y responde `202 Accepted` sin bloquear el servidor HTTP. El resultado queda registrado en la tarea y se consulta en `GET /api/schedules`.

```bash
curl -X POST http://ESP32_IP/api/schedules/1/run
```

### `GET /api/scheduler/settings` y `PUT /api/scheduler/settings`

Lee o actualiza el desfase horario del programador, en minutos respecto de UTC. El panel lo pide en **horas** (`-3` para Argentina) y convierte a minutos al guardar.

```bash
curl -X PUT -H 'Content-Type: application/json' \
  -d '{"timezone_offset_minutes":-180}' \
  http://ESP32_IP/api/scheduler/settings
```

### `GET /api/terminal`

Protegido. Devuelve la lista de comandos admitidos por el terminal, con la clave de traducción de cada descripción para que la interfaz la muestre en el idioma activo.

```bash
curl -H 'Authorization: Bearer TU_TOKEN' http://ESP32_IP/api/terminal
```

```json
{
  "ok": true,
  "commands": [
    {"name": "help", "description_key": "cmd_help"},
    {"name": "ls [ruta]", "description_key": "cmd_ls"}
  ]
}
```

### `POST /api/terminal`

Protegido. Ejecuta una línea de comando y devuelve su salida.

```bash
curl -X POST -H 'Content-Type: application/json' \
  -H 'Authorization: Bearer TU_TOKEN' \
  -d '{"command":"uptime"}' \
  http://ESP32_IP/api/terminal
```

```json
{
  "ok": true,
  "exit_code": 0,
  "output": "Activo 3d 4h 5m 6s\nCores: 2 a 160 MHz",
  "clear": false
}
```

- `400 invalid_command` si falta la clave `command`.
- `403 module_disabled` si el módulo Terminal está desactivado.
- `ok: false` y `exit_code: 1` cuando el comando no existe o no se puede ejecutar.

### `GET /api/records`

Protegido. Devuelve los registros almacenados en la base de datos SQLite.

```bash
curl -H 'Authorization: Bearer TU_TOKEN' http://ESP32_IP/api/records
```

```json
{
  "ok": true,
  "count": 1,
  "records": [
    {
      "id": 1,
      "name": "Sensor exterior",
      "category": "Sensores",
      "quantity": 3,
      "notes": "Medición cada hora",
      "created_at": 1793020024,
      "updated_at": 1793020024
    }
  ]
}
```

### `POST /api/records`

Protegido. Crea un registro.

```bash
curl -X POST -H 'Content-Type: application/json' \
  -d '{"name":"Sensor exterior","category":"Sensores","quantity":3,"notes":"Medición cada hora"}' \
  http://ESP32_IP/api/records
```

- `400 invalid_record` si falta el nombre, si un texto supera su longitud máxima o si la cantidad está fuera de rango.
- `409 too_many_records` si se alcanza el límite de 500 registros.
- `503 database_unavailable` si la base de datos no se pudo abrir.

### `GET /api/records/{id}`, `PUT /api/records/{id}` y `DELETE /api/records/{id}`

Protegidos. Consultan, actualizan y eliminan un registro. `404 not_found` si el identificador no existe.

### Tablas propias

Protegidas. La tabla de endpoints está en [Registros (SQLite)](#api). En resumen:

```bash
# Crear una tabla propia
curl -X POST -H 'Content-Type: application/json' \
  -d '{"name":"Inventario","description":"","fields":[{"name":"Producto","type":"text","required":true},{"name":"Cantidad","type":"number"}]}' \
  http://ESP32_IP/api/record-tables

# Listar sus filas (100 por página)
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
    {"id": 150, "values": ["Teclado", "3"], "created_at": 1793044586, "updated_at": 1793044586}
  ]
}
```

- `limit` se acota a 500 y `offset` a 500; los valores ausentes, inválidos o negativos usan el valor por defecto (100 y 0).
- Las filas se devuelven de la más reciente a la más antigua.
- Las listas se envían **por partes** (`Transfer-Encoding: chunked`): con cientos de filas, construir el JSON completo en memoria agotaría el heap del ESP32 y la petición fallaría sin respuesta.
- `400 invalid_table` / `400 invalid_row` si la definición o los valores no son válidos, `404 not_found` si la tabla o la fila no existen, `409 too_many_tables` / `409 too_many_rows` si se supera un límite y `507 database_full` si la partición de la base de datos está llena.

### Copias de seguridad de la base de datos

Protegidas. La tabla de endpoints está en [Registros (SQLite)](#api). En resumen:

```bash
# Estado de la base de datos
curl -H 'Authorization: Bearer TU_TOKEN' http://ESP32_IP/api/database

# Descargar la copia (fichero records-AAAAMMDD-HHMMSS.db)
curl -H 'Authorization: Bearer TU_TOKEN' \
  -o copia.db http://ESP32_IP/api/database/backup

# Restaurar una copia
curl -X POST -H 'Authorization: Bearer TU_TOKEN' \
  -H 'Content-Type: application/octet-stream' \
  --data-binary @copia.db http://ESP32_IP/api/database/restore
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

- La descarga es binaria y se envía por partes (`Transfer-Encoding: chunked`), con `Content-Disposition: attachment`.
- La restauración acepta el cuerpo binario tal cual (`Content-Type: application/octet-stream`) y responde `{"ok": true, "restored": true, "size": 69632}`.
- `400 invalid_backup` si el fichero no es una base de datos SQLite válida, `400 incomplete_upload` si la subida se corta, `413 backup_too_large` si supera los 512 KiB y `507 database_full` si no hay espacio en la partición.
- Restaurar **sustituye** todos los datos: es la operación que usa el botón «Restaurar copia» del panel, previa confirmación.

### `GET /api/tunnel`

Protegida. Devuelve el estado del [túnel remoto](#túnel-remoto-pinggy).

```bash
curl -H 'Authorization: Bearer TU_TOKEN' http://ESP32_IP/api/tunnel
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

- `enabled`: si el túnel se compiló habilitado (`PINGGY_ENABLED`).
- `state`: `disabled`, `starting`, `connected`, `reconnecting` o `stopped`.
- `url`: la URL pública. Solo tiene valor mientras el estado es `connected`; al reconectar cambia.
- `attempts`: número de intentos de conexión desde el arranque.
- `last_error`: nombre del último error de ESP-IDF (`ESP_ERR_TIMEOUT`, ...). No es texto traducible: sirve para diagnosticar.

## Autenticación

Si `ADMIN_TOKEN` tiene un valor, estas operaciones exigen el token en una de
estas dos cabeceras:

```http
X-Admin-Token: TU_TOKEN
```

```http
Authorization: Bearer TU_TOKEN
```

`X-Admin-Token` es la que usa la interfaz: a través del túnel de Pinggy la
cabecera `Authorization` la consume el proxy para su autenticación básica y el
navegador no puede enviar las dos a la vez. El firmware acepta las dos y
compara el valor en tiempo constante.

Se protegen `GET /api/system`, `GET /api/files`, `GET /api/files/download`, `PUT /api/files/*`, `DELETE /api/files/*`, `POST /api/directories`, `GET/PUT /api/modules`, `GET/POST/PUT/DELETE /api/schedules*`, `GET/PUT /api/scheduler/settings`, `GET/POST /api/terminal`, `GET/POST/PUT/DELETE /api/records*`, `GET/POST/PUT/DELETE /api/record-tables*`, `GET /api/database`, `GET /api/database/backup`, `POST /api/database/restore`, `GET /api/tunnel` y `PUT /api/settings/locale`. `GET /api/health`, `GET /api/settings/locale` y los recursos estáticos siguen siendo públicos.

```bash
curl -H 'X-Admin-Token: TU_TOKEN' \
  http://ESP32_IP/api/files
```

La interfaz guarda el token únicamente en `sessionStorage` de la pestaña actual.

`GET /api/health` publica si la API exige token (`authentication_required`). Si
no lo exige, el panel **no pide el token**: la casilla de Configuración queda
deshabilitada y se indica que el firmware no lo necesita.

## Estructura

```text
src/
├── main.cpp
├── app_config.h
├── assets/
│   ├── index.html                incluye las secciones de cámaras y bluetooth
│   ├── css/app.css
│   └── js/
│       ├── app.js
│       └── sweetalert2.all.min.js
├── bluetooth/
│   ├── bluetooth_service.h
│   └── bluetooth_service.cpp  periférico BLE (NimBLE) con servicio GATT propio
├── camera/
│   ├── camera_service.h
│   └── camera_service.cpp     descubrimiento ONVIF, sonda RTSP y captura del fotograma H.264
├── database/
│   ├── database_service.h
│   └── database_service.cpp
├── modules/
│   ├── module_service.h
│   ├── module_service.cpp     registro de los módulos fijos del panel
│   ├── module_catalog.h
│   ├── module_catalog.cpp     catálogo de paquetes y secciones nativas: manifiesto, permisos, NVS
│   ├── module_runtime.h
│   └── module_runtime.cpp     acciones limitadas que puede pedir un módulo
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
├── esp32_sqlite/          amalgama oficial de SQLite + VFS propio sobre FAT
│   ├── CMakeLists.txt
│   ├── sqlite3.c
│   ├── sqlite3.h
│   └── sqlite_flash_vfs.c  VFS POSIX de SQLite para la partición FAT
└── esp32_ssh/             cliente SSH mínimo para el túnel inverso de Pinggy
    ├── CMakeLists.txt
    ├── include/
    │   └── ssh_client.h    configuración y punto de entrada del cliente
    ├── ssh_client.cpp      autenticación, reenvío de puertos y proxy TCP
    ├── ssh_crypto.h        PSA Crypto: ECDH, RSA, AES-CTR, HMAC-SHA256
    ├── ssh_crypto.cpp
    ├── ssh_transport.h     framing del paquete SSH y gestión de canales
    ├── ssh_transport.cpp
    └── ssh_kex.cpp         intercambio de claves y verificación de la firma

scripts/
├── load_env.py             carga .env y genera los cabeceros incrustados
├── minify_assets.py        minifica HTML, CSS y JavaScript
├── publish_assets.py       publica los recursos minificados en el dispositivo
├── check_assets.py         validación estática de los recursos
└── check_files_panel.js    pruebas funcionales contra un DOM simulado

docs/
└── MODULE_SYSTEM.md
```

Los servicios están separados para poder evolucionar la interfaz sin acoplar la lógica de métricas, Wi-Fi, módulos o almacenamiento al servidor HTTP.

Convenciones del proyecto: los **cabeceros** usan extensión `.h` y las **fuentes** `.cpp`. Los ficheros generados por `scripts/load_env.py` (`app_config_generated.h` y `embedded_assets.h`) siguen la misma convención.

## Notas de la versión actual

- Los archivos se organizan en `/littlefs/www` con rutas relativas y carpetas; los recursos del sistema viven en `index.html`, `css/app.css`, `js/app.js` y `js/sweetalert2.all.min.js`.
- **Se publica cualquier tipo de archivo**: no hay lista blanca de extensiones. El único límite es el tamaño (512 KB por archivo, `MAX_UPLOAD_BYTES`).
- Se rechazan rutas con `..`, componentes ocultos, caracteres de control y nombres de archivo con caracteres no permitidos.
- La base de datos **no** está en LittleFS: vive en la partición `db` (FAT con wear-levelling) y se monta en `/db`. LittleFS se queda con los archivos web.
- El nombre del sitio sale de `SITE_NAME` (variable de entorno, con valor por defecto) y se aplica en el título de la pestaña, en la marca de la barra lateral y en la cabecera del terminal.
- La carga de CPU es una estimación acumulada a partir del tiempo de la tarea idle de cada núcleo.
- El primer arranque instala `index.html`, `css/app.css`, `js/app.js` y `js/sweetalert2.all.min.js` embebidos. El marcador `.defaults-installed` evita sobrescribir archivos personalizados al reiniciar y permite migrar la distribución plana anterior a la versión con carpetas.
- Si se elimina `index.html`, `css/app.css`, `js/app.js` o `js/sweetalert2.all.min.js`, el servidor puede responder con la copia embebida equivalente. Como los archivos publicados en LittleFS tienen prioridad, hay que republicarlos después de cada cambio en `src/assets/`: `python3 scripts/publish_assets.py` los minifica y los sube.
- Las carpetas del sistema (`css` y `js`) y los archivos que contienen no se pueden eliminar: la API responde `409 protected_file`.
- La NVS usa tres espacios de nombres: `nvs` para las credenciales de Wi-Fi, `scheduler` para las tareas programadas y `modules` para el estado de los módulos.
- Las expresiones cron se evaluan con la regla habitual: cuando el día del mes y el día de la semana están ambos restringidos, basta con que coincida uno de los dos.
- La cola de ejecuciones manuales se atiende desde la tarea del programador, de modo que el servidor HTTP nunca queda bloqueado durante una petición externa.
- El túnel remoto se configura **solo** en tiempo de compilación (`PINGGY_*` en `.env`). La interfaz únicamente informa del estado: no hay ningún control que parezca cambiarlo en caliente.
- El túnel corre en su propia tarea de FreeRTOS (pila de 8 KB, la pila de PSA Crypto necesita más de 4 KB) y reconecta solo con espera progresiva (5 s, 10 s, 20 s, 40 s como máximo). El servidor HTTP nunca se bloquea por el túnel.
- Bluetooth se configura **solo** en tiempo de compilación (`BLUETOOTH_ENABLED` y `BLUETOOTH_DEVICE_NAME` en `.env`). El panel informa del estado del enlace, pero no lo enciende ni lo apaga.
- Las secciones integradas del panel (Cámaras IP y Bluetooth) **no** son paquetes: su interfaz vive en `index.html`, `app.css` y `app.js` y su descriptor está definido en C++ (`native_sections[]` en `src/modules/module_catalog.cpp`). No hay nada que sembrar en LittleFS: sus datos privados viven en `private/<id>/data/`, fuera de la raíz web.
- La carpeta `modules/` está reservada a los paquetes que instala el usuario y está protegida para el gestor de archivos (los paquetes se borran desde el catálogo), pero cada módulo puede borrar sus propios datos con la acción `storage.delete`. La carpeta `private/` también está protegida (409 `protected_file`): sus datos son de las secciones del panel y se gestionan desde ellas.
- LittleFS no admite que dos tareas lo usen a la vez: el servicio de almacenamiento serializa las operaciones con un mutex recursivo, porque ahora lo tocan el servidor HTTP, la terminal y el host BLE.
