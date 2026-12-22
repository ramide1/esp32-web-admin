(() => {
  "use strict";

  const THEME_STORAGE_KEY = "esp32-admin-theme";
  const ACCENT_STORAGE_KEY = "esp32-admin-accent";
  const SIDEBAR_COLLAPSED_STORAGE_KEY = "esp32-admin-sidebar-collapsed";
  const TOKEN_STORAGE_KEY = "esp32-admin-token";
  const LOCALE_STORAGE_KEY = "esp32-admin-locale";
  const DEFAULT_THEME = "dark";
  const DEFAULT_ACCENT = "cyan";
  const ACCENT_OPTIONS = ["cyan", "emerald", "violet", "amber", "rose"];
  const MOBILE_BREAKPOINT = "(max-width: 960px)";
  const MODULE_IDS = ["metrics", "files", "cron", "terminal", "records", "cameras", "bluetooth", "settings"];
  // Secciones del panel: forman parte del firmware, no son paquetes y no se
  // pueden instalar. El firmware mantiene la misma tabla en C++ y rechaza
  // cualquier paquete con estos identificadores.
  const NATIVE_SECTION_IDS = ["cameras", "bluetooth"];
  const DEFAULT_LOCALE = "es";
  const SUPPORTED_LOCALES = ["es", "en", "pt"];
  const BODY_METHODS = new Set(["POST", "PUT", "PATCH"]);

  const state = {
    token: sessionStorage.getItem(TOKEN_STORAGE_KEY) || "",
    // null = todavia no se sabe si el firmware exige token. Lo publica
    // GET /api/health en el campo "authentication_required".
    authenticationRequired: null,
    locale: readStoredLocale(),
    site: "ESP32 Console",
    theme: DEFAULT_THEME,
    accent: DEFAULT_ACCENT,
    toastTimer: null,
    sidebarOpen: false,
    sidebarCollapsed: false,
    activeModule: "metrics",
    editingScheduleId: null,
    schedules: [],
    timezoneOffsetMinutes: -180,
    currentDirectory: "",
    moduleStates: {
      metrics: true,
      files: true,
      cron: true,
      terminal: true,
      records: true,
      cameras: true,
      bluetooth: true,
      settings: true,
    },
    lastHealth: null,
    lastMetrics: null,
    lastFiles: null,
    lastSchedules: null,
    lastModules: [],
    lastTunnel: null,
    // Modulos instalados en caliente (paquetes de /api/modules/catalog).
    installedModules: [],
    // Marcos de los modulos instalados: id -> iframe.
    moduleFrames: new Map(),
    terminalHistory: [],
    terminalHistoryIndex: -1,
    terminalCommands: [],
    records: [],
    editingRecordId: null,
    recordTables: [],
    activeRecordTableId: null,
    recordRows: [],
    recordRowsOffset: 0,
    recordRowsTotal: 0,
    recordRowsLimit: 100,
    editingRecordTableId: null,
    editingRecordRowId: null,
    recordTableFields: [],
    recordsTab: "general",
  };

  const MODULE_LABEL_KEYS = {
    metrics: "nav_overview",
    files: "nav_files",
    cron: "nav_schedules",
    terminal: "nav_terminal",
    records: "nav_records",
    cameras: "nav_cameras",
    bluetooth: "nav_bluetooth",
    settings: "nav_settings",
  };

  const elements = {
    body: document.body,
    appShell: document.querySelector("#app-shell"),
    sidebar: document.querySelector("#sidebar"),
    sidebarBackdrop: document.querySelector("#sidebar-backdrop"),
    sidebarClose: document.querySelector("#sidebar-close"),
    sidebarCollapse: document.querySelector("#sidebar-collapse"),
    menuToggle: document.querySelector("#menu-toggle"),
    navItems: Array.from(document.querySelectorAll("[data-nav-section]")),
    moduleViews: Array.from(document.querySelectorAll("[data-module-view]")),
    nav: document.querySelector(".sidebar-nav"),
    content: document.querySelector("#main-content"),
    themeToggle: document.querySelector("#theme-toggle"),
    themeLabel: document.querySelector("#theme-label"),
    themeColor: document.querySelector('meta[name="theme-color"]'),
    themeOptions: Array.from(document.querySelectorAll("[data-theme-option]")),
    accentOptions: Array.from(document.querySelectorAll("[data-accent-option]")),
    sidebarDeviceIp: document.querySelector("#sidebar-device-ip"),
    sidebarDeviceUptime: document.querySelector("#sidebar-device-uptime"),
    sidebarDeviceState: document.querySelector("#sidebar-device-state"),
    sidebarDeviceStateLabel: document.querySelector("#sidebar-device-state-label"),
    cpuLoad: document.querySelector("#cpu-load"),
    cpuDetail: document.querySelector("#cpu-detail"),
    cpuMeter: document.querySelector("#cpu-meter"),
    ramUsage: document.querySelector("#ram-usage"),
    ramDetail: document.querySelector("#ram-detail"),
    ramMeter: document.querySelector("#ram-meter"),
    freeMemory: document.querySelector("#free-memory"),
    restartDevice: document.querySelector("#restart-device"),
    storageUsage: document.querySelector("#storage-usage"),
    storageDetail: document.querySelector("#storage-detail"),
    storageMeter: document.querySelector("#storage-meter"),
    uptime: document.querySelector("#uptime"),
    taskDetail: document.querySelector("#task-detail"),
    chipModel: document.querySelector("#chip-model"),
    cpuFrequency: document.querySelector("#cpu-frequency"),
    dropZone: document.querySelector("#drop-zone"),
    fileInput: document.querySelector("#file-input"),
    fileCount: document.querySelector("#file-count"),
    filesBody: document.querySelector("#files-body"),
    fileBreadcrumb: document.querySelector("#file-breadcrumb"),
    createDirectory: document.querySelector("#create-directory"),
    uploadDestination: document.querySelector("#upload-destination"),
    refreshFiles: document.querySelector("#refresh-files"),
    tokenInput: document.querySelector("#token-input"),
    saveToken: document.querySelector("#save-token"),
    accessPanel: document.querySelector("#access-panel"),
    tokenStatus: document.querySelector("#token-status"),
    toast: document.querySelector("#toast"),
    schedulerStatus: document.querySelector("#scheduler-status"),
    schedulerTime: document.querySelector("#scheduler-time"),
    schedulerTimeState: document.querySelector("#scheduler-time-state"),
    refreshSchedules: document.querySelector("#refresh-schedules"),
    scheduleForm: document.querySelector("#schedule-form"),
    scheduleFormTitle: document.querySelector("#schedule-form-title"),
    scheduleName: document.querySelector("#schedule-name"),
    scheduleUrl: document.querySelector("#schedule-url"),
    scheduleMethod: document.querySelector("#schedule-method"),
    scheduleCron: document.querySelector("#schedule-cron"),
    scheduleBody: document.querySelector("#schedule-body"),
    scheduleBodyField: document.querySelector("#schedule-body-field"),
    scheduleHeaders: document.querySelector("#schedule-headers"),
    scheduleEnabled: document.querySelector("#schedule-enabled"),
    saveSchedule: document.querySelector("#save-schedule"),
    cancelScheduleEdit: document.querySelector("#cancel-schedule-edit"),
    scheduleList: document.querySelector("#schedule-list"),
    scheduleCount: document.querySelector("#schedule-count"),
    timezoneForm: document.querySelector("#timezone-form"),
    timezoneOffset: document.querySelector("#timezone-offset"),
    saveTimezone: document.querySelector("#save-timezone"),
    moduleList: document.querySelector("#module-list"),
    refreshModules: document.querySelector("#refresh-modules"),
    installedModuleList: document.querySelector("#installed-module-list"),
    refreshInstalledModules: document.querySelector("#refresh-installed-modules"),
    modulePackageInput: document.querySelector("#module-package-input"),
    moduleAllowedHosts: document.querySelector("#module-allowed-hosts"),
    installModule: document.querySelector("#install-module"),
    schedulerSettingsPanel: document.querySelector("#scheduler-settings-panel"),
    tunnelPanel: document.querySelector("#tunnel-panel"),
    tunnelDot: document.querySelector("#tunnel-dot"),
    tunnelState: document.querySelector("#tunnel-state"),
    tunnelAttempts: document.querySelector("#tunnel-attempts"),
    tunnelDetail: document.querySelector("#tunnel-detail"),
    tunnelUrlRow: document.querySelector("#tunnel-url-row"),
    tunnelUrl: document.querySelector("#tunnel-url"),
    openTunnelUrl: document.querySelector("#open-tunnel-url"),
    copyTunnelUrl: document.querySelector("#copy-tunnel-url"),
    refreshTunnel: document.querySelector("#refresh-tunnel"),
    tunnelSecurityNote: document.querySelector("#tunnel-security-note"),
    localeSelect: document.querySelector("#locale-select"),
    terminalOutput: document.querySelector("#terminal-output"),
    terminalForm: document.querySelector("#terminal-form"),
    terminalInput: document.querySelector("#terminal-input"),
    terminalRun: document.querySelector("#terminal-run"),
    terminalCommands: document.querySelector("#terminal-commands"),
    clearTerminal: document.querySelector("#clear-terminal"),
    recordsList: document.querySelector("#records-list"),
    recordCount: document.querySelector("#record-count"),
    recordForm: document.querySelector("#record-form"),
    recordFormTitle: document.querySelector("#record-form-title"),
    recordName: document.querySelector("#record-name"),
    recordCategory: document.querySelector("#record-category"),
    recordQuantity: document.querySelector("#record-quantity"),
    recordNotes: document.querySelector("#record-notes"),
    saveRecord: document.querySelector("#save-record"),
    cancelRecordEdit: document.querySelector("#cancel-record-edit"),
    refreshRecords: document.querySelector("#refresh-records"),
    recordsTabs: Array.from(document.querySelectorAll(".records-tab")),
    recordsGeneral: document.querySelector("#records-general"),
    recordsTables: document.querySelector("#records-tables"),
    recordTablesList: document.querySelector("#record-tables-list"),
    recordTableForm: document.querySelector("#record-table-form"),
    recordTableFormTitle: document.querySelector("#record-table-editor-title"),
    recordTableName: document.querySelector("#record-table-name"),
    recordTableDescription: document.querySelector("#record-table-description"),
    recordTableFields: document.querySelector("#record-table-fields"),
    addRecordTableField: document.querySelector("#add-record-table-field"),
    createRecordTable: document.querySelector("#create-record-table"),
    cancelRecordTableEdit: document.querySelector("#cancel-record-table-edit"),
    recordRowsLayout: document.querySelector("#record-rows-layout"),
    recordRowsTitle: document.querySelector("#record-rows-title"),
    recordRowsHead: document.querySelector("#record-rows-head"),
    recordRowsBody: document.querySelector("#record-rows-body"),
    recordRowsEmpty: document.querySelector("#record-rows-empty"),
    recordRowsPagination: document.querySelector("#record-rows-pagination"),
    recordRowsPaginationInfo: document.querySelector("#record-rows-pagination-info"),
    recordRowsPrevious: document.querySelector("#record-rows-previous"),
    recordRowsNext: document.querySelector("#record-rows-next"),
    addRecordRow: document.querySelector("#add-record-row"),
    recordRowFormPanel: document.querySelector("#record-row-form-panel"),
    recordRowForm: document.querySelector("#record-row-form"),
    recordRowFormTitle: document.querySelector("#record-row-form-title"),
    recordRowFields: document.querySelector("#record-row-fields"),
    cancelRecordRowEdit: document.querySelector("#cancel-record-row-edit"),
    databaseBackupDownload: document.querySelector("#download-database-backup"),
    databaseBackupRestore: document.querySelector("#restore-database-backup"),
    databaseBackupInfo: document.querySelector("#database-backup-info"),
  };

  // No whitelist of extensions: the panel publishes any file. The only
  // limit is the size, which must match the firmware limit (MAX_UPLOAD_BYTES).
  const MAX_UPLOAD_BYTES = 512 * 1024;

  const TRANSLATIONS = {
    es: {
      page_title: "{site} · Panel local",
      meta_description: "Panel local para supervisar y administrar un ESP32 con ESP-IDF y LittleFS.",
      skip_to_content: "Ir al contenido",
      nav_main: "Navegación principal",
      nav_sections: "Secciones del panel",
      nav_label: "Navegación",
      nav_overview: "Resumen",
      nav_files: "Archivos",
      nav_schedules: "Tareas programadas",
      nav_settings: "Configuración",
      brand_label: "{site}, ir al resumen",
      brand_tagline: "Administración local",
      collapse_sidebar: "Contraer menú lateral",
      close_sidebar: "Cerrar menú lateral",
      open_sidebar: "Abrir menú lateral",
      close_menu: "Cerrar menú",
      checking_device: "Comprobando dispositivo…",
      offline: "Sin conexión",
      cpu: "Procesador",
      cpu_average: "Carga CPU media",
      ram: "Memoria RAM",
      waiting_metrics: "Esperando métricas",
      space_used: "Espacio utilizado",
      activity: "Actividad",
      waiting_freertos: "Esperando FreeRTOS",
      model: "modelo",
      overview_subtitle: "Rendimiento y estado del dispositivo en tiempo real.",
      files_title: "Archivos web",
      files_subtitle: "Publica y organiza los recursos que sirve el ESP32.",
      refresh: "Actualizar",
      publish_files: "Publicar archivos",
      publish_files_hint: "Cualquier tipo de archivo.",
      drop_files: "Arrastra archivos aquí",
      drop_files_hint: "o selecciona uno o varios desde el equipo",
      upload_to: "Se publica en",
      upload_with_temp: "usando un archivo temporal.",
      published_content: "Contenido publicado",
      published_content_hint: "Carpetas y recursos disponibles en el servidor web.",
      new_folder: "Nueva carpeta",
      breadcrumb_label: "Ruta de las carpetas",
      name: "Nombre",
      size: "Tamaño",
      modified: "Modificado",
      actions: "Acciones",
      loading_files: "Cargando archivos…",
      cron_subtitle: "Ejecuta peticiones HTTP con una expresión cron usando el reloj sincronizado por SNTP.",
      scheduler_clock: "Reloj del programador",
      waiting_sync: "Esperando sincronización…",
      schedule_form_hint: "Define una petición y su periodicidad.",
      name_placeholder: "Ejemplo: consultarsensor",
      url_placeholder: "https://ejemplo.com/api/datos",
      method: "Método",
      cron_expression: "Expresión cron",
      cron_help: "minuto · hora · día del mes · mes · día de la semana",
      request_body: "Cuerpo de la petición",
      http_headers: "Cabeceras HTTP",
      json_object_optional: "Objeto JSON (opcional)",
      enable_now: "Activar inmediatamente",
      cancel_edit: "Cancelar edición",
      configured_tasks: "Tareas configuradas",
      configured_tasks_hint: "Se guardan de forma persistente en NVS.",
      loading_tasks: "Cargando tareas…",
      settings_subtitle: "Módulos, acceso administrativo y preferencias del dispositivo.",
      modules: "Módulos",
      modules_hint: "Activa o desactiva las secciones del panel. El estado se guarda en NVS.",
      loading_modules: "Cargando módulos…",
      installed_modules: "Módulos adicionales",
      installed_modules_hint: "Paquetes que amplían el panel sin recompilar el firmware. Se instalan desde aquí y se pueden quitar cuando ya no los uses. Las secciones Cámaras IP y Bluetooth forman parte del panel.",
      install_module: "Instalar un módulo",
      install_module_hint: "El paquete debe ser un ZIP con el manifiesto module.json. Los hosts indicados se añaden a los permitidos por el manifiesto.",
      module_package: "Paquete",
      allowed_hosts: "Hosts HTTP permitidos",
      allowed_hosts_hint: "Opcional: se añaden a los que declara el manifiesto.",
      install: "Instalar",
      installing_module: "Instalando el módulo…",
      install_module_failed: "No se pudo instalar el módulo",
      install_module_no_manifest: "El paquete no contiene un manifiesto module.json",
      install_module_invalid_id: "El identificador del módulo no es válido",
      install_module_reserved_id:
        "Ese identificador es una sección del panel y no se puede instalar como paquete",
      install_module_already: "El módulo ya está instalado",
      install_module_success: "Módulo «{label}» instalado",
      uninstall_module: "Desinstalar",
      uninstall_module_confirm: "Se borrarán el paquete y los datos de «{label}». ¿Continuar?",
      uninstall_module_success: "Módulo «{label}» desinstalado",
      uninstall_module_failed: "No se pudo desinstalar el módulo",
      open_module: "Abrir",
      module_version: "versión {version}",
      module_permissions: "Permisos: {permissions}",
      module_no_permissions: "sin permisos",
      perm_storage: "almacenamiento",
      perm_http: "red",
      perm_metrics: "métricas",
      perm_schedule: "programador",
      perm_log: "registro",
      perm_bluetooth: "bluetooth",
      perm_camera: "cámaras",
      installed_modules_empty: "No hay módulos adicionales.",
      module_frame_reload: "Recargar",
      module_load_failed: "No se pudo cargar el módulo",
      admin_access: "Acceso administrativo",
      admin_access_before: "Se requiere cuando",
      admin_access_after: "está configurado en el firmware.",
      admin_token: "Token de administración",
      token_placeholder: "Introduce el token si es necesario",
      save_token: "Guardar token",
      token_not_required: "Este firmware no exige un token de administración.",
      token_session_before: "Se conserva únicamente en",
      token_session_after: "de esta pestaña.",
      tunnel_title: "Túnel remoto",
      tunnel_hint: "Publica el panel fuera de la red local mediante un túnel inverso SSH.",
      tunnel_state_disabled: "Desactivado",
      tunnel_state_starting: "Conectando",
      tunnel_state_connected: "Conectado",
      tunnel_state_reconnecting: "Reconectando",
      tunnel_state_stopped: "Detenido",
      tunnel_detail_disabled: "El túnel se configura al compilar el firmware y no está activo.",
      tunnel_detail_starting: "Estableciendo la sesión SSH con el servidor remoto.",
      tunnel_detail_connected: "El panel está publicado y acepta conexiones entrantes.",
      tunnel_detail_reconnecting: "La sesión se interrumpió. El dispositivo reintenta automáticamente.",
      tunnel_detail_stopped: "El servicio del túnel está detenido.",
      tunnel_security_note_required: "La URL pública exige las credenciales básicas del túnel y, además, el token de administración del panel.",
      tunnel_security_note_no_token: "La URL pública solo exige las credenciales básicas del túnel: este firmware no pide token de administración.",
      tunnel_security_note_disabled: "El túnel está desactivado en este firmware: no hay URL pública.",
      tunnel_attempts: "{count} intentos",
      copy_url: "Copiar URL",
      open_url: "Abrir",
      toast_url_copied: "La URL se copió al portapapeles",
      toast_copy_failed: "No se pudo copiar la URL",
      toast_tunnel_load_failed: "No se pudo consultar el estado del túnel",
      task_scheduler: "Programador de tareas",
      task_scheduler_hint: "Zona horaria utilizada para interpretar las expresiones cron.",
      utc_offset: "Desfase respecto de UTC (horas)",
      examples: "Ejemplos",
      save_offset: "Guardar desfase",
      sntp_note_before: "La hora base se sincroniza mediante SNTP con",
      sntp_note_after: ".",
      language: "Idioma",
      language_hint: "Idioma de la interfaz del panel.",
      language_field: "Idioma de la interfaz",
      language_es: "Español",
      language_en: "English",
      language_pt: "Português",
      language_saved: "El idioma de la interfaz se actualizó",
      language_save_failed: "No se pudo guardar el idioma",
      theme_light: "Usar tema claro",
      theme_dark: "Usar tema oscuro",
      request_failed: "La petición falló ({status})",
      incomplete_response: "El dispositivo cortó la respuesta; reinténtalo",
      token_required: "Introduce el token de acceso en Configuración",
      no_address: "Sin dirección",
      active_for: "Activo {uptime}",
      device_available: "ESP32 disponible",
      device_unavailable: "ESP32 sin conexión",
      ram_free_of: "{free} libres de {total}",
      free_memory: "Liberar memoria",
      memory_released: "Se liberaron {released}. Ahora hay {free} libres.",
      memory_release_small: "El firmware solo ha devuelto {released}: el heap del ESP32 no se encoge. Reinicia el dispositivo para recuperarlo todo.",
      memory_release_failed: "No se pudo liberar memoria",
      restart_device: "Reiniciar dispositivo",
      restart_confirm_title: "¿Reiniciar el dispositivo?",
      restart_confirm_text: "El panel se apagará unos segundos y volverá a estar disponible. Las tareas en cola se pierden.",
      restart_confirm_button: "Reiniciar",
      restarting: "El dispositivo se está reiniciando…",
      restart_failed: "No se pudo reiniciar el dispositivo",
      storage_in_littlefs: "{total} en LittleFS",
      freertos_tasks: "{count} tareas FreeRTOS activas",
      root: "Raíz",
      go_to_root: "Ir a la raíz del sitio",
      files_count_one: "{count} elemento",
      files_count_many: "{count} elementos",
      site_root: "la raíz del sitio",
      folder_empty: "Esta carpeta está vacía.",
      no_files_published: "No hay archivos publicados todavía.",
      system: "Sistema",
      protected_folder: "Esta carpeta pertenece a la web del sistema y no puede eliminarse",
      protected_file: "Este archivo pertenece a la web del sistema y no puede eliminarse",
      delete_file_title: "Eliminar {name}",
      task_fallback_name: "Tarea {id}",
      schedule_active: "Activa",
      schedule_paused: "Pausada",
      queued: "En cola",
      next_run: "Próxima",
      last_run: "Última",
      result: "Resultado",
      no_response: "Sin respuesta",
      not_run_yet: "Todavía no ejecutada",
      edit: "Editar",
      run: "Ejecutar",
      pause: "Pausar",
      activate: "Activar",
      delete: "Eliminar",
      tasks_count_one: "{count} tarea",
      tasks_count_many: "{count} tareas",
      sntp_active: "SNTP activo · {timezone}",
      syncing_sntp: "Sincronizando por SNTP",
      no_tasks: "No hay tareas programadas todavía.",
      schedule_new: "Nueva tarea",
      schedule_create: "Crear tarea",
      schedule_save: "Guardar cambios",
      schedule_edit: "Editar tarea {id}",
      headers_invalid_json: "Las cabeceras HTTP deben ser un objeto JSON válido",
      headers_not_object: "Las cabeceras HTTP deben ser un objeto JSON",
      toast_task_updated: "La tarea se actualizó",
      toast_task_created: "La tarea se creó",
      toast_task_save_failed: "No se pudo guardar la tarea",
      toast_task_queued: "La tarea se encoló para ejecución",
      toast_task_run_failed: "No se pudo ejecutar la tarea",
      toast_task_enabled: "La tarea se activó",
      toast_task_paused: "La tarea se pausó",
      toast_task_toggle_failed: "No se pudo cambiar el estado de la tarea",
      toast_task_deleted: "La tarea se eliminó",
      toast_task_delete_failed: "No se pudo eliminar la tarea",
      confirm_delete_task: "¿Eliminar la tarea “{name}”?",
      no_modules: "No hay módulos disponibles.",
      module_active: "Activo",
      module_inactive: "Desactivado",
      module_toggle_aria: "Activar o desactivar {label}",
      toast_module_enabled: "El módulo {label} se activó",
      module_disabled: "El módulo está desactivado",
      toast_module_disabled: "El módulo {label} se desactivó",
      toast_module_toggle_failed: "No se pudo cambiar el estado del módulo",
      toast_module_load_failed: "No se pudo cargar el módulo",
      file_too_large: "El archivo supera el límite local: {name}",
      file_published: "{name} se publicó correctamente",
      upload_failed: "No se pudo subir {name}",
      new_folder_prompt: "Nombre de la nueva carpeta:",
      folder_name_empty: "El nombre de la carpeta no puede estar vacío",
      folder_created: "La carpeta “{name}” se creó",
      folder_create_failed: "No se pudo crear la carpeta",
      confirm_delete_folder: "¿Eliminar la carpeta “{name}” y todo su contenido?",
      confirm_delete_file: "¿Eliminar “{name}” de LittleFS?",
      file_deleted: "{name} se eliminó",
      file_delete_failed: "No se pudo eliminar {name}",
      download_file_title: "Descargar {name}",
      file_downloaded: "{name} se descargó",
      file_download_failed: "No se pudo descargar {name}",
      token_saved: "Token guardado en esta pestaña",
      token_removed: "Token eliminado",
      panel_update_failed: "No se pudo actualizar el panel",
      modules_read_failed: "No se pudo leer los módulos",
      offset_invalid: "El desfase debe estar entre -12 y 14 horas",
      offset_saved: "El desfase horario se guardó",
      offset_save_failed: "No se pudo guardar el desfase horario",
      folder_open_failed: "No se pudo abrir la carpeta",
      tasks_load_failed: "No se pudieron cargar las tareas",
      modules_load_failed: "No se pudieron cargar los módulos",
      modules_status_failed: "No se pudo consultar el estado de los módulos",
      connection_error: "Error de conexión",
      contact_failed: "No se pudo contactar con el ESP32",
      no_response_short: "Sin respuesta",
      nav_terminal: "Terminal",
      terminal_subtitle: "Comandos básicos del dispositivo. No hay shell detrás: solo una lista cerrada de comandos.",
      terminal_clear: "Limpiar",
      terminal_run: "Ejecutar",
      terminal_reference_title: "Comandos disponibles",
      terminal_reference_hint: "La ayuda del dispositivo está en español; estas descripciones siguen el idioma de la interfaz.",
      terminal_request_failed: "No se pudo ejecutar el comando",
      cmd_help: "Muestra esta lista de comandos",
      cmd_echo: "Repite el texto indicado",
      cmd_clear: "Limpia la pantalla del terminal",
      cmd_uptime: "Tiempo de funcionamiento del dispositivo",
      cmd_memory: "Uso de la memoria heap y de la PSRAM",
      cmd_disk: "Uso del sistema de archivos LittleFS",
      cmd_system: "Resumen del chip, la CPU y la flash",
      cmd_tasks: "Número de tareas FreeRTOS activas",
      cmd_partitions: "Mapa de particiones de la flash",
      cmd_ls: "Lista el contenido de una carpeta",
      cmd_cat: "Muestra el contenido de un archivo",
      cmd_mkdir: "Crea una carpeta",
      cmd_rm: "Elimina un archivo o una carpeta",
      cmd_modules: "Estado de los módulos del panel",
      cmd_schedules: "Tareas programadas configuradas",
      cmd_timezone: "Desfase horario del programador",
      cmd_locale: "Idioma de la interfaz",
      cmd_date: "Fecha y hora del dispositivo",
      cmd_version: "Versión del firmware",
      nav_records: "Registros",
      nav_cameras: "Cámaras IP",
      nav_bluetooth: "Bluetooth",
      cameras_subtitle: "Cámaras de la red: instantáneas, RTSP y ONVIF.",
      bluetooth_subtitle: "Enlace con el móvil por Bluetooth Low Energy.",
      records_subtitle: "Alta, edición y borrado de registros almacenados en la base de datos SQLite del dispositivo.",
      record_new_title: "Nuevo registro",
      record_form_hint: "Los campos se guardan en la memoria del dispositivo.",
      record_name: "Nombre",
      record_name_placeholder: "Ejemplo: sensor exterior",
      record_category: "Categoría",
      record_category_placeholder: "Sensores",
      record_quantity: "Cantidad",
      record_notes: "Notas",
      record_notes_placeholder: "Comentario opcional",
      record_save: "Guardar registro",
      record_save_changes: "Guardar cambios",
      record_edit_title: "Editando el registro {id}",
      record_delete_title: "Eliminar el registro {name}",
      record_quantity_value: "{quantity} uds.",
      record_created: "Creado",
      record_updated: "Actualizado",
      records_stored: "Registros almacenados",
      records_stored_hint: "Se guardan de forma persistente en el dispositivo.",
      records_empty: "Todavía no hay registros. Crea el primero con el formulario.",
      records_count_one: "{count} registro",
      records_count_many: "{count} registros",
      records_load_failed: "No se pudieron cargar los registros",
      confirm_delete_record: "Se eliminará el registro «{name}». Esta acción no se puede deshacer.",
      confirm_delete_record_title: "Eliminar registro",
      toast_record_created: "El registro se creó",
      toast_record_updated: "El registro se actualizó",
      toast_record_save_failed: "No se pudo guardar el registro",
      toast_record_deleted: "El registro se eliminó",
      toast_record_delete_failed: "No se pudo eliminar el registro",
      appearance: "Apariencia",
      appearance_hint: "Tema y color de acento del panel.",
      appearance_theme: "Tema",
      appearance_accent: "Color de acento",
      theme_option_light: "Claro",
      theme_option_dark: "Oscuro",
      accent_cyan: "Azul",
      accent_emerald: "Verde",
      accent_violet: "Violeta",
      accent_amber: "Ámbar",
      accent_rose: "Rosa",
      dialog_confirm: "Aceptar",
      dialog_cancel: "Cancelar",
      dialog_delete: "Eliminar",
      dialog_create: "Crear",
      dialog_invalid_value: "Escribe un valor.",
      new_folder_placeholder: "mi carpeta",
      confirm_delete_file_title: "Eliminar archivo",
      confirm_delete_folder_title: "Eliminar carpeta",
      confirm_delete_task_title: "Eliminar tarea",
      records_views: "Vistas de registros",
      records_tab_general: "Registros",
      records_tab_tables: "Tablas propias",
      custom_tables: "Tablas propias",
      custom_tables_hint: "Crea tablas con los campos que necesites y guarda filas en ellas.",
      custom_tables_empty: "Todavía no hay tablas propias. Crea una con «Nueva tabla».",
      custom_tables_load_failed: "No se pudieron cargar las tablas propias",
      custom_table_create: "Nueva tabla",
      custom_table_new_title: "Nueva tabla",
      custom_table_edit_title: "Editando la tabla {name}",
      custom_table_editor_hint: "Cada campo se guarda con su nombre y su tipo.",
      custom_table_name: "Nombre",
      custom_table_name_placeholder: "Ejemplo: inventario",
      custom_table_name_required: "Escribe el nombre de la tabla.",
      custom_table_description: "Descripción",
      custom_table_description_placeholder: "Opcional",
      custom_table_fields: "Campos",
      custom_table_fields_required: "Añade al menos un campo a la tabla.",
      custom_table_fields_limit: "La tabla admite hasta 8 campos.",
      custom_table_add_field: "Añadir campo",
      custom_table_save: "Guardar tabla",
      custom_table_open: "Abrir",
      custom_table_fields_count: "{count} campos",
      custom_table_rows_count: "{count} filas",
      custom_table_delete_title: "Eliminar la tabla {name}",
      confirm_delete_custom_table: "Se eliminará la tabla «{name}» y todas sus filas. Esta acción no se puede deshacer.",
      custom_rows_title: "Filas",
      custom_rows_hint: "Filas guardadas en la tabla seleccionada.",
      custom_rows_of: "Filas de {name}",
      custom_rows_empty: "La tabla todavía no tiene filas. Añade la primera con «Añadir fila».",
      custom_rows_load_failed: "No se pudieron cargar las filas",
      custom_rows_previous: "Anteriores",
      custom_rows_next: "Siguientes",
      custom_rows_page_info: "Filas {first}-{last} de {total}",
      custom_row_add: "Añadir fila",
      custom_row_new_title: "Nueva fila",
      custom_row_edit_title: "Editando la fila {id}",
      custom_row_form_hint: "Rellena los campos de la tabla.",
      custom_row_save: "Guardar fila",
      custom_row_delete_title: "Eliminar la fila {id}",
      confirm_delete_custom_row: "Se eliminará la fila {id}. Esta acción no se puede deshacer.",
      custom_value_true: "Sí",
      custom_value_false: "No",
      custom_field_name: "Nombre del campo",
      custom_field_name_placeholder: "Nombre del campo",
      custom_field_type: "Tipo del campo",
      custom_field_type_text: "Texto",
      custom_field_type_number: "Número",
      custom_field_type_boolean: "Sí o no",
      custom_field_type_date: "Fecha",
      custom_field_required: "Obligatorio",
      custom_field_remove: "Quitar el campo",
      toast_custom_table_created: "La tabla se creó",
      toast_custom_table_updated: "La tabla se actualizó",
      toast_custom_table_save_failed: "No se pudo guardar la tabla",
      toast_custom_table_deleted: "La tabla se eliminó",
      toast_custom_table_delete_failed: "No se pudo eliminar la tabla",
      toast_custom_row_created: "La fila se guardó",
      toast_custom_row_updated: "La fila se actualizó",
      toast_custom_row_save_failed: "No se pudo guardar la fila",
      toast_custom_row_deleted: "La fila se eliminó",
      toast_custom_row_delete_failed: "No se pudo eliminar la fila",
      backup_title: "Copia de seguridad",
      backup_hint: "Descarga la base de datos del dispositivo o restaura una copia anterior.",
      backup_download: "Descargar copia",
      backup_restore: "Restaurar copia",
      backup_info: "La base de datos ocupa {size} y quedan {free} libres en su partición.",
      backup_downloaded: "Se descargó la copia {name}",
      backup_download_failed: "No se pudo descargar la copia de seguridad",
      backup_restored: "La copia de seguridad se restauró",
      backup_restore_failed: "No se pudo restaurar la copia de seguridad",
      backup_restore_title: "Restaurar la copia de seguridad",
      backup_restore_confirm:
        "Se sustituirán todos los datos de la base de datos por los de «{name}». Esta acción no se puede deshacer.",
      cameras_subtitle:
        "El ESP32 no decodifica vídeo: descubre cámaras ONVIF, consulta sus perfiles, guarda instantáneas y sondea los streams RTSP.",
      cameras_badge_ready: "Listo",
      cameras_badge_searching: "Buscando…",
      cameras_badge_error: "Error",
      cameras_discover_title: "Descubrir cámaras ONVIF",
      cameras_discover_hint:
        "La búsqueda usa WS-Discovery (multicast): solo aparecen las cámaras que responden en la red local.",
      cameras_discover_action: "Buscar en la red",
      cameras_add_title: "Añadir cámara",
      cameras_add_hint: "El ESP32 solo descarga instantáneas de los hosts permitidos.",
      cameras_add_action: "Añadir",
      cameras_field_type: "Tipo",
      cameras_field_name: "Nombre",
      cameras_field_url: "Dirección",
      cameras_field_user: "Usuario (opcional)",
      cameras_field_password: "Contraseña (opcional)",
      cameras_field_hosts: "Hosts permitidos para el proxy",
      cameras_name_placeholder: "Salón",
      cameras_url_placeholder: "http://192.168.0.20/snapshot.jpg",
      cameras_hosts_placeholder: "192.168.0.20, camara.local",
      cameras_type_http: "HTTP (imagen o MJPEG)",
      cameras_type_onvif: "ONVIF",
      cameras_type_rtsp: "RTSP",
      cameras_list_title: "Cámaras",
      cameras_list_hint: "Perfiles ONVIF, instantáneas y sonda RTSP de cada cámara.",
      cameras_empty: "No hay cámaras configuradas todavía. Añade una con el formulario de arriba.",
      cameras_devices_empty: "No ha respondido ninguna cámara ONVIF.",
      cameras_device_name: "Cámara ONVIF",
      cameras_device_add: "Añadir",
      cameras_no_image: "Sin imagen",
      cameras_image_alt: "Instantánea de la cámara",
      cameras_image_error: "No se pudo cargar la imagen",
      cameras_status_discovering: "Buscando cámaras ONVIF en la red…",
      cameras_status_found: "Se encontraron {count} cámaras ONVIF.",
      cameras_status_none: "No se encontró ninguna cámara ONVIF.",
      cameras_status_added: "Cámara «{name}» añadida.",
      cameras_status_added_no_image: "Cámara «{name}» añadida, pero no se pudo capturar la instantánea.",
      cameras_status_removed: "Cámara «{name}» eliminada.",
      cameras_status_live: "Vista directa de {name}.",
      cameras_status_capturing: "Capturando {name}…",
      cameras_status_snapshot_saved: "Instantánea guardada ({path}).",
      cameras_status_snapshot_unavailable: "La cámara no entrega instantáneas; se muestra un fotograma del stream de {name}.",
      cameras_status_profiles: "Consultando los perfiles de {name}…",
      cameras_status_profiles_count: "{count} perfiles en {name}.",
      cameras_status_no_video: "La cámara {name} no tiene perfiles de vídeo.",
      cameras_status_stream: "Consultando el stream de {name}…",
      cameras_status_stream_uri: "Stream RTSP: {uri}",
      cameras_status_probe: "Sondeando {name}…",
      cameras_status_probe_done: "Sonda RTSP completa: {codec}.",
      cameras_error_url_required: "Escribe la dirección de la cámara",
      cameras_error_http_scheme: "La dirección debe empezar por http:// o https://",
      cameras_error_rtsp_scheme: "La dirección RTSP debe empezar por rtsp://",
      cameras_error_invalid_url: "La dirección de la cámara no es válida",
      cameras_error_http_auth:
        "La cámara pide autenticación HTTP que el panel no admite. Configura la cámara para usar WS-Security.",
      cameras_error_status: "La cámara respondió {status} a {action}",
      cameras_error_empty_response: "La cámara devolvió una respuesta vacía",
      cameras_error_fault: "La cámara devolvió un error: {reason}",
      cameras_error_no_media: "La cámara no expone el servicio ONVIF de medios",
      cameras_error_no_ptz: "La cámara no expone el servicio ONVIF de PTZ",
      cameras_error_no_snapshot_uri: "La cámara no devolvió la URL de la instantánea",
      cameras_error_no_stream_uri: "La cámara no devolvió la URL del stream",
      cameras_error_snapshot_status: "La cámara respondió {status} al pedir la instantánea",
      cameras_error_snapshot_path: "El ESP32 no devolvió la ruta de la instantánea",
      cameras_error_snapshot_empty: "La cámara devolvió una imagen vacía",
      cameras_snapshot_failed: "No se pudo capturar la imagen",
      cameras_profiles_failed: "No se pudieron leer los perfiles",
      cameras_stream_failed: "No se pudo consultar el stream",
      cameras_probe_failed: "No se pudo sondear el stream",
      cameras_remove_failed: "No se pudo eliminar la cámara",
      cameras_discover_failed: "No se pudo buscar cámaras ONVIF",
      cameras_save_failed: "No se pudo guardar la cámara",
      cameras_load_failed: "No se pudo leer la lista de cámaras",
      cameras_profiles_title: "Perfiles ONVIF",
      cameras_profiles_action: "Perfiles",
      cameras_snapshot_action: "Instantánea",
      cameras_stream_action: "RTSP",
      cameras_rtsp_action: "Sonda RTSP",
      cameras_rtsp_title: "Sonda RTSP",
      cameras_live_action: "Ver directo",
      cameras_capture_action: "Capturar",
      cameras_preview_action: "Vista previa",
      cameras_live_action: "Ver en directo",
      cameras_live_stop: "Detener el directo",
      cameras_status_live_waiting: "Conectando con el directo de {name}…",
      cameras_status_live: "Directo de {name} en marcha.",
      cameras_status_live_stopped: "Directo de {name} detenido.",
      cameras_error_live_unsupported: "Este navegador no admite el directo (Media Source Extensions).",
      cameras_error_live_failed: "No se pudo abrir el directo.",
      cameras_error_live_no_video: "La cámara no está entregando vídeo en directo.",
      cameras_status_preview: "Capturando un fotograma de {name}…",
      cameras_status_preview_done: "Vista previa de {name} lista ({size}).",
      cameras_status_preview_snapshot: "Este navegador no puede decodificar el vídeo; se muestra una instantánea de {name}.",
      cameras_error_preview_failed: "No se pudo capturar el fotograma",
      cameras_error_preview_decode: "El navegador no puede decodificar el fotograma H.264",
      cameras_preview_unsupported: "Este navegador no admite la vista previa H.264",
      cameras_preview_insecure: "La vista previa H.264 necesita HTTPS: ábrela por el túnel o desde localhost.",
      cameras_remove_action: "Eliminar",
      cameras_ptz_action: "PTZ",
      cameras_ptz_title: "Mover la cámara",
      cameras_ptz_zoom_in: "Zoom +",
      cameras_ptz_zoom_out: "Zoom −",
      cameras_ptz_failed: "No se pudo mover la cámara",
      cameras_info_codec: "Códec",
      cameras_info_format: "Formato",
      cameras_info_resolution: "Resolución",
      cameras_info_fps: "Fotogramas",
      cameras_info_transport: "Transporte",
      cameras_info_server: "Servidor",
      cameras_info_methods: "Métodos",
      cameras_info_control: "Control",
      bluetooth_subtitle:
        "El ESP32 se anuncia como periférico BLE: desde aquí se enlaza el móvil, se le envían archivos y se reproduce multimedia con los controles del sistema.",
      bluetooth_badge_idle: "Sin enlace",
      bluetooth_badge_busy: "Conectando…",
      bluetooth_badge_connected: "Conectado",
      bluetooth_badge_error: "Error",
      bluetooth_link_title: "Enlace con el ESP32",
      bluetooth_link_hint:
        "Web Bluetooth necesita una página segura: abre el panel desde el túnel HTTPS o desde localhost.",
      bluetooth_refresh: "Actualizar estado",
      bluetooth_connect: "Conectar",
      bluetooth_disconnect: "Desconectar",
      bluetooth_fact_device: "Dispositivo",
      bluetooth_fact_service: "Servicio",
      bluetooth_fact_chunk: "Bloque máximo",
      bluetooth_state_title: "Estado del dispositivo",
      bluetooth_state_service: "Servicio BLE",
      bluetooth_state_advertising: "Anunciando",
      bluetooth_state_connected: "Conectado",
      bluetooth_state_name: "Nombre",
      bluetooth_state_files: "Ficheros recibidos",
      bluetooth_state_bytes: "Bytes recibidos",
      bluetooth_send_title: "Enviar archivos al ESP32",
      bluetooth_send_hint:
        "Los archivos se copian por Bluetooth y se guardan en el almacenamiento privado de la sección. El límite por archivo es de 256 KiB.",
      bluetooth_send_action: "Elegir archivos",
      bluetooth_received_title: "Archivos recibidos por el ESP32",
      bluetooth_received_empty: "Todavía no hay archivos en el dispositivo. Los que envíes aparecerán aquí.",
      bluetooth_player_title: "Reproductor",
      bluetooth_add_local: "Añadir música del móvil",
      bluetooth_previous_title: "Anterior",
      bluetooth_play_title: "Reproducir",
      bluetooth_next_title: "Siguiente",
      bluetooth_yes: "Sí",
      bluetooth_no: "No",
      bluetooth_requires_secure:
        "Web Bluetooth necesita una página segura. Abre el panel desde el túnel HTTPS o desde localhost: por la IP de la red local el navegador no lo permite.",
      bluetooth_requires_unsupported:
        "Este navegador no soporta Web Bluetooth. Usa Chrome en Android (o Edge) sobre una página segura.",
      bluetooth_requires_no_adapter:
        "El navegador dice que no hay adaptador Bluetooth disponible en este dispositivo.",
      bluetooth_status_searching: "Buscando el ESP32…",
      bluetooth_status_linked: "Enlazado con {name}.",
      bluetooth_status_closed: "Enlace cerrado.",
      bluetooth_status_failed: "No se pudo consultar el estado",
      bluetooth_status_sending: "Enviando {name}…",
      bluetooth_status_sent: "«{name}» enviado.",
      bluetooth_status_send_failed: "No se pudo enviar «{name}»: {error}",
      bluetooth_status_downloading: "Descargando {name} del ESP32…",
      bluetooth_status_downloaded: "«{name}» descargado al móvil.",
      bluetooth_status_playing: "Reproduciendo {name}.",
      bluetooth_status_local_added: "{count} archivo(s) añadidos a la lista.",
      bluetooth_transfer_done: "{size} enviados",
      bluetooth_play_action: "Reproducir",
      bluetooth_download_action: "Descargar",
      bluetooth_file_name: "archivo",
      bluetooth_source_ble: "ESP32",
      bluetooth_source_local: "Móvil",
      bluetooth_media_ble: "Enviado al ESP32 por Bluetooth",
      bluetooth_media_local: "Archivo del móvil",
      bluetooth_error_connect: "No se pudo conectar con el ESP32",
      bluetooth_error_connect_first: "Conéctate al ESP32 antes de enviar archivos.",
      bluetooth_error_not_selected: "No se seleccionó ningún dispositivo.",
      bluetooth_error_device: "El dispositivo no expone el servicio esperado",
      bluetooth_error_command: "El dispositivo rechazó la orden",
      bluetooth_error_timeout: "El dispositivo no respondió a tiempo",
      bluetooth_error_no_link: "No hay enlace Bluetooth",
      bluetooth_error_limit: "El archivo supera el límite de {limit}",
      bluetooth_error_play: "No se pudo reproducir el archivo",
      bluetooth_error_download: "No se pudo descargar el archivo",
      bluetooth_error_unavailable: "El archivo no está disponible.",
      bluetooth_error_playback: "El navegador no dejó empezar la reproducción.",
      brand_name: "{site}"
    },
    en: {
      page_title: "{site} · Local panel",
      meta_description: "Local panel to monitor and administer an ESP32 with ESP-IDF and LittleFS.",
      skip_to_content: "Skip to content",
      nav_main: "Main navigation",
      nav_sections: "Panel sections",
      nav_label: "Navigation",
      nav_overview: "Overview",
      nav_files: "Files",
      nav_schedules: "Scheduled tasks",
      nav_settings: "Settings",
      brand_label: "{site}, go to the overview",
      brand_tagline: "Local administration",
      collapse_sidebar: "Collapse sidebar",
      close_sidebar: "Close sidebar",
      open_sidebar: "Open sidebar",
      close_menu: "Close menu",
      checking_device: "Checking device…",
      offline: "Offline",
      cpu: "Processor",
      cpu_average: "Average CPU load",
      ram: "RAM memory",
      waiting_metrics: "Waiting for metrics",
      space_used: "Used space",
      activity: "Activity",
      waiting_freertos: "Waiting for FreeRTOS",
      model: "model",
      overview_subtitle: "Performance and device status in real time.",
      files_title: "Web files",
      files_subtitle: "Publish and organise the resources served by the ESP32.",
      refresh: "Refresh",
      publish_files: "Publish files",
      publish_files_hint: "Any kind of file.",
      drop_files: "Drop files here",
      drop_files_hint: "or pick one or more from your computer",
      upload_to: "Published in",
      upload_with_temp: "using a temporary file.",
      published_content: "Published content",
      published_content_hint: "Folders and resources available on the web server.",
      new_folder: "New folder",
      breadcrumb_label: "Folder path",
      name: "Name",
      size: "Size",
      modified: "Modified",
      actions: "Actions",
      loading_files: "Loading files…",
      cron_subtitle: "Runs HTTP requests on a cron schedule using the SNTP-synchronised clock.",
      scheduler_clock: "Scheduler clock",
      waiting_sync: "Waiting for synchronisation…",
      schedule_form_hint: "Define a request and how often it runs.",
      name_placeholder: "Example: read-sensor",
      url_placeholder: "https://example.com/api/data",
      method: "Method",
      cron_expression: "Cron expression",
      cron_help: "minute · hour · day of month · month · day of week",
      request_body: "Request body",
      http_headers: "HTTP headers",
      json_object_optional: "JSON object (optional)",
      enable_now: "Enable immediately",
      cancel_edit: "Cancel edit",
      configured_tasks: "Configured tasks",
      configured_tasks_hint: "Stored persistently in NVS.",
      loading_tasks: "Loading tasks…",
      settings_subtitle: "Modules, administrative access and device preferences.",
      modules: "Modules",
      modules_hint: "Enable or disable the panel sections. The state is stored in NVS.",
      loading_modules: "Loading modules…",
      installed_modules: "Additional modules",
      installed_modules_hint: "Packages that extend the panel without recompiling the firmware. They are installed here and can be removed when you no longer need them. The IP cameras and Bluetooth sections are part of the panel.",
      install_module: "Install a module",
      install_module_hint: "The package must be a ZIP with a module.json manifest. The listed hosts are added to the ones allowed by the manifest.",
      module_package: "Package",
      allowed_hosts: "Allowed HTTP hosts",
      allowed_hosts_hint: "Optional: they are added to the ones declared by the manifest.",
      install: "Install",
      installing_module: "Installing the module…",
      install_module_failed: "The module could not be installed",
      install_module_no_manifest: "The package does not contain a module.json manifest",
      install_module_invalid_id: "The module identifier is not valid",
      install_module_reserved_id:
        "That identifier is a panel section and cannot be installed as a package",
      install_module_already: "The module is already installed",
      install_module_success: "Module “{label}” installed",
      uninstall_module: "Uninstall",
      uninstall_module_confirm: "The package and the data of “{label}” will be deleted. Continue?",
      uninstall_module_success: "Module “{label}” uninstalled",
      uninstall_module_failed: "The module could not be uninstalled",
      open_module: "Open",
      module_version: "version {version}",
      module_permissions: "Permissions: {permissions}",
      module_no_permissions: "no permissions",
      perm_storage: "storage",
      perm_http: "network",
      perm_metrics: "metrics",
      perm_schedule: "scheduler",
      perm_log: "log",
      perm_bluetooth: "bluetooth",
      perm_camera: "cameras",
      installed_modules_empty: "No additional modules.",
      module_frame_reload: "Reload",
      module_load_failed: "The module could not be loaded",
      admin_access: "Administrative access",
      admin_access_before: "It is required when",
      admin_access_after: "is configured in the firmware.",
      admin_token: "Administration token",
      token_placeholder: "Enter the token if required",
      save_token: "Save token",
      token_not_required: "This firmware does not require an administration token.",
      token_session_before: "It is kept only in",
      token_session_after: "of this tab.",
      tunnel_title: "Remote tunnel",
      tunnel_hint: "Publishes the panel outside the local network through a reverse SSH tunnel.",
      tunnel_state_disabled: "Disabled",
      tunnel_state_starting: "Connecting",
      tunnel_state_connected: "Connected",
      tunnel_state_reconnecting: "Reconnecting",
      tunnel_state_stopped: "Stopped",
      tunnel_detail_disabled: "The tunnel is configured when the firmware is compiled and is not active.",
      tunnel_detail_starting: "Establishing the SSH session with the remote server.",
      tunnel_detail_connected: "The panel is published and accepts incoming connections.",
      tunnel_detail_reconnecting: "The session was interrupted. The device retries automatically.",
      tunnel_detail_stopped: "The tunnel service is stopped.",
      tunnel_security_note_required: "The public URL requires the tunnel's basic credentials and, in addition, the panel's administration token.",
      tunnel_security_note_no_token: "The public URL only requires the tunnel's basic credentials: this firmware does not ask for an administration token.",
      tunnel_security_note_disabled: "The tunnel is disabled in this firmware: there is no public URL.",
      tunnel_attempts: "{count} attempts",
      copy_url: "Copy URL",
      open_url: "Open",
      toast_url_copied: "The URL was copied to the clipboard",
      toast_copy_failed: "The URL could not be copied",
      toast_tunnel_load_failed: "The tunnel status could not be retrieved",
      task_scheduler: "Task scheduler",
      task_scheduler_hint: "Time zone used to interpret the cron expressions.",
      utc_offset: "Offset from UTC (hours)",
      examples: "Examples",
      save_offset: "Save offset",
      sntp_note_before: "The base time is synchronised via SNTP with",
      sntp_note_after: ".",
      language: "Language",
      language_hint: "Language of the panel interface.",
      language_field: "Interface language",
      language_es: "Español",
      language_en: "English",
      language_pt: "Português",
      language_saved: "The interface language was updated",
      language_save_failed: "The language could not be saved",
      theme_light: "Use light theme",
      theme_dark: "Use dark theme",
      request_failed: "The request failed ({status})",
      incomplete_response: "The device cut the response; try again",
      token_required: "Enter the access token in Settings",
      no_address: "No address",
      active_for: "Up {uptime}",
      device_available: "ESP32 available",
      device_unavailable: "ESP32 not connected",
      ram_free_of: "{free} free of {total}",
      free_memory: "Free memory",
      memory_released: "{released} released. {free} free now.",
      memory_release_small: "The firmware only returned {released}: the ESP32 heap does not shrink. Restart the device to reclaim it all.",
      memory_release_failed: "The memory could not be released",
      restart_device: "Restart device",
      restart_confirm_title: "Restart the device?",
      restart_confirm_text: "The panel will be unavailable for a few seconds. Queued tasks are lost.",
      restart_confirm_button: "Restart",
      restarting: "The device is restarting…",
      restart_failed: "The device could not be restarted",
      storage_in_littlefs: "{total} in LittleFS",
      freertos_tasks: "{count} FreeRTOS tasks running",
      root: "Root",
      go_to_root: "Go to the site root",
      files_count_one: "{count} item",
      files_count_many: "{count} items",
      site_root: "the site root",
      folder_empty: "This folder is empty.",
      no_files_published: "No files published yet.",
      system: "System",
      protected_folder: "This folder belongs to the system website and cannot be deleted",
      protected_file: "This file belongs to the system website and cannot be deleted",
      delete_file_title: "Delete {name}",
      task_fallback_name: "Task {id}",
      schedule_active: "Active",
      schedule_paused: "Paused",
      queued: "Queued",
      next_run: "Next",
      last_run: "Last",
      result: "Result",
      no_response: "No response",
      not_run_yet: "Not run yet",
      edit: "Edit",
      run: "Run",
      pause: "Pause",
      activate: "Enable",
      delete: "Delete",
      tasks_count_one: "{count} task",
      tasks_count_many: "{count} tasks",
      sntp_active: "SNTP active · {timezone}",
      syncing_sntp: "Synchronising via SNTP",
      no_tasks: "No scheduled tasks yet.",
      schedule_new: "New task",
      schedule_create: "Create task",
      schedule_save: "Save changes",
      schedule_edit: "Edit task {id}",
      headers_invalid_json: "The HTTP headers must be a valid JSON object",
      headers_not_object: "The HTTP headers must be a JSON object",
      toast_task_updated: "The task was updated",
      toast_task_created: "The task was created",
      toast_task_save_failed: "The task could not be saved",
      toast_task_queued: "The task was queued for execution",
      toast_task_run_failed: "The task could not be executed",
      toast_task_enabled: "The task was enabled",
      toast_task_paused: "The task was paused",
      toast_task_toggle_failed: "The task state could not be changed",
      toast_task_deleted: "The task was deleted",
      toast_task_delete_failed: "The task could not be deleted",
      confirm_delete_task: "Delete the task “{name}”?",
      no_modules: "No modules available.",
      module_active: "Enabled",
      module_inactive: "Disabled",
      module_toggle_aria: "Enable or disable {label}",
      toast_module_enabled: "The module {label} was enabled",
      module_disabled: "The module is disabled",
      toast_module_disabled: "The module {label} was disabled",
      toast_module_toggle_failed: "The module state could not be changed",
      toast_module_load_failed: "The module could not be loaded",
      file_too_large: "The file exceeds the local limit: {name}",
      file_published: "{name} was published successfully",
      upload_failed: "{name} could not be uploaded",
      new_folder_prompt: "Name of the new folder:",
      folder_name_empty: "The folder name cannot be empty",
      folder_created: "The folder “{name}” was created",
      folder_create_failed: "The folder could not be created",
      confirm_delete_folder: "Delete the folder “{name}” and all of its contents?",
      confirm_delete_file: "Delete “{name}” from LittleFS?",
      file_deleted: "{name} was deleted",
      file_delete_failed: "{name} could not be deleted",
      download_file_title: "Download {name}",
      file_downloaded: "{name} was downloaded",
      file_download_failed: "{name} could not be downloaded",
      token_saved: "Token saved in this tab",
      token_removed: "Token removed",
      panel_update_failed: "The panel could not be updated",
      modules_read_failed: "The modules could not be read",
      offset_invalid: "The offset must be between -12 and 14 hours",
      offset_saved: "The time zone offset was saved",
      offset_save_failed: "The time zone offset could not be saved",
      folder_open_failed: "The folder could not be opened",
      tasks_load_failed: "The tasks could not be loaded",
      modules_load_failed: "The modules could not be loaded",
      modules_status_failed: "The module state could not be queried",
      connection_error: "Connection error",
      contact_failed: "The ESP32 could not be contacted",
      no_response_short: "No response",
      nav_terminal: "Terminal",
      terminal_subtitle: "Basic device commands. There is no shell behind it: only a closed list of commands.",
      terminal_clear: "Clear",
      terminal_run: "Run",
      terminal_reference_title: "Available commands",
      terminal_reference_hint: "The device help is in Spanish; these descriptions follow the interface language.",
      terminal_request_failed: "The command could not be executed",
      cmd_help: "Shows this list of commands",
      cmd_echo: "Repeats the given text",
      cmd_clear: "Clears the terminal screen",
      cmd_uptime: "Device uptime",
      cmd_memory: "Heap and PSRAM usage",
      cmd_disk: "LittleFS filesystem usage",
      cmd_system: "Summary of the chip, the CPU and the flash",
      cmd_tasks: "Number of active FreeRTOS tasks",
      cmd_partitions: "Flash partition map",
      cmd_ls: "Lists the content of a folder",
      cmd_cat: "Prints the content of a file",
      cmd_mkdir: "Creates a folder",
      cmd_rm: "Deletes a file or a folder",
      cmd_modules: "State of the panel modules",
      cmd_schedules: "Configured scheduled tasks",
      cmd_timezone: "Scheduler time zone offset",
      cmd_locale: "Interface language",
      cmd_date: "Device date and time",
      cmd_version: "Firmware version",
      nav_records: "Records",
      nav_cameras: "IP cameras",
      nav_bluetooth: "Bluetooth",
      cameras_subtitle: "Cameras on the network: snapshots, RTSP and ONVIF.",
      bluetooth_subtitle: "Link with the phone over Bluetooth Low Energy.",
      records_subtitle: "Create, edit and delete records stored in the device SQLite database.",
      record_new_title: "New record",
      record_form_hint: "The fields are stored in the device memory.",
      record_name: "Name",
      record_name_placeholder: "Example: outdoor sensor",
      record_category: "Category",
      record_category_placeholder: "Sensors",
      record_quantity: "Quantity",
      record_notes: "Notes",
      record_notes_placeholder: "Optional comment",
      record_save: "Save record",
      record_save_changes: "Save changes",
      record_edit_title: "Editing record {id}",
      record_delete_title: "Delete record {name}",
      record_quantity_value: "{quantity} units",
      record_created: "Created",
      record_updated: "Updated",
      records_stored: "Stored records",
      records_stored_hint: "They are stored persistently on the device.",
      records_empty: "There are no records yet. Create the first one with the form.",
      records_count_one: "{count} record",
      records_count_many: "{count} records",
      records_load_failed: "The records could not be loaded",
      confirm_delete_record: "Record “{name}” will be deleted. This action cannot be undone.",
      confirm_delete_record_title: "Delete record",
      toast_record_created: "The record was created",
      toast_record_updated: "The record was updated",
      toast_record_save_failed: "The record could not be saved",
      toast_record_deleted: "The record was deleted",
      toast_record_delete_failed: "The record could not be deleted",
      appearance: "Appearance",
      appearance_hint: "Panel theme and accent colour.",
      appearance_theme: "Theme",
      appearance_accent: "Accent colour",
      theme_option_light: "Light",
      theme_option_dark: "Dark",
      accent_cyan: "Blue",
      accent_emerald: "Green",
      accent_violet: "Violet",
      accent_amber: "Amber",
      accent_rose: "Rose",
      dialog_confirm: "Accept",
      dialog_cancel: "Cancel",
      dialog_delete: "Delete",
      dialog_create: "Create",
      dialog_invalid_value: "Enter a value.",
      new_folder_placeholder: "my folder",
      confirm_delete_file_title: "Delete file",
      confirm_delete_folder_title: "Delete folder",
      confirm_delete_task_title: "Delete task",
      records_views: "Record views",
      records_tab_general: "Records",
      records_tab_tables: "Custom tables",
      custom_tables: "Custom tables",
      custom_tables_hint: "Create tables with the fields you need and store rows in them.",
      custom_tables_empty: "There are no custom tables yet. Create one with “New table”.",
      custom_tables_load_failed: "The custom tables could not be loaded",
      custom_table_create: "New table",
      custom_table_new_title: "New table",
      custom_table_edit_title: "Editing the table {name}",
      custom_table_editor_hint: "Each field is stored with its name and type.",
      custom_table_name: "Name",
      custom_table_name_placeholder: "Example: inventory",
      custom_table_name_required: "Enter the table name.",
      custom_table_description: "Description",
      custom_table_description_placeholder: "Optional",
      custom_table_fields: "Fields",
      custom_table_fields_required: "Add at least one field to the table.",
      custom_table_fields_limit: "A table accepts up to 8 fields.",
      custom_table_add_field: "Add field",
      custom_table_save: "Save table",
      custom_table_open: "Open",
      custom_table_fields_count: "{count} fields",
      custom_table_rows_count: "{count} rows",
      custom_table_delete_title: "Delete the table {name}",
      confirm_delete_custom_table: "The table “{name}” and all its rows will be deleted. This action cannot be undone.",
      custom_rows_title: "Rows",
      custom_rows_hint: "Rows stored in the selected table.",
      custom_rows_of: "Rows of {name}",
      custom_rows_empty: "The table has no rows yet. Add the first one with “Add row”.",
      custom_rows_load_failed: "The rows could not be loaded",
      custom_rows_previous: "Previous",
      custom_rows_next: "Next",
      custom_rows_page_info: "Rows {first}-{last} of {total}",
      custom_row_add: "Add row",
      custom_row_new_title: "New row",
      custom_row_edit_title: "Editing row {id}",
      custom_row_form_hint: "Fill in the fields of the table.",
      custom_row_save: "Save row",
      custom_row_delete_title: "Delete row {id}",
      confirm_delete_custom_row: "Row {id} will be deleted. This action cannot be undone.",
      custom_value_true: "Yes",
      custom_value_false: "No",
      custom_field_name: "Field name",
      custom_field_name_placeholder: "Field name",
      custom_field_type: "Field type",
      custom_field_type_text: "Text",
      custom_field_type_number: "Number",
      custom_field_type_boolean: "Yes or no",
      custom_field_type_date: "Date",
      custom_field_required: "Required",
      custom_field_remove: "Remove the field",
      toast_custom_table_created: "The table was created",
      toast_custom_table_updated: "The table was updated",
      toast_custom_table_save_failed: "The table could not be saved",
      toast_custom_table_deleted: "The table was deleted",
      toast_custom_table_delete_failed: "The table could not be deleted",
      toast_custom_row_created: "The row was saved",
      toast_custom_row_updated: "The row was updated",
      toast_custom_row_save_failed: "The row could not be saved",
      toast_custom_row_deleted: "The row was deleted",
      toast_custom_row_delete_failed: "The row could not be deleted",
      backup_title: "Backup",
      backup_hint: "Download the database from the device or restore a previous copy.",
      backup_download: "Download backup",
      backup_restore: "Restore backup",
      backup_info: "The database takes up {size} and {free} are left in its partition.",
      backup_downloaded: "The backup {name} was downloaded",
      backup_download_failed: "The backup could not be downloaded",
      backup_restored: "The backup was restored",
      backup_restore_failed: "The backup could not be restored",
      backup_restore_title: "Restore the backup",
      backup_restore_confirm:
        "All the data in the database will be replaced with the data in “{name}”. This action cannot be undone.",
      cameras_subtitle:
        "The ESP32 does not decode video: it discovers ONVIF cameras, reads their profiles, saves snapshots and probes RTSP streams.",
      cameras_badge_ready: "Ready",
      cameras_badge_searching: "Searching…",
      cameras_badge_error: "Error",
      cameras_discover_title: "Discover ONVIF cameras",
      cameras_discover_hint:
        "The search uses WS-Discovery (multicast): only the cameras that answer on the local network are listed.",
      cameras_discover_action: "Search the network",
      cameras_add_title: "Add a camera",
      cameras_add_hint: "The ESP32 only downloads snapshots from the allowed hosts.",
      cameras_add_action: "Add",
      cameras_field_type: "Type",
      cameras_field_name: "Name",
      cameras_field_url: "Address",
      cameras_field_user: "User (optional)",
      cameras_field_password: "Password (optional)",
      cameras_field_hosts: "Hosts allowed for the proxy",
      cameras_name_placeholder: "Living room",
      cameras_url_placeholder: "http://192.168.0.20/snapshot.jpg",
      cameras_hosts_placeholder: "192.168.0.20, camera.local",
      cameras_type_http: "HTTP (image or MJPEG)",
      cameras_type_onvif: "ONVIF",
      cameras_type_rtsp: "RTSP",
      cameras_list_title: "Cameras",
      cameras_list_hint: "ONVIF profiles, snapshots and RTSP probe of every camera.",
      cameras_empty: "No cameras have been configured yet. Add one with the form above.",
      cameras_devices_empty: "No ONVIF camera answered.",
      cameras_device_name: "ONVIF camera",
      cameras_device_add: "Add",
      cameras_no_image: "No image",
      cameras_image_alt: "Camera snapshot",
      cameras_image_error: "The image could not be loaded",
      cameras_status_discovering: "Looking for ONVIF cameras on the network…",
      cameras_status_found: "{count} ONVIF cameras found.",
      cameras_status_none: "No ONVIF camera was found.",
      cameras_status_added: "Camera “{name}” added.",
      cameras_status_added_no_image: "Camera “{name}” added, but the snapshot could not be captured.",
      cameras_status_removed: "Camera “{name}” removed.",
      cameras_status_live: "Live view of {name}.",
      cameras_status_capturing: "Capturing {name}…",
      cameras_status_snapshot_saved: "Snapshot saved ({path}).",
      cameras_status_snapshot_unavailable: "The camera does not deliver snapshots; a stream frame of {name} is shown instead.",
      cameras_status_profiles: "Reading the profiles of {name}…",
      cameras_status_profiles_count: "{count} profiles in {name}.",
      cameras_status_no_video: "The camera {name} has no video profiles.",
      cameras_status_stream: "Reading the stream of {name}…",
      cameras_status_stream_uri: "RTSP stream: {uri}",
      cameras_status_probe: "Probing {name}…",
      cameras_status_probe_done: "RTSP probe finished: {codec}.",
      cameras_error_url_required: "Type the camera address",
      cameras_error_http_scheme: "The address must start with http:// or https://",
      cameras_error_rtsp_scheme: "The RTSP address must start with rtsp://",
      cameras_error_invalid_url: "The camera address is not valid",
      cameras_error_http_auth:
        "The camera asks for HTTP authentication that the panel does not support. Configure the camera to use WS-Security.",
      cameras_error_status: "The camera answered {status} to {action}",
      cameras_error_empty_response: "The camera returned an empty response",
      cameras_error_fault: "The camera returned an error: {reason}",
      cameras_error_no_media: "The camera does not expose the ONVIF media service",
      cameras_error_no_ptz: "The camera does not expose the ONVIF PTZ service",
      cameras_error_no_snapshot_uri: "The camera did not return the snapshot URL",
      cameras_error_no_stream_uri: "The camera did not return the stream URL",
      cameras_error_snapshot_status: "The camera answered {status} when asking for the snapshot",
      cameras_error_snapshot_path: "The ESP32 did not return the snapshot path",
      cameras_error_snapshot_empty: "The camera returned an empty image",
      cameras_snapshot_failed: "The image could not be captured",
      cameras_profiles_failed: "The profiles could not be read",
      cameras_stream_failed: "The stream could not be read",
      cameras_probe_failed: "The stream could not be probed",
      cameras_remove_failed: "The camera could not be removed",
      cameras_discover_failed: "ONVIF cameras could not be searched",
      cameras_save_failed: "The camera could not be saved",
      cameras_load_failed: "The camera list could not be read",
      cameras_profiles_title: "ONVIF profiles",
      cameras_profiles_action: "Profiles",
      cameras_snapshot_action: "Snapshot",
      cameras_stream_action: "RTSP",
      cameras_rtsp_action: "RTSP probe",
      cameras_rtsp_title: "RTSP probe",
      cameras_live_action: "Live view",
      cameras_capture_action: "Capture",
      cameras_preview_action: "Preview",
      cameras_live_action: "Watch live",
      cameras_live_stop: "Stop the live view",
      cameras_status_live_waiting: "Connecting to the live view of {name}…",
      cameras_status_live: "Live view of {name} running.",
      cameras_status_live_stopped: "Live view of {name} stopped.",
      cameras_error_live_unsupported: "This browser does not support the live view (Media Source Extensions).",
      cameras_error_live_failed: "The live view could not be opened.",
      cameras_error_live_no_video: "The camera is not delivering live video.",
      cameras_status_preview: "Capturing a frame from {name}…",
      cameras_status_preview_done: "Preview of {name} is ready ({size}).",
      cameras_status_preview_snapshot: "This browser cannot decode the video; a snapshot of {name} is shown instead.",
      cameras_error_preview_failed: "The frame could not be captured",
      cameras_error_preview_decode: "The browser cannot decode the H.264 frame",
      cameras_preview_unsupported: "This browser does not support the H.264 preview",
      cameras_preview_insecure: "The H.264 preview needs HTTPS: open it through the tunnel or from localhost.",
      cameras_remove_action: "Remove",
      cameras_ptz_action: "PTZ",
      cameras_ptz_title: "Move the camera",
      cameras_ptz_zoom_in: "Zoom +",
      cameras_ptz_zoom_out: "Zoom −",
      cameras_ptz_failed: "The camera could not be moved",
      cameras_info_codec: "Codec",
      cameras_info_format: "Format",
      cameras_info_resolution: "Resolution",
      cameras_info_fps: "Frames",
      cameras_info_transport: "Transport",
      cameras_info_server: "Server",
      cameras_info_methods: "Methods",
      cameras_info_control: "Control",
      bluetooth_subtitle:
        "The ESP32 is advertised as a BLE peripheral: link your phone here, send it files and play media with the system controls.",
      bluetooth_badge_idle: "Not linked",
      bluetooth_badge_busy: "Connecting…",
      bluetooth_badge_connected: "Connected",
      bluetooth_badge_error: "Error",
      bluetooth_link_title: "Link with the ESP32",
      bluetooth_link_hint:
        "Web Bluetooth needs a secure page: open the panel from the HTTPS tunnel or from localhost.",
      bluetooth_refresh: "Refresh status",
      bluetooth_connect: "Connect",
      bluetooth_disconnect: "Disconnect",
      bluetooth_fact_device: "Device",
      bluetooth_fact_service: "Service",
      bluetooth_fact_chunk: "Maximum chunk",
      bluetooth_state_title: "Device status",
      bluetooth_state_service: "BLE service",
      bluetooth_state_advertising: "Advertising",
      bluetooth_state_connected: "Connected",
      bluetooth_state_name: "Name",
      bluetooth_state_files: "Files received",
      bluetooth_state_bytes: "Bytes received",
      bluetooth_send_title: "Send files to the ESP32",
      bluetooth_send_hint:
        "The files are copied over Bluetooth and saved in the private storage of the section. The limit is 256 KiB per file.",
      bluetooth_send_action: "Choose files",
      bluetooth_received_title: "Files received by the ESP32",
      bluetooth_received_empty: "There are no files on the device yet. The ones you send will appear here.",
      bluetooth_player_title: "Player",
      bluetooth_add_local: "Add music from the phone",
      bluetooth_previous_title: "Previous",
      bluetooth_play_title: "Play",
      bluetooth_next_title: "Next",
      bluetooth_yes: "Yes",
      bluetooth_no: "No",
      bluetooth_requires_secure:
        "Web Bluetooth needs a secure page. Open the panel from the HTTPS tunnel or from localhost: the browser does not allow it from a local network address.",
      bluetooth_requires_unsupported:
        "This browser does not support Web Bluetooth. Use Chrome on Android (or Edge) on a secure page.",
      bluetooth_requires_no_adapter:
        "The browser says that no Bluetooth adapter is available on this device.",
      bluetooth_status_searching: "Looking for the ESP32…",
      bluetooth_status_linked: "Linked with {name}.",
      bluetooth_status_closed: "Link closed.",
      bluetooth_status_failed: "The status could not be read",
      bluetooth_status_sending: "Sending {name}…",
      bluetooth_status_sent: "“{name}” sent.",
      bluetooth_status_send_failed: "“{name}” could not be sent: {error}",
      bluetooth_status_downloading: "Downloading {name} from the ESP32…",
      bluetooth_status_downloaded: "“{name}” downloaded to the phone.",
      bluetooth_status_playing: "Playing {name}.",
      bluetooth_status_local_added: "{count} file(s) added to the list.",
      bluetooth_transfer_done: "{size} sent",
      bluetooth_play_action: "Play",
      bluetooth_download_action: "Download",
      bluetooth_file_name: "file",
      bluetooth_source_ble: "ESP32",
      bluetooth_source_local: "Phone",
      bluetooth_media_ble: "Sent to the ESP32 over Bluetooth",
      bluetooth_media_local: "File from the phone",
      bluetooth_error_connect: "The ESP32 could not be linked",
      bluetooth_error_connect_first: "Link the ESP32 before sending files.",
      bluetooth_error_not_selected: "No device was selected.",
      bluetooth_error_device: "The device does not expose the expected service",
      bluetooth_error_command: "The device rejected the command",
      bluetooth_error_timeout: "The device did not answer in time",
      bluetooth_error_no_link: "There is no Bluetooth link",
      bluetooth_error_limit: "The file exceeds the {limit} limit",
      bluetooth_error_play: "The file could not be played",
      bluetooth_error_download: "The file could not be downloaded",
      bluetooth_error_unavailable: "The file is not available.",
      bluetooth_error_playback: "The browser did not let the playback start.",
      brand_name: "{site}"
    },
    pt: {
      page_title: "{site} · Painel local",
      meta_description: "Painel local para supervisionar e administrar um ESP32 com ESP-IDF e LittleFS.",
      skip_to_content: "Ir para o conteúdo",
      nav_main: "Navegação principal",
      nav_sections: "Secções do painel",
      nav_label: "Navegação",
      nav_overview: "Resumo",
      nav_files: "Ficheiros",
      nav_schedules: "Tarefas agendadas",
      nav_settings: "Configuração",
      brand_label: "{site}, ir para o resumo",
      brand_tagline: "Administração local",
      collapse_sidebar: "Recolher menu lateral",
      close_sidebar: "Fechar menu lateral",
      open_sidebar: "Abrir menu lateral",
      close_menu: "Fechar menu",
      checking_device: "A verificar o dispositivo…",
      offline: "Sem ligação",
      cpu: "Processador",
      cpu_average: "Carga média da CPU",
      ram: "Memória RAM",
      waiting_metrics: "À espera de métricas",
      space_used: "Espaço utilizado",
      activity: "Atividade",
      waiting_freertos: "À espera do FreeRTOS",
      model: "modelo",
      overview_subtitle: "Desempenho e estado do dispositivo em tempo real.",
      files_title: "Ficheiros web",
      files_subtitle: "Publica e organiza os recursos servidos pelo ESP32.",
      refresh: "Atualizar",
      publish_files: "Publicar ficheiros",
      publish_files_hint: "Qualquer tipo de ficheiro.",
      drop_files: "Arraste os ficheiros aqui",
      drop_files_hint: "ou selecione um ou vários no seu computador",
      upload_to: "É publicado em",
      upload_with_temp: "usando um ficheiro temporário.",
      published_content: "Conteúdo publicado",
      published_content_hint: "Pastas e recursos disponíveis no servidor web.",
      new_folder: "Nova pasta",
      breadcrumb_label: "Caminho das pastas",
      name: "Nome",
      size: "Tamanho",
      modified: "Modificado",
      actions: "Ações",
      loading_files: "A carregar ficheiros…",
      cron_subtitle: "Executa pedidos HTTP com uma expressão cron usando o relógio sincronizado por SNTP.",
      scheduler_clock: "Relógio do agendador",
      waiting_sync: "À espera da sincronização…",
      schedule_form_hint: "Defina um pedido e a sua periodicidade.",
      name_placeholder: "Exemplo: consultar-sensor",
      url_placeholder: "https://exemplo.com/api/dados",
      method: "Método",
      cron_expression: "Expressão cron",
      cron_help: "minuto · hora · dia do mês · mês · dia da semana",
      request_body: "Corpo do pedido",
      http_headers: "Cabeçalhos HTTP",
      json_object_optional: "Objeto JSON (opcional)",
      enable_now: "Ativar imediatamente",
      cancel_edit: "Cancelar edição",
      configured_tasks: "Tarefas configuradas",
      configured_tasks_hint: "Guardadas de forma persistente na NVS.",
      loading_tasks: "A carregar tarefas…",
      settings_subtitle: "Módulos, acesso administrativo e preferências do dispositivo.",
      modules: "Módulos",
      modules_hint: "Ative ou desative as secções do painel. O estado é guardado na NVS.",
      loading_modules: "A carregar módulos…",
      installed_modules: "Módulos adicionais",
      installed_modules_hint: "Pacotes que ampliam o painel sem recompilar o firmware. Instalam-se aqui e podem ser removidos quando já não forem necessários. As secções Câmaras IP e Bluetooth fazem parte do painel.",
      install_module: "Instalar um módulo",
      install_module_hint: "O pacote tem de ser um ZIP com o manifesto module.json. Os hosts indicados são acrescentados aos permitidos pelo manifesto.",
      module_package: "Pacote",
      allowed_hosts: "Hosts HTTP permitidos",
      allowed_hosts_hint: "Opcional: são acrescentados aos declarados pelo manifesto.",
      install: "Instalar",
      installing_module: "A instalar o módulo…",
      install_module_failed: "Não foi possível instalar o módulo",
      install_module_no_manifest: "O pacote não contém um manifesto module.json",
      install_module_invalid_id: "O identificador do módulo não é válido",
      install_module_reserved_id:
        "Esse identificador é uma secção do painel e não pode ser instalado como pacote",
      install_module_already: "O módulo já está instalado",
      install_module_success: "Módulo «{label}» instalado",
      uninstall_module: "Desinstalar",
      uninstall_module_confirm: "O pacote e os dados de «{label}» serão apagados. Continuar?",
      uninstall_module_success: "Módulo «{label}» desinstalado",
      uninstall_module_failed: "Não foi possível desinstalar o módulo",
      open_module: "Abrir",
      module_version: "versão {version}",
      module_permissions: "Permissões: {permissions}",
      module_no_permissions: "sem permissões",
      perm_storage: "armazenamento",
      perm_http: "rede",
      perm_metrics: "métricas",
      perm_schedule: "programador",
      perm_log: "registo",
      perm_bluetooth: "bluetooth",
      perm_camera: "câmaras",
      installed_modules_empty: "Não há módulos adicionais.",
      module_frame_reload: "Recarregar",
      module_load_failed: "Não foi possível carregar o módulo",
      admin_access: "Acesso administrativo",
      admin_access_before: "É exigido quando",
      admin_access_after: "está configurado no firmware.",
      admin_token: "Token de administração",
      token_placeholder: "Introduza o token se for necessário",
      save_token: "Guardar token",
      token_not_required: "Este firmware não exige um token de administração.",
      token_session_before: "É guardado apenas no",
      token_session_after: "deste separador.",
      tunnel_title: "Túnel remoto",
      tunnel_hint: "Publica o painel fora da rede local através de um túnel inverso SSH.",
      tunnel_state_disabled: "Desativado",
      tunnel_state_starting: "A ligar",
      tunnel_state_connected: "Ligado",
      tunnel_state_reconnecting: "A religar",
      tunnel_state_stopped: "Parado",
      tunnel_detail_disabled: "O túnel é configurado na compilação do firmware e não está ativo.",
      tunnel_detail_starting: "A estabelecer a sessão SSH com o servidor remoto.",
      tunnel_detail_connected: "O painel está publicado e aceita ligações entrantes.",
      tunnel_detail_reconnecting: "A sessão foi interrompida. O dispositivo tenta novamente automaticamente.",
      tunnel_detail_stopped: "O serviço do túnel está parado.",
      tunnel_security_note_required: "O URL público exige as credenciais básicas do túnel e, além disso, o token de administração do painel.",
      tunnel_security_note_no_token: "O URL público exige apenas as credenciais básicas do túnel: este firmware não pede um token de administração.",
      tunnel_security_note_disabled: "O túnel está desativado neste firmware: não há URL público.",
      tunnel_attempts: "{count} tentativas",
      copy_url: "Copiar URL",
      open_url: "Abrir",
      toast_url_copied: "O URL foi copiado para a área de transferência",
      toast_copy_failed: "Não foi possível copiar o URL",
      toast_tunnel_load_failed: "Não foi possível consultar o estado do túnel",
      task_scheduler: "Agendador de tarefas",
      task_scheduler_hint: "Fuso horário usado para interpretar as expressões cron.",
      utc_offset: "Desvio em relação ao UTC (horas)",
      examples: "Exemplos",
      save_offset: "Guardar desvio",
      sntp_note_before: "A hora base é sincronizada por SNTP com",
      sntp_note_after: ".",
      language: "Idioma",
      language_hint: "Idioma da interface do painel.",
      language_field: "Idioma da interface",
      language_es: "Español",
      language_en: "English",
      language_pt: "Português",
      language_saved: "O idioma da interface foi atualizado",
      language_save_failed: "Não foi possível guardar o idioma",
      theme_light: "Usar tema claro",
      theme_dark: "Usar tema escuro",
      request_failed: "O pedido falhou ({status})",
      incomplete_response: "O dispositivo cortou a resposta; tenta de novo",
      token_required: "Introduza o token de acesso em Configuração",
      no_address: "Sem endereço",
      active_for: "Ativo {uptime}",
      device_available: "ESP32 disponível",
      device_unavailable: "ESP32 sem ligação",
      ram_free_of: "{free} livres de {total}",
      free_memory: "Liberar memória",
      memory_released: "Foram liberados {released}. Agora há {free} livres.",
      memory_release_small: "O firmware só devolveu {released}: o heap do ESP32 não encolhe. Reinicie o dispositivo para recuperar tudo.",
      memory_release_failed: "Não foi possível liberar memória",
      restart_device: "Reiniciar dispositivo",
      restart_confirm_title: "Reiniciar o dispositivo?",
      restart_confirm_text: "O painel fica indisponível durante alguns segundos. As tarefas em fila são perdidas.",
      restart_confirm_button: "Reiniciar",
      restarting: "O dispositivo está a reiniciar…",
      restart_failed: "Não foi possível reiniciar o dispositivo",
      storage_in_littlefs: "{total} em LittleFS",
      freertos_tasks: "{count} tarefas FreeRTOS ativas",
      root: "Raiz",
      go_to_root: "Ir para a raiz do site",
      files_count_one: "{count} item",
      files_count_many: "{count} itens",
      site_root: "a raiz do site",
      folder_empty: "Esta pasta está vazia.",
      no_files_published: "Ainda não há ficheiros publicados.",
      system: "Sistema",
      protected_folder: "Esta pasta pertence à web do sistema e não pode ser eliminada",
      protected_file: "Este ficheiro pertence à web do sistema e não pode ser eliminado",
      delete_file_title: "Eliminar {name}",
      task_fallback_name: "Tarefa {id}",
      schedule_active: "Ativa",
      schedule_paused: "Pausada",
      queued: "Em fila",
      next_run: "Próxima",
      last_run: "Última",
      result: "Resultado",
      no_response: "Sem resposta",
      not_run_yet: "Ainda não executada",
      edit: "Editar",
      run: "Executar",
      pause: "Pausar",
      activate: "Ativar",
      delete: "Eliminar",
      tasks_count_one: "{count} tarefa",
      tasks_count_many: "{count} tarefas",
      sntp_active: "SNTP ativo · {timezone}",
      syncing_sntp: "A sincronizar por SNTP",
      no_tasks: "Ainda não há tarefas agendadas.",
      schedule_new: "Nova tarefa",
      schedule_create: "Criar tarefa",
      schedule_save: "Guardar alterações",
      schedule_edit: "Editar tarefa {id}",
      headers_invalid_json: "Os cabeçalhos HTTP devem ser um objeto JSON válido",
      headers_not_object: "Os cabeçalhos HTTP devem ser um objeto JSON",
      toast_task_updated: "A tarefa foi atualizada",
      toast_task_created: "A tarefa foi criada",
      toast_task_save_failed: "Não foi possível guardar a tarefa",
      toast_task_queued: "A tarefa foi colocada em fila para execução",
      toast_task_run_failed: "Não foi possível executar a tarefa",
      toast_task_enabled: "A tarefa foi ativada",
      toast_task_paused: "A tarefa foi pausada",
      toast_task_toggle_failed: "Não foi possível alterar o estado da tarefa",
      toast_task_deleted: "A tarefa foi eliminada",
      toast_task_delete_failed: "Não foi possível eliminar a tarefa",
      confirm_delete_task: "Eliminar a tarefa “{name}”?",
      no_modules: "Não há módulos disponíveis.",
      module_active: "Ativo",
      module_inactive: "Desativado",
      module_toggle_aria: "Ativar ou desativar {label}",
      toast_module_enabled: "O módulo {label} foi ativado",
      module_disabled: "O módulo está desativado",
      toast_module_disabled: "O módulo {label} foi desativado",
      toast_module_toggle_failed: "Não foi possível alterar o estado do módulo",
      toast_module_load_failed: "Não foi possível carregar o módulo",
      file_too_large: "O ficheiro excede o limite local: {name}",
      file_published: "{name} foi publicado com sucesso",
      upload_failed: "Não foi possível carregar {name}",
      new_folder_prompt: "Nome da nova pasta:",
      folder_name_empty: "O nome da pasta não pode estar vazio",
      folder_created: "A pasta “{name}” foi criada",
      folder_create_failed: "Não foi possível criar a pasta",
      confirm_delete_folder: "Eliminar a pasta “{name}” e todo o seu conteúdo?",
      confirm_delete_file: "Eliminar “{name}” da LittleFS?",
      file_deleted: "{name} foi eliminado",
      file_delete_failed: "Não foi possível eliminar {name}",
      download_file_title: "Transferir {name}",
      file_downloaded: "{name} foi transferido",
      file_download_failed: "Não foi possível transferir {name}",
      token_saved: "Token guardado neste separador",
      token_removed: "Token removido",
      panel_update_failed: "Não foi possível atualizar o painel",
      modules_read_failed: "Não foi possível ler os módulos",
      offset_invalid: "O desvio deve estar entre -12 e 14 horas",
      offset_saved: "O desvio horário foi guardado",
      offset_save_failed: "Não foi possível guardar o desvio horário",
      folder_open_failed: "Não foi possível abrir a pasta",
      tasks_load_failed: "Não foi possível carregar as tarefas",
      modules_load_failed: "Não foi possível carregar os módulos",
      modules_status_failed: "Não foi possível consultar o estado dos módulos",
      connection_error: "Erro de ligação",
      contact_failed: "Não foi possível contactar o ESP32",
      no_response_short: "Sem resposta",
      nav_terminal: "Terminal",
      terminal_subtitle: "Comandos básicos do dispositivo. Não há shell por trás: apenas uma lista fechada de comandos.",
      terminal_clear: "Limpar",
      terminal_run: "Executar",
      terminal_reference_title: "Comandos disponíveis",
      terminal_reference_hint: "A ajuda do dispositivo está em espanhol; estas descrições seguem o idioma da interface.",
      terminal_request_failed: "Não foi possível executar o comando",
      cmd_help: "Mostra esta lista de comandos",
      cmd_echo: "Repete o texto indicado",
      cmd_clear: "Limpa o ecrã do terminal",
      cmd_uptime: "Tempo de funcionamento do dispositivo",
      cmd_memory: "Uso da memória heap e da PSRAM",
      cmd_disk: "Uso do sistema de ficheiros LittleFS",
      cmd_system: "Resumo do chip, da CPU e da flash",
      cmd_tasks: "Número de tarefas FreeRTOS ativas",
      cmd_partitions: "Mapa de partições da flash",
      cmd_ls: "Lista o conteúdo de uma pasta",
      cmd_cat: "Mostra o conteúdo de um ficheiro",
      cmd_mkdir: "Cria uma pasta",
      cmd_rm: "Elimina um ficheiro ou uma pasta",
      cmd_modules: "Estado dos módulos do painel",
      cmd_schedules: "Tarefas agendadas configuradas",
      cmd_timezone: "Desvio horário do agendador",
      cmd_locale: "Idioma da interface",
      cmd_date: "Data e hora do dispositivo",
      cmd_version: "Versão do firmware",
      nav_records: "Registos",
      nav_cameras: "Câmaras IP",
      nav_bluetooth: "Bluetooth",
      cameras_subtitle: "Câmaras da rede: instantâneos, RTSP e ONVIF.",
      bluetooth_subtitle: "Ligação com o telemóvel por Bluetooth Low Energy.",
      records_subtitle: "Criação, edição e eliminação de registos guardados na base de dados SQLite do dispositivo.",
      record_new_title: "Novo registo",
      record_form_hint: "Os campos são guardados na memória do dispositivo.",
      record_name: "Nome",
      record_name_placeholder: "Exemplo: sensor exterior",
      record_category: "Categoria",
      record_category_placeholder: "Sensores",
      record_quantity: "Quantidade",
      record_notes: "Notas",
      record_notes_placeholder: "Comentário opcional",
      record_save: "Guardar registo",
      record_save_changes: "Guardar alterações",
      record_edit_title: "A editar o registo {id}",
      record_delete_title: "Eliminar o registo {name}",
      record_quantity_value: "{quantity} un.",
      record_created: "Criado",
      record_updated: "Atualizado",
      records_stored: "Registos guardados",
      records_stored_hint: "São guardados de forma persistente no dispositivo.",
      records_empty: "Ainda não há registos. Cria o primeiro com o formulário.",
      records_count_one: "{count} registo",
      records_count_many: "{count} registos",
      records_load_failed: "Não foi possível carregar os registos",
      confirm_delete_record: "O registo «{name}» será eliminado. Esta ação não pode ser anulada.",
      confirm_delete_record_title: "Eliminar registo",
      toast_record_created: "O registo foi criado",
      toast_record_updated: "O registo foi atualizado",
      toast_record_save_failed: "Não foi possível guardar o registo",
      toast_record_deleted: "O registo foi eliminado",
      toast_record_delete_failed: "Não foi possível eliminar o registo",
      appearance: "Aparência",
      appearance_hint: "Tema e cor de destaque do painel.",
      appearance_theme: "Tema",
      appearance_accent: "Cor de destaque",
      theme_option_light: "Claro",
      theme_option_dark: "Escuro",
      accent_cyan: "Azul",
      accent_emerald: "Verde",
      accent_violet: "Violeta",
      accent_amber: "Âmbar",
      accent_rose: "Rosa",
      dialog_confirm: "Aceitar",
      dialog_cancel: "Cancelar",
      dialog_delete: "Eliminar",
      dialog_create: "Criar",
      dialog_invalid_value: "Escreva um valor.",
      new_folder_placeholder: "minha pasta",
      confirm_delete_file_title: "Eliminar ficheiro",
      confirm_delete_folder_title: "Eliminar pasta",
      confirm_delete_task_title: "Eliminar tarefa",
      records_views: "Vistas de registos",
      records_tab_general: "Registos",
      records_tab_tables: "Tabelas próprias",
      custom_tables: "Tabelas próprias",
      custom_tables_hint: "Cria tabelas com os campos de que precisas e guarda linhas nelas.",
      custom_tables_empty: "Ainda não há tabelas próprias. Cria uma com «Nova tabela».",
      custom_tables_load_failed: "Não foi possível carregar as tabelas próprias",
      custom_table_create: "Nova tabela",
      custom_table_new_title: "Nova tabela",
      custom_table_edit_title: "A editar a tabela {name}",
      custom_table_editor_hint: "Cada campo é guardado com o seu nome e tipo.",
      custom_table_name: "Nome",
      custom_table_name_placeholder: "Exemplo: inventário",
      custom_table_name_required: "Escreva o nome da tabela.",
      custom_table_description: "Descrição",
      custom_table_description_placeholder: "Opcional",
      custom_table_fields: "Campos",
      custom_table_fields_required: "Adicione pelo menos um campo à tabela.",
      custom_table_fields_limit: "A tabela admite até 8 campos.",
      custom_table_add_field: "Adicionar campo",
      custom_table_save: "Guardar tabela",
      custom_table_open: "Abrir",
      custom_table_fields_count: "{count} campos",
      custom_table_rows_count: "{count} linhas",
      custom_table_delete_title: "Eliminar a tabela {name}",
      confirm_delete_custom_table: "A tabela «{name}» e todas as suas linhas serão eliminadas. Esta ação não pode ser anulada.",
      custom_rows_title: "Linhas",
      custom_rows_hint: "Linhas guardadas na tabela selecionada.",
      custom_rows_of: "Linhas de {name}",
      custom_rows_empty: "A tabela ainda não tem linhas. Adiciona a primeira com «Adicionar linha».",
      custom_rows_load_failed: "Não foi possível carregar as linhas",
      custom_rows_previous: "Anteriores",
      custom_rows_next: "Seguintes",
      custom_rows_page_info: "Linhas {first}-{last} de {total}",
      custom_row_add: "Adicionar linha",
      custom_row_new_title: "Nova linha",
      custom_row_edit_title: "A editar a linha {id}",
      custom_row_form_hint: "Preencha os campos da tabela.",
      custom_row_save: "Guardar linha",
      custom_row_delete_title: "Eliminar a linha {id}",
      confirm_delete_custom_row: "A linha {id} será eliminada. Esta ação não pode ser anulada.",
      custom_value_true: "Sim",
      custom_value_false: "Não",
      custom_field_name: "Nome do campo",
      custom_field_name_placeholder: "Nome do campo",
      custom_field_type: "Tipo do campo",
      custom_field_type_text: "Texto",
      custom_field_type_number: "Número",
      custom_field_type_boolean: "Sim ou não",
      custom_field_type_date: "Data",
      custom_field_required: "Obrigatório",
      custom_field_remove: "Remover o campo",
      toast_custom_table_created: "A tabela foi criada",
      toast_custom_table_updated: "A tabela foi atualizada",
      toast_custom_table_save_failed: "Não foi possível guardar a tabela",
      toast_custom_table_deleted: "A tabela foi eliminada",
      toast_custom_table_delete_failed: "Não foi possível eliminar a tabela",
      toast_custom_row_created: "A linha foi guardada",
      toast_custom_row_updated: "A linha foi atualizada",
      toast_custom_row_save_failed: "Não foi possível guardar a linha",
      toast_custom_row_deleted: "A linha foi eliminada",
      toast_custom_row_delete_failed: "Não foi possível eliminar a linha",
      backup_title: "Cópia de segurança",
      backup_hint: "Descarregue a base de dados do dispositivo ou restaure uma cópia anterior.",
      backup_download: "Transferir cópia",
      backup_restore: "Repor cópia",
      backup_info: "A base de dados ocupa {size} e ficam {free} livres na sua partição.",
      backup_downloaded: "A cópia {name} foi transferida",
      backup_download_failed: "Não foi possível transferir a cópia de segurança",
      backup_restored: "A cópia de segurança foi reposta",
      backup_restore_failed: "Não foi possível repor a cópia de segurança",
      backup_restore_title: "Repor a cópia de segurança",
      backup_restore_confirm:
        "Todos os dados da base de dados serão substituídos pelos dados de «{name}». Esta ação não pode ser anulada.",
      cameras_subtitle:
        "O ESP32 não descodifica vídeo: descobre câmaras ONVIF, consulta os seus perfis, guarda instantâneos e sonda streams RTSP.",
      cameras_badge_ready: "Pronto",
      cameras_badge_searching: "A procurar…",
      cameras_badge_error: "Erro",
      cameras_discover_title: "Descobrir câmaras ONVIF",
      cameras_discover_hint:
        "A procura usa WS-Discovery (multicast): só aparecem as câmaras que respondem na rede local.",
      cameras_discover_action: "Procurar na rede",
      cameras_add_title: "Adicionar câmara",
      cameras_add_hint: "O ESP32 só descarrega instantâneos dos anfitriões permitidos.",
      cameras_add_action: "Adicionar",
      cameras_field_type: "Tipo",
      cameras_field_name: "Nome",
      cameras_field_url: "Endereço",
      cameras_field_user: "Utilizador (opcional)",
      cameras_field_password: "Palavra-passe (opcional)",
      cameras_field_hosts: "Anfitriões permitidos para o proxy",
      cameras_name_placeholder: "Sala",
      cameras_url_placeholder: "http://192.168.0.20/snapshot.jpg",
      cameras_hosts_placeholder: "192.168.0.20, camara.local",
      cameras_type_http: "HTTP (imagem ou MJPEG)",
      cameras_type_onvif: "ONVIF",
      cameras_type_rtsp: "RTSP",
      cameras_list_title: "Câmaras",
      cameras_list_hint: "Perfis ONVIF, instantâneos e sonda RTSP de cada câmara.",
      cameras_empty: "Ainda não há câmaras configuradas. Adiciona uma com o formulário acima.",
      cameras_devices_empty: "Nenhuma câmara ONVIF respondeu.",
      cameras_device_name: "Câmara ONVIF",
      cameras_device_add: "Adicionar",
      cameras_no_image: "Sem imagem",
      cameras_image_alt: "Instantâneo da câmara",
      cameras_image_error: "Não foi possível carregar a imagem",
      cameras_status_discovering: "A procurar câmaras ONVIF na rede…",
      cameras_status_found: "Foram encontradas {count} câmaras ONVIF.",
      cameras_status_none: "Não foi encontrada nenhuma câmara ONVIF.",
      cameras_status_added: "Câmara «{name}» adicionada.",
      cameras_status_added_no_image: "Câmara «{name}» adicionada, mas não foi possível capturar o instantâneo.",
      cameras_status_removed: "Câmara «{name}» removida.",
      cameras_status_live: "Vista direta de {name}.",
      cameras_status_capturing: "A capturar {name}…",
      cameras_status_snapshot_saved: "Instantâneo guardado ({path}).",
      cameras_status_snapshot_unavailable: "A câmara não entrega instantâneos; mostra-se um fotograma do stream de {name}.",
      cameras_status_profiles: "A consultar os perfis de {name}…",
      cameras_status_profiles_count: "{count} perfis em {name}.",
      cameras_status_no_video: "A câmara {name} não tem perfis de vídeo.",
      cameras_status_stream: "A consultar o stream de {name}…",
      cameras_status_stream_uri: "Stream RTSP: {uri}",
      cameras_status_probe: "A sondar {name}…",
      cameras_status_probe_done: "Sonda RTSP concluída: {codec}.",
      cameras_error_url_required: "Escreva o endereço da câmara",
      cameras_error_http_scheme: "O endereço tem de começar por http:// ou https://",
      cameras_error_rtsp_scheme: "O endereço RTSP tem de começar por rtsp://",
      cameras_error_invalid_url: "O endereço da câmara não é válido",
      cameras_error_http_auth:
        "A câmara pede autenticação HTTP que o painel não suporta. Configure a câmara para usar WS-Security.",
      cameras_error_status: "A câmara respondeu {status} a {action}",
      cameras_error_empty_response: "A câmara devolveu uma resposta vazia",
      cameras_error_fault: "A câmara devolveu um erro: {reason}",
      cameras_error_no_media: "A câmara não expõe o serviço ONVIF de media",
      cameras_error_no_ptz: "A câmara não expõe o serviço ONVIF de PTZ",
      cameras_error_no_snapshot_uri: "A câmara não devolveu o URL do instantâneo",
      cameras_error_no_stream_uri: "A câmara não devolveu o URL do stream",
      cameras_error_snapshot_status: "A câmara respondeu {status} ao pedir o instantâneo",
      cameras_error_snapshot_path: "O ESP32 não devolveu o caminho do instantâneo",
      cameras_error_snapshot_empty: "A câmara devolveu uma imagem vazia",
      cameras_snapshot_failed: "Não foi possível capturar a imagem",
      cameras_profiles_failed: "Não foi possível ler os perfis",
      cameras_stream_failed: "Não foi possível consultar o stream",
      cameras_probe_failed: "Não foi possível sondar o stream",
      cameras_remove_failed: "Não foi possível remover a câmara",
      cameras_discover_failed: "Não foi possível procurar câmaras ONVIF",
      cameras_save_failed: "Não foi possível guardar a câmara",
      cameras_load_failed: "Não foi possível ler a lista de câmaras",
      cameras_profiles_title: "Perfis ONVIF",
      cameras_profiles_action: "Perfis",
      cameras_snapshot_action: "Instantâneo",
      cameras_stream_action: "RTSP",
      cameras_rtsp_action: "Sonda RTSP",
      cameras_rtsp_title: "Sonda RTSP",
      cameras_live_action: "Ver direto",
      cameras_capture_action: "Capturar",
      cameras_preview_action: "Pré-visualização",
      cameras_live_action: "Ver em direto",
      cameras_live_stop: "Parar o direto",
      cameras_status_live_waiting: "A ligar ao direto de {name}…",
      cameras_status_live: "Direto de {name} em curso.",
      cameras_status_live_stopped: "Direto de {name} parado.",
      cameras_error_live_unsupported: "Este navegador não suporta o direto (Media Source Extensions).",
      cameras_error_live_failed: "Não foi possível abrir o direto.",
      cameras_error_live_no_video: "A câmara não está a entregar vídeo em direto.",
      cameras_status_preview: "A capturar um fotograma de {name}…",
      cameras_status_preview_done: "Pré-visualização de {name} pronta ({size}).",
      cameras_status_preview_snapshot: "Este navegador não consegue descodificar o vídeo; mostra-se um instantâneo de {name}.",
      cameras_error_preview_failed: "Não foi possível capturar o fotograma",
      cameras_error_preview_decode: "O navegador não consegue descodificar o fotograma H.264",
      cameras_preview_unsupported: "Este navegador não suporta a pré-visualização H.264",
      cameras_preview_insecure: "A pré-visualização H.264 precisa de HTTPS: abre-a pelo túnel ou a partir de localhost.",
      cameras_remove_action: "Remover",
      cameras_ptz_action: "PTZ",
      cameras_ptz_title: "Mover a câmara",
      cameras_ptz_zoom_in: "Zoom +",
      cameras_ptz_zoom_out: "Zoom −",
      cameras_ptz_failed: "Não foi possível mover a câmara",
      cameras_info_codec: "Codec",
      cameras_info_format: "Formato",
      cameras_info_resolution: "Resolução",
      cameras_info_fps: "Fotogramas",
      cameras_info_transport: "Transporte",
      cameras_info_server: "Servidor",
      cameras_info_methods: "Métodos",
      cameras_info_control: "Controlo",
      bluetooth_subtitle:
        "O ESP32 é anunciado como periférico BLE: a partir daqui liga-se o telemóvel, enviam-se ficheiros e reproduz-se multimedia com os controlos do sistema.",
      bluetooth_badge_idle: "Sem ligação",
      bluetooth_badge_busy: "A ligar…",
      bluetooth_badge_connected: "Ligado",
      bluetooth_badge_error: "Erro",
      bluetooth_link_title: "Ligação com o ESP32",
      bluetooth_link_hint:
        "O Web Bluetooth precisa de uma página segura: abra o painel pelo túnel HTTPS ou a partir de localhost.",
      bluetooth_refresh: "Atualizar estado",
      bluetooth_connect: "Ligar",
      bluetooth_disconnect: "Desligar",
      bluetooth_fact_device: "Dispositivo",
      bluetooth_fact_service: "Serviço",
      bluetooth_fact_chunk: "Bloco máximo",
      bluetooth_state_title: "Estado do dispositivo",
      bluetooth_state_service: "Serviço BLE",
      bluetooth_state_advertising: "A anunciar",
      bluetooth_state_connected: "Ligado",
      bluetooth_state_name: "Nome",
      bluetooth_state_files: "Ficheiros recebidos",
      bluetooth_state_bytes: "Bytes recebidos",
      bluetooth_send_title: "Enviar ficheiros ao ESP32",
      bluetooth_send_hint:
        "Os ficheiros são copiados por Bluetooth e guardados no armazenamento privado da secção. O limite é de 256 KiB por ficheiro.",
      bluetooth_send_action: "Escolher ficheiros",
      bluetooth_received_title: "Ficheiros recebidos pelo ESP32",
      bluetooth_received_empty: "Ainda não há ficheiros no dispositivo. Os que enviares aparecerão aqui.",
      bluetooth_player_title: "Reprodução",
      bluetooth_add_local: "Adicionar música do telemóvel",
      bluetooth_previous_title: "Anterior",
      bluetooth_play_title: "Reproduzir",
      bluetooth_next_title: "Seguinte",
      bluetooth_yes: "Sim",
      bluetooth_no: "Não",
      bluetooth_requires_secure:
        "O Web Bluetooth precisa de uma página segura. Abra o painel pelo túnel HTTPS ou a partir de localhost: pelo endereço da rede local o navegador não o permite.",
      bluetooth_requires_unsupported:
        "Este navegador não suporta o Web Bluetooth. Use o Chrome no Android (ou o Edge) numa página segura.",
      bluetooth_requires_no_adapter:
        "O navegador diz que não há adaptador Bluetooth disponível neste dispositivo.",
      bluetooth_status_searching: "A procurar o ESP32…",
      bluetooth_status_linked: "Ligado a {name}.",
      bluetooth_status_closed: "Ligação fechada.",
      bluetooth_status_failed: "Não foi possível consultar o estado",
      bluetooth_status_sending: "A enviar {name}…",
      bluetooth_status_sent: "«{name}» enviado.",
      bluetooth_status_send_failed: "Não foi possível enviar «{name}»: {error}",
      bluetooth_status_downloading: "A transferir {name} do ESP32…",
      bluetooth_status_downloaded: "«{name}» transferido para o telemóvel.",
      bluetooth_status_playing: "A reproduzir {name}.",
      bluetooth_status_local_added: "{count} ficheiro(s) adicionados à lista.",
      bluetooth_transfer_done: "{size} enviados",
      bluetooth_play_action: "Reproduzir",
      bluetooth_download_action: "Transferir",
      bluetooth_file_name: "ficheiro",
      bluetooth_source_ble: "ESP32",
      bluetooth_source_local: "Telemóvel",
      bluetooth_media_ble: "Enviado ao ESP32 por Bluetooth",
      bluetooth_media_local: "Ficheiro do telemóvel",
      bluetooth_error_connect: "Não foi possível ligar ao ESP32",
      bluetooth_error_connect_first: "Ligue o ESP32 antes de enviar ficheiros.",
      bluetooth_error_not_selected: "Não foi selecionado nenhum dispositivo.",
      bluetooth_error_device: "O dispositivo não expõe o serviço esperado",
      bluetooth_error_command: "O dispositivo rejeitou a ordem",
      bluetooth_error_timeout: "O dispositivo não respondeu a tempo",
      bluetooth_error_no_link: "Não há ligação Bluetooth",
      bluetooth_error_limit: "O ficheiro excede o limite de {limit}",
      bluetooth_error_play: "Não foi possível reproduzir o ficheiro",
      bluetooth_error_download: "Não foi possível transferir o ficheiro",
      bluetooth_error_unavailable: "O ficheiro não está disponível.",
      bluetooth_error_playback: "O navegador não deixou começar a reprodução.",
      brand_name: "{site}"
    },
  };

  function readStoredLocale() {
    try {
      const stored = localStorage.getItem(LOCALE_STORAGE_KEY);
      return SUPPORTED_LOCALES.includes(stored) ? stored : DEFAULT_LOCALE;
    } catch (_error) {
      return DEFAULT_LOCALE;
    }
  }

  function storeLocale(locale) {
    try {
      localStorage.setItem(LOCALE_STORAGE_KEY, locale);
    } catch (_error) {
      // The selected language still applies when storage is unavailable.
    }
  }

  // Returns the translation of a key for the active language. Missing keys
  // fall back to Spanish and, in the last instance, to the key itself.
  // The name of the site is always available as the {site} placeholder.
  function t(key, params = {}) {
    const active = TRANSLATIONS[state.locale] || {};
    const fallback = TRANSLATIONS[DEFAULT_LOCALE] || {};
    const template = active[key] !== undefined ? active[key] : fallback[key];
    if (template === undefined) return key;
    const values = { site: state.site, ...params };
    return template.replace(/\{(\w+)\}/g, (match, name) => (
      Object.prototype.hasOwnProperty.call(values, name) ? String(values[name]) : match
    ));
  }

  // Picks the singular or plural form of a counter.
  function plural(baseKey, count) {
    const suffix = Number(count) === 1 ? "one" : "many";
    const key = `${baseKey}_${suffix}`;
    const active = TRANSLATIONS[state.locale] || {};
    const fallback = TRANSLATIONS[DEFAULT_LOCALE] || {};
    const known = active[key] !== undefined || fallback[key] !== undefined;
    return known ? t(key, { count }) : t(baseKey, { count });
  }

  function moduleLabel(descriptor) {
    const key = MODULE_LABEL_KEYS[descriptor?.id];
    if (key) return t(key);
    return descriptor?.label || descriptor?.id || "";
  }

  // Applies the dictionary to every marked element of the document.
  function applyTranslations(root = document) {
    for (const element of root.querySelectorAll("[data-i18n]")) {
      element.textContent = t(element.dataset.i18n);
    }
    for (const element of root.querySelectorAll("[data-i18n-placeholder]")) {
      element.setAttribute("placeholder", t(element.dataset.i18nPlaceholder));
    }
    for (const element of root.querySelectorAll("[data-i18n-aria-label]")) {
      element.setAttribute("aria-label", t(element.dataset.i18nAriaLabel));
    }
    for (const element of root.querySelectorAll("[data-i18n-title]")) {
      element.setAttribute("title", t(element.dataset.i18nTitle));
    }
    for (const element of root.querySelectorAll("[data-i18n-content]")) {
      element.setAttribute("content", t(element.dataset.i18nContent));
    }
  }

  // Redraws the panels that are built from JavaScript instead of the HTML.
  function renderLocalizedContent() {
    if (state.lastHealth) renderHealth(state.lastHealth);
    if (state.lastMetrics) renderMetrics(state.lastMetrics);
    if (state.lastFiles) renderFiles(state.lastFiles);
    if (state.lastSchedules) renderSchedules(state.lastSchedules);
    if (state.lastModules.length) {
      applyModuleStates(state.lastModules);
      renderModuleList(state.lastModules);
    }
    renderTunnelStatus(state.lastTunnel);
    renderTerminalCommands();
    // Las secciones nativas se vuelven a pintar con el idioma activo.
    cameraSection.render();
    bluetoothSection.render();
    if (elements.localeSelect) {
      elements.localeSelect.value = state.locale;
    }
  }

  function setLocale(locale, { persist = true } = {}) {
    if (!SUPPORTED_LOCALES.includes(locale)) return;
    state.locale = locale;
    document.documentElement.lang = locale;
    if (persist) {
      storeLocale(locale);
    }
    applyTranslations();
    applyTheme(state.theme);
    updateMenuToggleState();
    renderLocalizedContent();
  }

  function readStoredTheme() {
    try {
      const stored = localStorage.getItem(THEME_STORAGE_KEY);
      return stored === "dark" || stored === "light" ? stored : DEFAULT_THEME;
    } catch (_error) {
      return DEFAULT_THEME;
    }
  }

  function storeTheme(theme) {
    try {
      localStorage.setItem(THEME_STORAGE_KEY, theme);
    } catch (_error) {
      // The selected theme still applies when storage is unavailable.
    }
  }

  function readStoredAccent() {
    try {
      const stored = localStorage.getItem(ACCENT_STORAGE_KEY);
      return ACCENT_OPTIONS.includes(stored) ? stored : DEFAULT_ACCENT;
    } catch (_error) {
      return DEFAULT_ACCENT;
    }
  }

  function storeAccent(accent) {
    try {
      localStorage.setItem(ACCENT_STORAGE_KEY, accent);
    } catch (_error) {
      // The selected accent still applies when storage is unavailable.
    }
  }

  function applyAccent(accent) {
    const selected = ACCENT_OPTIONS.includes(accent) ? accent : DEFAULT_ACCENT;
    state.accent = selected;
    document.documentElement.dataset.accent = selected;
    for (const option of elements.accentOptions) {
      option.setAttribute("aria-pressed", String(option.dataset.accentOption === selected));
    }
  }

  function setAccent(accent) {
    applyAccent(accent);
    storeAccent(state.accent);
  }

  function readStoredSidebarCollapsed() {
    try {
      return localStorage.getItem(SIDEBAR_COLLAPSED_STORAGE_KEY) === "true";
    } catch (_error) {
      return false;
    }
  }

  function storeSidebarCollapsed(collapsed) {
    try {
      localStorage.setItem(SIDEBAR_COLLAPSED_STORAGE_KEY, String(collapsed));
    } catch (_error) {
      // The sidebar can still be collapsed when storage is unavailable.
    }
  }

  function applyTheme(theme) {
    state.theme = theme;
    document.documentElement.dataset.theme = theme;
    elements.themeToggle.setAttribute("aria-pressed", String(theme === "light"));
    elements.themeLabel.textContent = theme === "dark" ? t("theme_light") : t("theme_dark");
    elements.themeColor.setAttribute("content", theme === "dark" ? "#0a0e13" : "#f3f6f8");
    for (const option of elements.themeOptions) {
      option.setAttribute("aria-pressed", String(option.dataset.themeOption === theme));
    }
  }

  function toggleTheme() {
    const nextTheme = state.theme === "dark" ? "light" : "dark";
    applyTheme(nextTheme);
    storeTheme(nextTheme);
  }

  function isMobileLayout() {
    return window.matchMedia(MOBILE_BREAKPOINT).matches;
  }

  function updateMenuToggleState() {
    const expanded = isMobileLayout() ? state.sidebarOpen : !state.sidebarCollapsed;
    elements.menuToggle.setAttribute("aria-expanded", String(expanded));
    elements.menuToggle.setAttribute("aria-label", expanded ? t("close_sidebar") : t("open_sidebar"));
  }

  function setSidebarCollapsed(collapsed, { persist = true } = {}) {
    state.sidebarCollapsed = collapsed;
    elements.appShell.classList.toggle("sidebar-collapsed", collapsed);
    elements.sidebarCollapse.setAttribute("aria-expanded", String(!collapsed));
    updateMenuToggleState();
    if (persist) {
      storeSidebarCollapsed(collapsed);
    }
  }

  function setSidebarOpen(open) {
    state.sidebarOpen = open && isMobileLayout();
    elements.sidebar.classList.toggle("is-open", state.sidebarOpen);
    elements.body.classList.toggle("nav-open", state.sidebarOpen);
    elements.sidebarBackdrop.hidden = !state.sidebarOpen;

    if (isMobileLayout()) {
      if (!state.sidebarOpen && elements.sidebar.contains(document.activeElement)) {
        // El foco no puede quedarse dentro de un contenedor que se marca
        // como inerte: el navegador bloquea aria-hidden sobre un elemento
        // enfocado y avisa por consola. Se devuelve el foco al boton del
        // menu antes de ocultar el panel lateral.
        elements.menuToggle.focus();
      }
      elements.sidebar.toggleAttribute("inert", !state.sidebarOpen);
      if (!state.sidebarOpen) {
        elements.sidebar.setAttribute("aria-hidden", "true");
      } else {
        elements.sidebar.removeAttribute("aria-hidden");
      }
    } else {
      elements.sidebar.removeAttribute("inert");
      elements.sidebar.removeAttribute("aria-hidden");
    }

    updateMenuToggleState();
  }

  // Las secciones integradas del panel mas los modulos instalados en
  // caliente: cualquiera de las dos puede ser la vista activa.
  function knownModuleIds() {
    const ids = new Set(MODULE_IDS);
    for (const descriptor of state.installedModules) {
      if (typeof descriptor?.id === "string") {
        ids.add(descriptor.id);
      }
    }
    return [...ids];
  }

  function moduleFromLocation() {
    let hash = window.location.hash.slice(1);
    try {
      hash = decodeURIComponent(hash);
    } catch (_error) {
      // Keep the raw hash when it contains invalid escape sequences.
    }
    return knownModuleIds().includes(hash) ? hash : "metrics";
  }

  function isModuleEnabled(moduleId) {
    if (moduleId === "settings") return true;
    const installed = state.installedModules.find((descriptor) => descriptor?.id === moduleId);
    if (installed) return Boolean(installed.enabled);
    return state.moduleStates[moduleId] !== false;
  }

  function setActiveModule(sectionId, { updateUrl = false, skipLoad = false } = {}) {
    if (!knownModuleIds().includes(sectionId)) {
      return;
    }
    if (!isModuleEnabled(sectionId)) {
      sectionId = "settings";
    }

    state.activeModule = sectionId;
    for (const view of elements.moduleViews) {
      // Las vistas de los modulos instalados tienen su propio identificador
      // ("module-<id>"): la seccion activa es la del modulo, no la vista.
      const viewSection = view.dataset.installedModule || view.id;
      view.hidden = viewSection !== sectionId;
    }

    for (const item of elements.navItems) {
      const active = item.dataset.navSection === sectionId;
      item.classList.toggle("is-active", active);
      if (active) {
        item.setAttribute("aria-current", "page");
      } else {
        item.removeAttribute("aria-current");
      }
    }

    if (updateUrl && window.location.hash !== `#${sectionId}`) {
      window.history.pushState({ module: sectionId }, "", `#${sectionId}`);
    }
    window.scrollTo({ top: 0, left: 0, behavior: "auto" });

    if (!skipLoad) {
      loadModuleData(sectionId);
    }
  }

  // SweetAlert2 se sirve desde los assets del propio panel: el dispositivo
  // no necesita acceso a Internet para mostrar los avisos. Si la biblioteca
  // no esta disponible se usan los avisos nativos del navegador.
  function alertApi() {
    const swal = window.Swal;
    return swal && typeof swal.fire === "function" ? swal : null;
  }

  function showToast(message, kind = "info") {
    const swal = alertApi();
    if (swal) {
      swal.fire({
        toast: true,
        position: "top-end",
        icon: kind === "success" ? "success" : kind === "error" ? "error" : "info",
        title: message,
        showConfirmButton: false,
        timer: 3200,
        timerProgressBar: true,
      });
      return;
    }

    window.clearTimeout(state.toastTimer);
    elements.toast.textContent = message;
    elements.toast.dataset.kind = kind;
    elements.toast.hidden = false;
    state.toastTimer = window.setTimeout(() => {
      elements.toast.hidden = true;
    }, 4200);
  }

  async function confirmAction({ title, text, confirmText, cancelText, danger = false }) {
    const swal = alertApi();
    if (!swal) {
      return window.confirm(text || title || "");
    }
    const result = await swal.fire({
      title: title || "",
      text: text || "",
      icon: danger ? "warning" : "question",
      showCancelButton: true,
      confirmButtonText: confirmText || t("dialog_confirm"),
      cancelButtonText: cancelText || t("dialog_cancel"),
      reverseButtons: true,
      focusCancel: true,
    });
    return Boolean(result?.isConfirmed);
  }

  async function promptText({ title, text, placeholder, confirmText, invalidMessage }) {
    const swal = alertApi();
    if (!swal) {
      return window.prompt(text || title || "", placeholder || "");
    }
    const result = await swal.fire({
      title: title || "",
      text: text || "",
      input: "text",
      inputPlaceholder: placeholder || "",
      showCancelButton: true,
      confirmButtonText: confirmText || t("dialog_confirm"),
      cancelButtonText: t("dialog_cancel"),
      reverseButtons: true,
      focusCancel: true,
      inputValidator: (value) => (
        String(value || "").trim() ? undefined : (invalidMessage || t("dialog_invalid_value"))
      ),
    });
    if (!result?.isConfirmed) return null;
    return result.value ?? "";
  }

  function authorizationHeaders() {
    const headers = {};
    if (state.token) {
      // Cabecera propia del panel. A traves del tunel de pinggy la cabecera
      // "Authorization" la consume el proxy para su autenticacion basica y el
      // navegador no puede enviar las dos a la vez, asi que el token viaja
      // siempre en "X-Admin-Token".
      headers["X-Admin-Token"] = state.token;
    }
    return headers;
  }

  // Reintenta cuando la conexión no llega a establecerse. smoltcp no encola
  // conexiones: si todos los sockets HTTP están ocupados, el navegador recibe
  // un RST. El error de red sólo ocurre si la petición no se envió, así que
  // repetirla es seguro incluso para POST.
  async function fetchWithRetry(path, options = {}, attempts = 4) {
    let lastError = null;
    for (let attempt = 0; attempt < attempts; attempt += 1) {
      try {
        return await fetch(path, options);
      } catch (error) {
        lastError = error;
        await new Promise((resolve) => setTimeout(resolve, 150 * (attempt + 1)));
      }
    }
    throw lastError;
  }

  async function requestJson(path, options = {}) {
    // Las unicas rutas publicas son el estado del aparato y el idioma. Si el
    // firmware exige token y no hay ninguno guardado, no se llama al resto de
    // la API: responderia 401 y el navegador lo anotaria en la consola.
    if (state.authenticationRequired && !state.token) {
      const publicPath = String(path).split("?")[0];
      if (publicPath !== "/api/health" && publicPath !== "/api/settings/locale") {
        const error = new Error(t("token_required"));
        error.status = 401;
        error.code = "unauthorized";
        throw error;
      }
    }
    const headers = {
      ...authorizationHeaders(),
      ...(options.headers || {}),
    };
    const response = await fetchWithRetry(path, { ...options, headers });
    let payload = null;
    try {
      payload = await response.json();
    } catch (_error) {
      payload = null;
    }

    if (!response.ok) {
      // Un 401 con token guardado significa que ya no vale: se descarta para
      // no seguir enviandolo en cada peticion (el aviso volvera a pedirlo).
      if (response.status === 401 && state.token) {
        state.token = "";
        sessionStorage.removeItem(TOKEN_STORAGE_KEY);
        if (elements.tokenInput) elements.tokenInput.value = "";
      }
      const message = payload?.message || t("request_failed", { status: response.status });
      const error = new Error(message);
      error.status = response.status;
      // El codigo de error del firmware ("not_found", "storage_error"...).
      error.code = payload?.error || "";
      throw error;
    }
    return payload;
  }

  function showRequestError(error, fallbackMessage) {
    // Solo se pide el token si el firmware lo exige: con ADMIN_TOKEN vacio la
    // API no responde 401 y el aviso seria un falso positivo.
    if (error?.status === 401 && state.authenticationRequired !== false) {
      showToast(t("token_required"), "error");
      return;
    }
    showToast(error?.message || fallbackMessage, "error");
  }

  // Descarga un recurso binario de la API. La API exige el token de
  // administracion, asi que no sirve un enlace directo: el contenido se pide
  // con fetch y se entrega al navegador como un blob.
  async function requestBlob(path, options = {}) {
    const headers = {
      ...authorizationHeaders(),
      ...(options.headers || {}),
    };
    const response = await fetchWithRetry(path, { ...options, headers });
    if (!response.ok) {
      let message = t("request_failed", { status: response.status });
      try {
        const payload = await response.json();
        if (payload?.message) message = payload.message;
      } catch (_error) {
        // La respuesta de error no es JSON: se usa el mensaje generico.
      }
      const error = new Error(message);
      error.status = response.status;
      throw error;
    }
    return { blob: await response.blob(), response };
  }

  // Nombre del fichero indicado en la cabecera "Content-Disposition".
  function filenameFromHeader(header, fallback) {
    if (typeof header !== "string") return fallback;
    const match = /filename\*?=(?:UTF-8'')?"?([^";]+)"?/i.exec(header);
    if (!match) return fallback;
    try {
      return decodeURIComponent(match[1].trim());
    } catch (_error) {
      return match[1].trim();
    }
  }

  // Guarda un blob en el equipo del usuario con el nombre indicado.
  function saveBlob(blob, filename) {
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    link.href = url;
    link.download = filename;
    link.rel = "noopener";
    document.body.append(link);
    link.click();
    link.remove();
    window.setTimeout(() => URL.revokeObjectURL(url), 1000);
  }

  function formatBytes(bytes) {
    const value = Number(bytes) || 0;
    if (value < 1024) return `${value} B`;
    const units = ["KB", "MB", "GB"];
    let amount = value / 1024;
    let unitIndex = 0;
    while (amount >= 1024 && unitIndex < units.length - 1) {
      amount /= 1024;
      unitIndex += 1;
    }
    return `${amount.toFixed(amount >= 10 ? 1 : 2)} ${units[unitIndex]}`;
  }

  function formatDuration(milliseconds) {
    const totalSeconds = Math.max(0, Math.floor(Number(milliseconds) / 1000));
    const days = Math.floor(totalSeconds / 86400);
    const hours = Math.floor((totalSeconds % 86400) / 3600);
    const minutes = Math.floor((totalSeconds % 3600) / 60);
    const seconds = totalSeconds % 60;
    if (days > 0) return `${days}d ${hours}h ${minutes}m`;
    if (hours > 0) return `${hours}h ${minutes}m ${seconds}s`;
    if (minutes > 0) return `${minutes}m ${seconds}s`;
    return `${seconds}s`;
  }

  function formatDate(timestamp) {
    const value = Number(timestamp);
    if (!value) return "—";
    return new Date(value * 1000).toLocaleString(state.locale, {
      day: "2-digit",
      month: "short",
      hour: "2-digit",
      minute: "2-digit",
    });
  }

  function formatLocalDate(timestamp, offsetMinutes) {
    const value = Number(timestamp);
    if (!value) return "—";
    const shifted = new Date((value + Number(offsetMinutes) * 60) * 1000);
    return shifted.toLocaleString(state.locale, {
      timeZone: "UTC",
      day: "2-digit",
      month: "short",
      hour: "2-digit",
      minute: "2-digit",
      second: "2-digit",
    });
  }

  function formatTimezone(offsetMinutes) {
    const offset = Number(offsetMinutes) || 0;
    const sign = offset < 0 ? "−" : "+";
    const absolute = Math.abs(offset);
    const hours = Math.floor(absolute / 60);
    const minutes = absolute % 60;
    return minutes ? `UTC${sign}${hours}:${String(minutes).padStart(2, "0")}` : `UTC${sign}${hours}`;
  }

  // El firmware guarda el desfase en minutos, pero el panel lo muestra en
  // horas: Buenos Aires es -3, no -180. La conversion es exacta en ambos
  // sentidos (los desfases reales son multiplos de 15 minutos).
  function offsetMinutesToHours(offsetMinutes) {
    const hours = Number(offsetMinutes) / 60;
    if (!Number.isFinite(hours)) return 0;
    return Number(hours.toFixed(2));
  }

  function offsetHoursToMinutes(offsetHours) {
    const minutes = Math.round(Number(offsetHours) * 60);
    return Number.isFinite(minutes) ? minutes : 0;
  }

  function percentage(used, total) {
    if (!total) return 0;
    return Math.min(100, Math.max(0, used / total * 100));
  }

  function setMeter(element, value) {
    element.style.width = `${Math.min(100, Math.max(0, value))}%`;
  }

  function renderHealth(health) {
    const connected = health?.wifi?.state === "connected";
    const ip = health?.wifi?.ip || t("no_address");
    const uptime = formatDuration(health?.uptime_ms);

    elements.sidebarDeviceIp.textContent = ip;
    elements.sidebarDeviceUptime.textContent = t("active_for", { uptime });
    elements.sidebarDeviceState.dataset.state = connected ? "online" : "offline";
    elements.sidebarDeviceStateLabel.textContent = connected
      ? t("device_available")
      : t("device_unavailable");
    renderAuthenticationState(health);
  }

  // El firmware publica en GET /api/health si la API exige token. Si no lo
  // exige, el panel no lo pide: la casilla queda deshabilitada y se explica
  // que no hace falta, en lugar de andariazando avisos de acceso denegado.
  function renderAuthenticationState(health) {
    if (!health || typeof health.authentication_required !== "boolean") return;
    const required = health.authentication_required;
    state.authenticationRequired = required;

    if (elements.tokenInput) elements.tokenInput.disabled = !required;
    if (elements.saveToken) elements.saveToken.disabled = !required;
    if (elements.tokenStatus) elements.tokenStatus.hidden = required;
    if (elements.accessPanel) {
      elements.accessPanel.dataset.tokenRequired = required ? "true" : "false";
    }
    updateTunnelSecurityNote();
  }

  // La nota de seguridad del tunel depende de dos datos: si el firmware
  // incluye el tunel y si la API exige token de administracion. En el modo de
  // pruebas (sin token) la unica proteccion es la basica del tunel, y la nota
  // lo dice: no puede prometer una segunda capa que no existe.
  function updateTunnelSecurityNote() {
    if (!elements.tunnelSecurityNote) return;
    // Sin estado del tunel todavia no se sabe si hay URL publica: se deja el
    // texto de reserva del HTML en vez de anunciar algo que puede ser falso.
    if (!state.lastTunnel) return;
    const enabled = Boolean(state.lastTunnel.enabled);
    const required = state.authenticationRequired !== false;
    const key = !enabled
      ? "tunnel_security_note_disabled"
      : required
        ? "tunnel_security_note_required"
        : "tunnel_security_note_no_token";
    elements.tunnelSecurityNote.textContent = t(key);
  }

  function renderDeviceOffline(messageKey) {
    elements.sidebarDeviceState.dataset.state = "offline";
    elements.sidebarDeviceStateLabel.textContent = t(messageKey);
  }

  function renderMetrics(metrics) {
    const loads = Array.isArray(metrics?.device?.cpu_load_percent)
      ? metrics.device.cpu_load_percent
      : [0, 0];
    const activeLoads = loads.slice(0, Number(metrics?.device?.cores) || loads.length);
    const averageCpu = activeLoads.length
      ? activeLoads.reduce((sum, value) => sum + Number(value || 0), 0) / activeLoads.length
      : 0;

    elements.cpuLoad.textContent = `${averageCpu.toFixed(1)}%`;
    elements.cpuDetail.textContent = loads.map((value, index) => `N${index}: ${Number(value).toFixed(1)}%`).join(" · ");
    setMeter(elements.cpuMeter, averageCpu);
    elements.chipModel.textContent = metrics?.device?.model || "ESP32";
    elements.cpuFrequency.textContent = Number(metrics?.device?.cpu_mhz || 0).toFixed(0);

    const memory = metrics?.memory || {};
    const heapTotal = Number(memory.heap_total || 0);
    const heapFree = Number(memory.heap_free || 0);
    const heapUsed = Math.max(0, heapTotal - heapFree);
    const memoryPercent = percentage(heapUsed, heapTotal);
    elements.ramUsage.textContent = `${memoryPercent.toFixed(1)}%`;
    elements.ramDetail.textContent = t("ram_free_of", {
      free: formatBytes(heapFree),
      total: formatBytes(heapTotal),
    });
    setMeter(elements.ramMeter, memoryPercent);

    const storage = metrics?.storage || {};
    const littlefsTotal = Number(storage.littlefs_total || 0);
    const littlefsUsed = Number(storage.littlefs_used || 0);
    const storagePercent = percentage(littlefsUsed, littlefsTotal);
    elements.storageUsage.textContent = formatBytes(littlefsUsed);
    elements.storageDetail.textContent = t("storage_in_littlefs", { total: formatBytes(littlefsTotal) });
    setMeter(elements.storageMeter, storagePercent);

    elements.uptime.textContent = formatDuration(metrics?.runtime?.uptime_ms);
    elements.taskDetail.textContent = t("freertos_tasks", {
      count: Number(metrics?.runtime?.task_count || 0),
    });
  }

  function extensionFor(name) {
    const dot = name.lastIndexOf(".");
    return dot >= 0 ? name.slice(dot + 1, dot + 4) : "web";
  }

  function encodePath(path) {
    return String(path || "")
      .split("/")
      .filter((segment) => segment.length > 0)
      .map((segment) => encodeURIComponent(segment))
      .join("/");
  }

  function joinPath(parent, name) {
    const cleanName = String(name || "").trim();
    if (!parent) return cleanName;
    return `${parent}/${cleanName}`;
  }

  function folderIcon() {
    const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
    svg.setAttribute("viewBox", "0 0 24 24");
    svg.setAttribute("fill", "none");
    svg.setAttribute("aria-hidden", "true");
    const shape = document.createElementNS("http://www.w3.org/2000/svg", "path");
    shape.setAttribute(
      "d",
      "M3.5 7.5a2 2 0 0 1 2-2h3.2a2 2 0 0 1 1.5.7l1 1.3h7.3a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2h-13a2 2 0 0 1-2-2z",
    );
    shape.setAttribute("stroke", "currentColor");
    shape.setAttribute("stroke-width", "1.7");
    shape.setAttribute("stroke-linejoin", "round");
    svg.append(shape);
    return svg;
  }

  function renderBreadcrumb(path) {
    elements.fileBreadcrumb.replaceChildren();

    const root = document.createElement("button");
    root.type = "button";
    root.className = "breadcrumb-item";
    root.textContent = t("root");
    root.setAttribute("aria-label", t("go_to_root"));
    if (!path) {
      root.setAttribute("aria-current", "page");
    }
    root.addEventListener("click", () => navigateToDirectory(""));
    elements.fileBreadcrumb.append(root);

    const segments = path ? path.split("/").filter(Boolean) : [];
    let accumulated = "";
    segments.forEach((segment, index) => {
      accumulated = accumulated ? `${accumulated}/${segment}` : segment;

      const separator = document.createElement("span");
      separator.className = "breadcrumb-separator";
      separator.textContent = "/";
      separator.setAttribute("aria-hidden", "true");

      const item = document.createElement("button");
      item.type = "button";
      item.className = "breadcrumb-item";
      item.textContent = segment;
      if (index === segments.length - 1) {
        item.setAttribute("aria-current", "page");
      }
      const target = accumulated;
      item.addEventListener("click", () => navigateToDirectory(target));

      elements.fileBreadcrumb.append(separator, item);
    });
  }

  function renderFiles(payload) {
    const entries = Array.isArray(payload?.entries) ? payload.entries : [];
    const path = typeof payload?.path === "string" ? payload.path : "";
    state.currentDirectory = path;

    elements.filesBody.replaceChildren();
    elements.fileCount.textContent = plural("files_count", entries.length);
    elements.uploadDestination.textContent = path ? `/${path}` : t("site_root");
    renderBreadcrumb(path);

    if (!entries.length) {
      const row = document.createElement("tr");
      row.className = "empty-row";
      const cell = document.createElement("td");
      cell.colSpan = 4;
      cell.textContent = path ? t("folder_empty") : t("no_files_published");
      row.append(cell);
      elements.filesBody.append(row);
      return;
    }

    for (const entry of entries) {
      const isDirectory = entry.type === "directory" || entry.directory === true;
      const row = document.createElement("tr");
      row.className = "file-row";
      if (isDirectory) {
        row.classList.add("is-directory");
        // Toda la fila abre la carpeta: el nombre, el tamaño y la fecha son
        // parte del mismo enlace.
        row.addEventListener("click", () => navigateToDirectory(entry.path));
      }

      const nameCell = document.createElement("td");
      const nameWrap = document.createElement("div");
      nameWrap.className = "file-name";
      const badge = document.createElement("span");
      badge.className = "file-badge";
      if (isDirectory) {
        badge.classList.add("file-badge--folder");
        badge.append(folderIcon());
      } else {
        badge.textContent = extensionFor(entry.name);
      }

      if (isDirectory) {
        const link = document.createElement("button");
        link.type = "button";
        link.className = "file-link";
        link.textContent = entry.name;
        link.addEventListener("click", (event) => {
          // La fila ya gestiona la navegacion; el enlace solo evita que el
          // clic llegue al manejador de la fila.
          event.stopPropagation();
          navigateToDirectory(entry.path);
        });
        nameWrap.append(badge, link);
      } else {
        const nameText = document.createElement("span");
        nameText.textContent = entry.name;
        nameWrap.append(badge, nameText);
      }
      nameCell.append(nameWrap);

      const sizeCell = document.createElement("td");
      sizeCell.className = "file-size";
      sizeCell.textContent = isDirectory ? "—" : formatBytes(entry.size);

      const dateCell = document.createElement("td");
      dateCell.className = "file-date";
      dateCell.textContent = formatDate(entry.modified_at);

      const actionCell = document.createElement("td");
      const actions = document.createElement("div");
      actions.className = "file-actions";

      if (!isDirectory) {
        const downloadButton = document.createElement("button");
        downloadButton.className = "download-button";
        downloadButton.type = "button";
        downloadButton.title = t("download_file_title", { name: entry.name });
        downloadButton.setAttribute("aria-label", t("download_file_title", { name: entry.name }));
        downloadButton.textContent = "↓";
        downloadButton.addEventListener("click", (event) => {
          // La descarga no debe abrir la carpeta de la fila.
          event.stopPropagation();
          downloadFileEntry(entry);
        });
        actions.append(downloadButton);
      }

      if (entry.protected) {
        const protectedLabel = document.createElement("span");
        protectedLabel.className = "protected-label";
        protectedLabel.textContent = t("system");
        protectedLabel.title = isDirectory ? t("protected_folder") : t("protected_file");
        actions.append(protectedLabel);
      } else {
        const deleteButton = document.createElement("button");
        deleteButton.className = "delete-button";
        deleteButton.type = "button";
        deleteButton.title = t("delete_file_title", { name: entry.name });
        deleteButton.setAttribute("aria-label", t("delete_file_title", { name: entry.name }));
        deleteButton.textContent = "×";
        deleteButton.addEventListener("click", (event) => {
          // El borrado no debe abrir la carpeta de la fila.
          event.stopPropagation();
          deleteEntry(entry);
        });
        actions.append(deleteButton);
      }

      actionCell.append(actions);
      row.append(nameCell, sizeCell, dateCell, actionCell);
      elements.filesBody.append(row);
    }
  }

  function createButton(className, label, handler, title = "") {
    const button = document.createElement("button");
    button.className = className;
    button.type = "button";
    button.textContent = label;
    if (title) button.title = title;
    button.addEventListener("click", handler);
    return button;
  }

  function schedulePayloadFromTask(task) {
    return {
      name: task.name,
      url: task.url,
      method: task.method || "GET",
      body: task.body || "",
      headers: Array.isArray(task.headers) ? task.headers : [],
      cron_expression: task.cron_expression,
      enabled: Boolean(task.enabled),
    };
  }

  function renderScheduleCard(task) {
    const card = document.createElement("article");
    card.className = "schedule-card";
    card.dataset.enabled = String(Boolean(task.enabled));

    const header = document.createElement("div");
    header.className = "schedule-card-header";
    const titleGroup = document.createElement("div");
    titleGroup.className = "schedule-title-group";
    const title = document.createElement("strong");
    title.textContent = task.name || t("task_fallback_name", { id: task.id });
    const badges = document.createElement("span");
    badges.className = "schedule-badges";
    const methodBadge = document.createElement("span");
    methodBadge.className = "schedule-badge";
    methodBadge.textContent = task.method || "GET";
    const stateBadge = document.createElement("span");
    stateBadge.className = "schedule-badge";
    stateBadge.dataset.kind = task.enabled ? "enabled" : "disabled";
    stateBadge.textContent = task.enabled ? t("schedule_active") : t("schedule_paused");
    badges.append(methodBadge, stateBadge);
    if (task.pending_run) {
      const pendingBadge = document.createElement("span");
      pendingBadge.className = "schedule-badge";
      pendingBadge.dataset.kind = "pending";
      pendingBadge.textContent = t("queued");
      badges.append(pendingBadge);
    }
    titleGroup.append(title, badges);
    header.append(titleGroup);

    const cron = document.createElement("code");
    cron.className = "schedule-cron";
    cron.textContent = task.cron_expression || "—";
    header.append(cron);

    const url = document.createElement("p");
    url.className = "schedule-url";
    url.textContent = task.url || "—";
    header.append(url);
    card.append(header);

    const facts = document.createElement("div");
    facts.className = "schedule-facts";
    const createFact = (label, valueText, kind = "") => {
      const fact = document.createElement("div");
      fact.className = "schedule-fact";
      const labelElement = document.createElement("b");
      labelElement.textContent = label;
      const valueElement = document.createElement("span");
      valueElement.textContent = valueText;
      if (kind) valueElement.dataset.kind = kind;
      fact.append(labelElement, valueElement);
      return fact;
    };
    facts.append(
      createFact(
        t("next_run"),
        task.enabled
          ? formatLocalDate(task.next_run_at, state.timezoneOffsetMinutes)
          : t("schedule_paused"),
      ),
      createFact(t("last_run"), formatLocalDate(task.last_run_at, state.timezoneOffsetMinutes)),
      createFact(
        t("result"),
        task.last_run_at
          ? (task.last_status_code
            ? `HTTP ${task.last_status_code}`
            : (task.last_error || t("no_response")))
          : t("not_run_yet"),
        task.last_run_at ? (task.last_error ? "error" : "success") : "",
      ),
    );
    card.append(facts);

    if (task.last_error) {
      const error = document.createElement("p");
      error.className = "schedule-error";
      error.textContent = task.last_error;
      card.append(error);
    }

    const actions = document.createElement("div");
    actions.className = "schedule-actions";
    actions.append(
      createButton("button button--quiet", t("edit"), () => editSchedule(task)),
      createButton("button button--quiet", t("run"), () => runSchedule(task.id)),
      createButton(
        "button button--quiet",
        task.enabled ? t("pause") : t("activate"),
        () => toggleSchedule(task),
      ),
      createButton("button button--danger", t("delete"), () => deleteSchedule(task)),
    );
    card.append(actions);
    return card;
  }

  function renderSchedules(payload) {
    state.lastSchedules = payload;
    const tasks = Array.isArray(payload?.tasks) ? payload.tasks : [];
    state.schedules = tasks;
    elements.scheduleCount.textContent = plural("tasks_count", tasks.length);
    elements.scheduleList.replaceChildren();

    const time = payload?.time || {};
    const synchronized = Boolean(time.synchronized);
    state.timezoneOffsetMinutes = Number(time.timezone_offset_minutes ?? state.timezoneOffsetMinutes);
    elements.schedulerStatus.dataset.state = synchronized ? "online" : "offline";
    elements.schedulerTime.textContent = synchronized
      ? formatLocalDate(time.unix_time, state.timezoneOffsetMinutes)
      : t("waiting_sync");
    elements.schedulerTimeState.textContent = synchronized
      ? t("sntp_active", { timezone: formatTimezone(state.timezoneOffsetMinutes) })
      : t("syncing_sntp");

    if (!tasks.length) {
      elements.scheduleList.classList.add("is-empty");
      const empty = document.createElement("p");
      empty.className = "schedule-empty";
      empty.textContent = t("no_tasks");
      elements.scheduleList.append(empty);
      return;
    }

    elements.scheduleList.classList.remove("is-empty");

    for (const task of tasks) {
      elements.scheduleList.append(renderScheduleCard(task));
    }
  }

  function updateScheduleBodyVisibility() {
    elements.scheduleBodyField.hidden = !BODY_METHODS.has(elements.scheduleMethod.value);
  }

  function resetScheduleForm() {
    state.editingScheduleId = null;
    elements.scheduleForm.reset();
    elements.scheduleMethod.value = "GET";
    elements.scheduleCron.value = "*/15 * * * *";
    elements.scheduleEnabled.checked = true;
    elements.scheduleFormTitle.textContent = t("schedule_new");
    elements.saveSchedule.textContent = t("schedule_create");
    elements.cancelScheduleEdit.hidden = true;
    updateScheduleBodyVisibility();
  }

  function editSchedule(task) {
    state.editingScheduleId = task.id;
    elements.scheduleName.value = task.name || "";
    elements.scheduleUrl.value = task.url || "";
    elements.scheduleMethod.value = task.method || "GET";
    elements.scheduleCron.value = task.cron_expression || "*/15 * * * *";
    elements.scheduleBody.value = task.body || "";
    elements.scheduleHeaders.value = Array.isArray(task.headers) && task.headers.length
      ? JSON.stringify(Object.fromEntries(task.headers.map((header) => [header.name, header.value])), null, 2)
      : "";
    elements.scheduleEnabled.checked = Boolean(task.enabled);
    elements.scheduleFormTitle.textContent = t("schedule_edit", { id: task.id });
    elements.saveSchedule.textContent = t("schedule_save");
    elements.cancelScheduleEdit.hidden = false;
    updateScheduleBodyVisibility();
    elements.scheduleForm.scrollIntoView({ behavior: "smooth", block: "start" });
    elements.scheduleName.focus();
  }

  function parseScheduleHeaders() {
    const text = elements.scheduleHeaders.value.trim();
    if (!text) return [];
    let parsed;
    try {
      parsed = JSON.parse(text);
    } catch (_error) {
      throw new Error(t("headers_invalid_json"));
    }
    if (!parsed || Array.isArray(parsed) || typeof parsed !== "object") {
      throw new Error(t("headers_not_object"));
    }
    return Object.entries(parsed).map(([name, value]) => ({
      name,
      value: String(value),
    }));
  }

  async function submitSchedule(event) {
    event.preventDefault();
    let headers;
    try {
      headers = parseScheduleHeaders();
    } catch (error) {
      showToast(error.message, "error");
      return;
    }

    const payload = {
      name: elements.scheduleName.value.trim(),
      url: elements.scheduleUrl.value.trim(),
      method: elements.scheduleMethod.value,
      body: BODY_METHODS.has(elements.scheduleMethod.value) ? elements.scheduleBody.value : "",
      headers,
      cron_expression: elements.scheduleCron.value.trim(),
      enabled: elements.scheduleEnabled.checked,
    };

    try {
      if (state.editingScheduleId !== null) {
        await requestJson(`/api/schedules/${state.editingScheduleId}`, {
          method: "PUT",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        showToast(t("toast_task_updated"), "success");
      } else {
        await requestJson("/api/schedules", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        showToast(t("toast_task_created"), "success");
      }
      resetScheduleForm();
      await loadSchedules();
    } catch (error) {
      showRequestError(error, t("toast_task_save_failed"));
    }
  }

  async function runSchedule(id) {
    try {
      const result = await requestJson(`/api/schedules/${id}/run`, { method: "POST" });
      showToast(result?.message || t("toast_task_queued"), "success");
      await loadSchedules();
      window.setTimeout(() => {
        loadSchedules().catch(() => {});
      }, 1500);
    } catch (error) {
      showRequestError(error, t("toast_task_run_failed"));
    }
  }

  async function toggleSchedule(task) {
    const payload = schedulePayloadFromTask(task);
    payload.enabled = !task.enabled;
    try {
      await requestJson(`/api/schedules/${task.id}`, {
        method: "PUT",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload),
      });
      showToast(payload.enabled ? t("toast_task_enabled") : t("toast_task_paused"), "success");
      await loadSchedules();
    } catch (error) {
      showRequestError(error, t("toast_task_toggle_failed"));
    }
  }

  async function deleteSchedule(task) {
    const confirmed = await confirmAction({
      title: t("confirm_delete_task_title"),
      text: t("confirm_delete_task", { name: task.name }),
      confirmText: t("dialog_delete"),
      cancelText: t("dialog_cancel"),
      danger: true,
    });
    if (!confirmed) return;
    try {
      await requestJson(`/api/schedules/${task.id}`, { method: "DELETE" });
      if (state.editingScheduleId === task.id) resetScheduleForm();
      showToast(t("toast_task_deleted"), "success");
      await loadSchedules();
    } catch (error) {
      showRequestError(error, t("toast_task_delete_failed"));
    }
  }

  function resetRecordForm() {
    state.editingRecordId = null;
    elements.recordForm.reset();
    elements.recordQuantity.value = "1";
    elements.recordFormTitle.textContent = t("record_new_title");
    elements.saveRecord.textContent = t("record_save");
    elements.cancelRecordEdit.hidden = true;
  }

  function editRecord(record) {
    state.editingRecordId = record.id;
    elements.recordName.value = record.name || "";
    elements.recordCategory.value = record.category || "";
    elements.recordQuantity.value = String(Number(record.quantity) || 0);
    elements.recordNotes.value = record.notes || "";
    elements.recordFormTitle.textContent = t("record_edit_title", { id: record.id });
    elements.saveRecord.textContent = t("record_save_changes");
    elements.cancelRecordEdit.hidden = false;
    elements.recordName.focus();
  }

  function renderRecordCard(record) {
    const card = document.createElement("article");
    card.className = "record-card";
    card.dataset.id = String(record.id);

    const header = document.createElement("div");
    header.className = "record-card-header";
    const titleGroup = document.createElement("div");
    titleGroup.className = "record-title-group";
    const title = document.createElement("strong");
    title.textContent = record.name || "";
    const badges = document.createElement("span");
    badges.className = "record-badges";
    if (record.category) {
      const categoryBadge = document.createElement("span");
      categoryBadge.className = "record-badge";
      categoryBadge.textContent = record.category;
      badges.append(categoryBadge);
    }
    const quantityBadge = document.createElement("span");
    quantityBadge.className = "record-badge";
    quantityBadge.dataset.kind = "quantity";
    quantityBadge.textContent = t("record_quantity_value", { quantity: Number(record.quantity) || 0 });
    badges.append(quantityBadge);
    titleGroup.append(title, badges);
    header.append(titleGroup);

    const actions = document.createElement("div");
    actions.className = "record-actions";
    actions.append(
      createButton("button button--quiet", t("edit"), () => editRecord(record)),
      createButton(
        "delete-button",
        "×",
        () => deleteRecord(record),
        t("record_delete_title", { name: record.name || "" }),
      ),
    );
    header.append(actions);
    card.append(header);

    if (record.notes) {
      const notes = document.createElement("p");
      notes.className = "record-notes";
      notes.textContent = record.notes;
      card.append(notes);
    }

    const facts = document.createElement("div");
    facts.className = "record-facts";
    const createdFact = document.createElement("div");
    createdFact.className = "record-fact";
    const createdLabel = document.createElement("b");
    createdLabel.textContent = t("record_created");
    const createdValue = document.createElement("span");
    createdValue.textContent = formatLocalDate(record.created_at, state.timezoneOffsetMinutes);
    createdFact.append(createdLabel, createdValue);

    const updatedFact = document.createElement("div");
    updatedFact.className = "record-fact";
    const updatedLabel = document.createElement("b");
    updatedLabel.textContent = t("record_updated");
    const updatedValue = document.createElement("span");
    updatedValue.textContent = formatLocalDate(record.updated_at, state.timezoneOffsetMinutes);
    updatedFact.append(updatedLabel, updatedValue);

    facts.append(createdFact, updatedFact);
    card.append(facts);
    return card;
  }

  function renderRecords(records) {
    state.records = records;
    elements.recordsList.replaceChildren();
    elements.recordCount.textContent = plural("records_count", records.length);

    if (!records.length) {
      elements.recordsList.classList.add("is-empty");
      const empty = document.createElement("p");
      empty.className = "records-empty";
      empty.textContent = t("records_empty");
      elements.recordsList.append(empty);
      return;
    }

    elements.recordsList.classList.remove("is-empty");

    for (const record of records) {
      elements.recordsList.append(renderRecordCard(record));
    }
  }

  async function loadRecords() {
    const payload = await requestJson("/api/records");
    renderRecords(Array.isArray(payload?.records) ? payload.records : []);
  }

  /*
   * Copias de seguridad de la base de datos. La base de datos vive en su
   * propia particion del dispositivo: se puede descargar como un fichero
   * ".db" y despues restaurar esa copia, que sustituye todos los datos.
   */

  /*
   * Tunel remoto. El dispositivo mantiene una sesion SSH invertida con el
   * servidor remoto y publica el panel en una URL publica. El estado llega
   * desde "GET /api/tunnel"; la URL solo existe mientras la sesion esta
   * viva, asi que se muestra y se oculta segun la respuesta.
   */

  const TUNNEL_STATE_KEYS = {
    disabled: "tunnel_state_disabled",
    starting: "tunnel_state_starting",
    connected: "tunnel_state_connected",
    reconnecting: "tunnel_state_reconnecting",
    stopped: "tunnel_state_stopped",
  };

  function renderTunnelStatus(status) {
    if (!elements.tunnelPanel) return;

    const payload = status || {};
    const stateName = typeof payload.state === "string" ? payload.state : "disabled";
    const stateKey = TUNNEL_STATE_KEYS[stateName] || TUNNEL_STATE_KEYS.disabled;
    const url = typeof payload.url === "string" ? payload.url : "";
    const attempts = Number(payload.attempts) || 0;
    const lastError = typeof payload.last_error === "string" ? payload.last_error : "";

    if (elements.tunnelDot) {
      elements.tunnelDot.dataset.state = stateName;
    }
    if (elements.tunnelState) {
      elements.tunnelState.textContent = t(stateKey);
    }
    if (elements.tunnelDetail) {
      elements.tunnelDetail.textContent = t(`tunnel_detail_${stateName}`);
    }
    if (elements.tunnelAttempts) {
      // El contador se muestra siempre: indica si el dispositivo ha Intentado
      // conectar alguna vez, incluso con el tunel desactivado en el firmware.
      elements.tunnelAttempts.textContent = t("tunnel_attempts", { count: attempts });
    }

    // La URL solo se ofrece cuando la sesion esta viva: al reconectar
    // cambia, asi que una URL antigua llevaria a un tunel ya cerrado.
    const connected = stateName === "connected" && url.length > 0;
    if (elements.tunnelUrlRow) {
      elements.tunnelUrlRow.hidden = !connected;
    }
    if (elements.tunnelUrl) {
      elements.tunnelUrl.textContent = connected ? url : "";
    }
    if (elements.openTunnelUrl) {
      elements.openTunnelUrl.href = connected ? url : "#";
      elements.openTunnelUrl.setAttribute("aria-disabled", connected ? "false" : "true");
    }

    // El error solo se muestra si el firmware lo informa: es un nombre de
    // error de ESP-IDF, no un texto traducible.
    if (elements.tunnelDetail && lastError) {
      elements.tunnelDetail.textContent = `${t(`tunnel_detail_${stateName}`)} (${lastError})`;
    }
    updateTunnelSecurityNote();
  }

  async function loadTunnelStatus() {
    const payload = await requestJson("/api/tunnel");
    state.lastTunnel = payload || {};
    renderTunnelStatus(state.lastTunnel);
    return state.lastTunnel;
  }

  // Copia un texto al portapapeles. El panel se sirve por HTTP en la red
  // local, asi que "navigator.clipboard" no esta disponible fuera de un
  // contexto seguro: se recurre a un area de texto temporal.
  async function copyTextToClipboard(text) {
    const value = String(text || "");
    if (!value) return false;

    if (navigator.clipboard?.writeText) {
      try {
        await navigator.clipboard.writeText(value);
        return true;
      } catch (_error) {
        // Se intenta el metodo alternativo.
      }
    }

    const helper = document.createElement("textarea");
    helper.value = value;
    helper.setAttribute("readonly", "");
    helper.style.position = "fixed";
    helper.style.opacity = "0";
    document.body.append(helper);
    helper.select();
    let copied = false;
    try {
      copied = document.execCommand("copy");
    } catch (_error) {
      copied = false;
    }
    helper.remove();
    return copied;
  }

  async function copyTunnelUrl() {
    const url = state.lastTunnel?.url || elements.tunnelUrl?.textContent || "";
    if (!url) {
      showToast(t("toast_copy_failed"), "error");
      return;
    }
    const copied = await copyTextToClipboard(url);
    showToast(copied ? t("toast_url_copied") : t("toast_copy_failed"), copied ? "success" : "error");
  }

  async function loadDatabaseStatus() {
    const payload = await requestJson("/api/database");
    const size = Number(payload?.size) || 0;
    const free = Number(payload?.free_bytes) || 0;
    if (elements.databaseBackupInfo) {
      elements.databaseBackupInfo.textContent = t("backup_info", {
        size: formatBytes(size),
        free: formatBytes(free),
      });
    }
  }

  async function downloadDatabaseBackup() {
    if (!elements.databaseBackupDownload) return;
    elements.databaseBackupDownload.disabled = true;
    try {
      const { blob, response } = await requestBlob("/api/database/backup");
      const name = filenameFromHeader(response.headers.get("Content-Disposition"), "records.db");
      saveBlob(blob, name);
      showToast(t("backup_downloaded", { name }), "success");
    } catch (error) {
      showRequestError(error, t("backup_download_failed"));
    } finally {
      elements.databaseBackupDownload.disabled = false;
    }
  }

  async function restoreDatabaseBackup(file) {
    if (!file) return;

    const confirmed = await confirmAction({
      title: t("backup_restore_title"),
      text: t("backup_restore_confirm", { name: file.name }),
      confirmText: t("backup_restore"),
      cancelText: t("dialog_cancel"),
      danger: true,
    });
    if (!confirmed) return;

    try {
      await requestJson("/api/database/restore", {
        method: "POST",
        headers: { "Content-Type": "application/octet-stream" },
        body: file,
      });
      showToast(t("backup_restored"), "success");
      await loadRecords();
      await loadDatabaseStatus();
      if (state.recordsTab === "tables") {
        await loadRecordTables();
      }
    } catch (error) {
      showRequestError(error, t("backup_restore_failed"));
    }
  }

  async function saveRecord(event) {
    event.preventDefault();
    const payload = {
      name: elements.recordName.value.trim(),
      category: elements.recordCategory.value.trim(),
      quantity: Number(elements.recordQuantity.value) || 0,
      notes: elements.recordNotes.value.trim(),
    };

    const editingId = state.editingRecordId;
    try {
      if (editingId) {
        await requestJson(`/api/records/${editingId}`, {
          method: "PUT",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        showToast(t("toast_record_updated"), "success");
      } else {
        await requestJson("/api/records", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        showToast(t("toast_record_created"), "success");
      }
      resetRecordForm();
      await loadRecords();
    } catch (error) {
      showRequestError(error, t("toast_record_save_failed"));
    }
  }

  async function deleteRecord(record) {
    const confirmed = await confirmAction({
      title: t("confirm_delete_record_title"),
      text: t("confirm_delete_record", { name: record.name || "" }),
      confirmText: t("dialog_delete"),
      cancelText: t("dialog_cancel"),
      danger: true,
    });
    if (!confirmed) return;
    try {
      await requestJson(`/api/records/${record.id}`, { method: "DELETE" });
      if (state.editingRecordId === record.id) resetRecordForm();
      showToast(t("toast_record_deleted"), "success");
      await loadRecords();
    } catch (error) {
      showRequestError(error, t("toast_record_delete_failed"));
    }
  }

  /*
   * Tablas propias: el usuario define sus tablas con los campos que necesita
   * y guarda filas en ellas. Los campos viajan al dispositivo en el orden en
   * que se muestran, y el firmware los guarda en columnas generadas.
   */

  const RECORD_FIELD_TYPES = ["text", "number", "boolean", "date"];
  const RECORD_FIELD_TYPE_KEYS = {
    text: "custom_field_type_text",
    number: "custom_field_type_number",
    boolean: "custom_field_type_boolean",
    date: "custom_field_type_date",
  };
  const MAXIMUM_RECORD_TABLE_FIELDS = 8;

  function switchRecordsTab(tab) {
    state.recordsTab = tab === "tables" ? "tables" : "general";
    for (const button of elements.recordsTabs) {
      button.setAttribute("aria-selected", String(button.dataset.recordsTab === state.recordsTab));
    }
    elements.recordsGeneral.hidden = state.recordsTab !== "general";
    elements.recordsTables.hidden = state.recordsTab !== "tables";
    if (state.recordsTab === "tables") {
      loadRecordTables().catch((error) => showRequestError(error, t("custom_tables_load_failed")));
    }
  }

  function activeRecordTable() {
    return state.recordTables.find((table) => table.id === state.activeRecordTableId) || null;
  }

  function renderRecordTables(tables) {
    state.recordTables = tables;
    elements.recordTablesList.replaceChildren();

    if (!tables.length) {
      elements.recordTablesList.classList.add("is-empty");
      const empty = document.createElement("p");
      empty.className = "records-empty";
      empty.textContent = t("custom_tables_empty");
      elements.recordTablesList.append(empty);
      return;
    }

    elements.recordTablesList.classList.remove("is-empty");
    for (const definition of tables) {
      elements.recordTablesList.append(renderRecordTableCard(definition));
    }
  }

  function renderRecordTableCard(definition) {
    const card = document.createElement("article");
    card.className = "record-card";
    card.dataset.id = String(definition.id);
    if (definition.id === state.activeRecordTableId) {
      card.classList.add("is-active");
    }

    const header = document.createElement("div");
    header.className = "record-card-header";
    const titleGroup = document.createElement("div");
    titleGroup.className = "record-title-group";
    const title = document.createElement("strong");
    title.textContent = definition.name || "";
    const badges = document.createElement("span");
    badges.className = "record-badges";
    const fieldsBadge = document.createElement("span");
    fieldsBadge.className = "record-badge";
    fieldsBadge.textContent = t("custom_table_fields_count", {
      count: (definition.fields || []).length,
    });
    const rowsBadge = document.createElement("span");
    rowsBadge.className = "record-badge";
    rowsBadge.dataset.kind = "quantity";
    rowsBadge.textContent = t("custom_table_rows_count", {
      count: Number(definition.row_count) || 0,
    });
    badges.append(fieldsBadge, rowsBadge);
    titleGroup.append(title, badges);
    header.append(titleGroup);

    const actions = document.createElement("div");
    actions.className = "record-actions";
    actions.append(
      createButton("button button--quiet", t("custom_table_open"), () => selectRecordTable(definition)),
      createButton("button button--quiet", t("edit"), () => editRecordTable(definition)),
      createButton(
        "delete-button",
        "×",
        () => deleteRecordTable(definition),
        t("custom_table_delete_title", { name: definition.name || "" }),
      ),
    );
    header.append(actions);
    card.append(header);

    if (definition.description) {
      const description = document.createElement("p");
      description.className = "record-notes";
      description.textContent = definition.description;
      card.append(description);
    }
    return card;
  }

  async function loadRecordTables() {
    const payload = await requestJson("/api/record-tables");
    const tables = Array.isArray(payload?.tables) ? payload.tables : [];

    const active = tables.find((table) => table.id === state.activeRecordTableId);
    if (state.activeRecordTableId && !active) {
      state.activeRecordTableId = null;
      elements.recordRowsLayout.hidden = true;
      resetRecordRowForm();
    }
    renderRecordTables(tables);
    if (state.activeRecordTableId) {
      await loadRecordRows();
    }
  }

  async function selectRecordTable(definition) {
    state.activeRecordTableId = definition.id;
    state.recordRowsOffset = 0;
    elements.recordRowsLayout.hidden = false;
    elements.recordRowsTitle.textContent = t("custom_rows_of", { name: definition.name || "" });
    renderRecordTables(state.recordTables);
    try {
      await loadRecordRows();
    } catch (error) {
      showRequestError(error, t("custom_rows_load_failed"));
    }
  }

  async function loadRecordRows() {
    const tableId = state.activeRecordTableId;
    if (!tableId) return;
    const limit = state.recordRowsLimit;
    const offset = state.recordRowsOffset;
    const payload = await requestJson(
      `/api/record-tables/${tableId}/rows?limit=${limit}&offset=${offset}`,
    );
    const total = Number(payload?.total);
    state.recordRowsTotal = Number.isFinite(total) && total >= 0 ? total : 0;
    renderRecordRows(Array.isArray(payload?.rows) ? payload.rows : []);
  }

  function renderRecordRowsPagination() {
    const total = state.recordRowsTotal;
    const limit = state.recordRowsLimit;
    const offset = state.recordRowsOffset;
    const visible = state.recordRows.length;
    const first = total > 0 ? offset + 1 : 0;
    const last = offset + visible;
    const hasPrevious = offset > 0;
    const hasNext = last < total;

    elements.recordRowsPagination.hidden = total <= limit;
    elements.recordRowsPaginationInfo.textContent = t("custom_rows_page_info", {
      first,
      last,
      total,
    });
    elements.recordRowsPrevious.disabled = !hasPrevious;
    elements.recordRowsNext.disabled = !hasNext;
  }

  async function moveRecordRowsPage(delta) {
    const next = state.recordRowsOffset + delta * state.recordRowsLimit;
    if (next < 0) return;
    state.recordRowsOffset = next;
    try {
      await loadRecordRows();
    } catch (error) {
      state.recordRowsOffset = Math.max(0, next - delta * state.recordRowsLimit);
      try {
        await loadRecordRows();
      } catch (retryError) {
        showRequestError(retryError, t("custom_rows_load_failed"));
      }
    }
  }

  function formatRecordFieldValue(field, value) {
    if (!value) return "—";
    if (field?.type === "boolean") {
      return value === "true" ? t("custom_value_true") : t("custom_value_false");
    }
    return value;
  }

  function renderRecordRows(rows) {
    state.recordRows = rows;
    const definition = activeRecordTable();
    const fields = definition?.fields || [];

    elements.recordRowsHead.replaceChildren();
    elements.recordRowsBody.replaceChildren();
    elements.recordRowsEmpty.hidden = rows.length > 0;
    renderRecordRowsPagination();

    const headRow = document.createElement("tr");
    for (const field of fields) {
      const cell = document.createElement("th");
      cell.scope = "col";
      cell.textContent = field.name || "";
      headRow.append(cell);
    }
    const actionsHeader = document.createElement("th");
    actionsHeader.scope = "col";
    const actionsLabel = document.createElement("span");
    actionsLabel.className = "sr-only";
    actionsLabel.textContent = t("actions");
    actionsHeader.append(actionsLabel);
    headRow.append(actionsHeader);
    elements.recordRowsHead.append(headRow);

    for (const row of rows) {
      const line = document.createElement("tr");
      const values = Array.isArray(row.values) ? row.values : [];
      fields.forEach((field, index) => {
        const cell = document.createElement("td");
        cell.textContent = formatRecordFieldValue(field, values[index] ?? "");
        line.append(cell);
      });

      const actionsCell = document.createElement("td");
      const actions = document.createElement("div");
      actions.className = "record-actions";
      actions.append(
        createButton("button button--quiet", t("edit"), () => editRecordRow(row)),
        createButton(
          "delete-button",
          "×",
          () => deleteRecordRow(row),
          t("custom_row_delete_title", { id: row.id }),
        ),
      );
      actionsCell.append(actions);
      line.append(actionsCell);
      elements.recordRowsBody.append(line);
    }
  }

  function renderRecordTableFields() {
    elements.recordTableFields.replaceChildren();
    state.recordTableFields.forEach((field, index) => {
      const row = document.createElement("div");
      row.className = "table-field-row";

      const nameInput = document.createElement("input");
      nameInput.type = "text";
      nameInput.className = "table-field-name";
      nameInput.maxLength = 32;
      nameInput.placeholder = t("custom_field_name_placeholder");
      nameInput.value = field.name || "";
      nameInput.setAttribute("aria-label", t("custom_field_name"));
      nameInput.addEventListener("input", () => {
        state.recordTableFields[index].name = nameInput.value;
      });

      const typeSelect = document.createElement("select");
      typeSelect.className = "table-field-type";
      typeSelect.setAttribute("aria-label", t("custom_field_type"));
      for (const type of RECORD_FIELD_TYPES) {
        const option = document.createElement("option");
        option.value = type;
        option.textContent = t(RECORD_FIELD_TYPE_KEYS[type]);
        typeSelect.append(option);
      }
      typeSelect.value = field.type || "text";
      typeSelect.addEventListener("change", () => {
        state.recordTableFields[index].type = typeSelect.value;
      });

      const requiredLabel = document.createElement("label");
      requiredLabel.className = "table-field-required";
      const requiredInput = document.createElement("input");
      requiredInput.type = "checkbox";
      requiredInput.checked = Boolean(field.required);
      requiredInput.addEventListener("change", () => {
        state.recordTableFields[index].required = requiredInput.checked;
      });
      const requiredText = document.createElement("span");
      requiredText.textContent = t("custom_field_required");
      requiredLabel.append(requiredInput, requiredText);

      const removeButton = document.createElement("button");
      removeButton.type = "button";
      removeButton.className = "delete-button";
      removeButton.textContent = "×";
      removeButton.title = t("custom_field_remove");
      removeButton.setAttribute("aria-label", t("custom_field_remove"));
      removeButton.addEventListener("click", () => {
        state.recordTableFields.splice(index, 1);
        renderRecordTableFields();
      });

      row.append(nameInput, typeSelect, requiredLabel, removeButton);
      elements.recordTableFields.append(row);
    });
  }

  function resetRecordTableForm() {
    state.editingRecordTableId = null;
    state.recordTableFields = [{ name: "", type: "text", required: false }];
    elements.recordTableForm.reset();
    elements.recordTableFormTitle.textContent = t("custom_table_new_title");
    elements.cancelRecordTableEdit.hidden = true;
    renderRecordTableFields();
  }

  function editRecordTable(definition) {
    state.editingRecordTableId = definition.id;
    elements.recordTableName.value = definition.name || "";
    elements.recordTableDescription.value = definition.description || "";
    state.recordTableFields = (definition.fields || []).map((field) => ({
      name: field.name || "",
      type: field.type || "text",
      required: Boolean(field.required),
    }));
    elements.recordTableFormTitle.textContent = t("custom_table_edit_title", {
      name: definition.name || "",
    });
    elements.cancelRecordTableEdit.hidden = false;
    renderRecordTableFields();
    elements.recordTableName.focus();
  }

  async function saveRecordTable(event) {
    event.preventDefault();
    const name = elements.recordTableName.value.trim();
    const description = elements.recordTableDescription.value.trim();
    const fields = state.recordTableFields
      .map((field) => ({
        name: (field.name || "").trim(),
        type: field.type || "text",
        required: Boolean(field.required),
      }))
      .filter((field) => field.name.length > 0);

    if (!name) {
      showToast(t("custom_table_name_required"), "error");
      return;
    }
    if (!fields.length) {
      showToast(t("custom_table_fields_required"), "error");
      return;
    }

    const payload = { name, description, fields };
    const editingId = state.editingRecordTableId;
    try {
      if (editingId) {
        await requestJson(`/api/record-tables/${editingId}`, {
          method: "PUT",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        showToast(t("toast_custom_table_updated"), "success");
      } else {
        await requestJson("/api/record-tables", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        showToast(t("toast_custom_table_created"), "success");
      }
      resetRecordTableForm();
      await loadRecordTables();
    } catch (error) {
      showRequestError(error, t("toast_custom_table_save_failed"));
    }
  }

  async function deleteRecordTable(definition) {
    const confirmed = await confirmAction({
      title: t("custom_table_delete_title"),
      text: t("confirm_delete_custom_table", { name: definition.name || "" }),
      confirmText: t("dialog_delete"),
      cancelText: t("dialog_cancel"),
      danger: true,
    });
    if (!confirmed) return;
    try {
      await requestJson(`/api/record-tables/${definition.id}`, { method: "DELETE" });
      if (state.editingRecordTableId === definition.id) resetRecordTableForm();
      if (state.activeRecordTableId === definition.id) {
        state.activeRecordTableId = null;
        elements.recordRowsLayout.hidden = true;
        resetRecordRowForm();
      }
      showToast(t("toast_custom_table_deleted"), "success");
      await loadRecordTables();
    } catch (error) {
      showRequestError(error, t("toast_custom_table_delete_failed"));
    }
  }

  function renderRecordRowForm() {
    const definition = activeRecordTable();
    elements.recordRowFields.replaceChildren();
    if (!definition) return;

    const editing = state.editingRecordRowId
      ? state.recordRows.find((row) => row.id === state.editingRecordRowId)
      : null;
    const values = Array.isArray(editing?.values) ? editing.values : [];

    (definition.fields || []).forEach((field, index) => {
      const label = document.createElement("label");
      label.className = "field";
      const caption = document.createElement("span");
      caption.textContent = field.name || "";
      if (field.required) {
        const required = document.createElement("em");
        required.className = "field-required";
        required.textContent = "*";
        caption.append(required);
      }

      const input = document.createElement("input");
      input.className = "record-row-input";
      input.name = field.key || `campo-${index}`;
      if (field.type === "number") {
        input.type = "number";
        input.step = "any";
        input.inputMode = "decimal";
      } else if (field.type === "boolean") {
        input.type = "checkbox";
      } else if (field.type === "date") {
        input.type = "date";
      } else {
        input.type = "text";
        input.maxLength = 256;
      }

      if (field.type === "boolean") {
        input.checked = values[index] === "true";
      } else {
        input.value = values[index] ?? "";
      }

      label.append(caption, input);
      elements.recordRowFields.append(label);
    });
  }

  function resetRecordRowForm() {
    state.editingRecordRowId = null;
    elements.recordRowForm.reset();
    elements.recordRowFormTitle.textContent = t("custom_row_new_title");
    elements.cancelRecordRowEdit.hidden = true;
    renderRecordRowForm();
  }

  function showRecordRowForm() {
    elements.recordRowFormPanel.hidden = false;
    resetRecordRowForm();
  }

  function editRecordRow(row) {
    state.editingRecordRowId = row.id;
    elements.recordRowFormPanel.hidden = false;
    elements.recordRowFormTitle.textContent = t("custom_row_edit_title", { id: row.id });
    elements.cancelRecordRowEdit.hidden = false;
    renderRecordRowForm();
  }

  async function saveRecordRow(event) {
    event.preventDefault();
    const definition = activeRecordTable();
    if (!definition) return;

    const inputs = Array.from(elements.recordRowFields.querySelectorAll(".record-row-input"));
    const values = inputs.map((input) => {
      if (input.type === "checkbox") return input.checked ? "true" : "false";
      return input.value.trim();
    });

    const editingId = state.editingRecordRowId;
    try {
      if (editingId) {
        await requestJson(`/api/record-tables/${definition.id}/rows/${editingId}`, {
          method: "PUT",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ values }),
        });
        showToast(t("toast_custom_row_updated"), "success");
      } else {
        await requestJson(`/api/record-tables/${definition.id}/rows`, {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ values }),
        });
        showToast(t("toast_custom_row_created"), "success");
      }
      resetRecordRowForm();
      await loadRecordRows();
    } catch (error) {
      showRequestError(error, t("toast_custom_row_save_failed"));
    }
  }

  async function deleteRecordRow(row) {
    const confirmed = await confirmAction({
      title: t("custom_row_delete_title"),
      text: t("confirm_delete_custom_row", { id: row.id }),
      confirmText: t("dialog_delete"),
      cancelText: t("dialog_cancel"),
      danger: true,
    });
    if (!confirmed) return;
    try {
      await requestJson(`/api/record-tables/${state.activeRecordTableId}/rows/${row.id}`, {
        method: "DELETE",
      });
      if (state.editingRecordRowId === row.id) resetRecordRowForm();
      showToast(t("toast_custom_row_deleted"), "success");
      // Si la pagina actual se queda vacia, se vuelve a la anterior.
      if (state.recordRows.length === 1 && state.recordRowsOffset > 0) {
        state.recordRowsOffset = Math.max(0, state.recordRowsOffset - state.recordRowsLimit);
      }
      await loadRecordRows();
    } catch (error) {
      showRequestError(error, t("toast_custom_row_delete_failed"));
    }
  }

  async function loadLocale() {
    try {
      const payload = await requestJson("/api/settings/locale");
      if (SUPPORTED_LOCALES.includes(payload?.locale)) {
        setLocale(payload.locale);
      }
    } catch (_error) {
      // The panel keeps the cached language when the device is unreachable.
    }
    return state.locale;
  }

  // The name of the site is configured in the firmware (SITE_NAME in .env)
  // and shown in the title, the brand and the terminal banner.
  async function loadSiteName() {
    try {
      const payload = await requestJson("/api/settings/site");
      const name = typeof payload?.site_name === "string" ? payload.site_name.trim() : "";
      if (!name || name === state.site) return state.site;
      state.site = name;
      applyTranslations();
      renderLocalizedContent();
    } catch (_error) {
      // The panel keeps the default name when the device is unreachable.
    }
    return state.site;
  }

  async function saveLocale() {
    const locale = elements.localeSelect?.value;
    if (!locale || locale === state.locale) return;
    try {
      const payload = await requestJson("/api/settings/locale", {
        method: "PUT",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ locale }),
      });
      setLocale(SUPPORTED_LOCALES.includes(payload?.locale) ? payload.locale : locale);
      showToast(t("language_saved"), "success");
    } catch (error) {
      showRequestError(error, t("language_save_failed"));
      if (elements.localeSelect) {
        elements.localeSelect.value = state.locale;
      }
    }
  }

  function appendTerminalLine(text, kind = "output") {
    if (!elements.terminalOutput) return;
    const line = document.createElement("div");
    line.className = "terminal-line";
    line.dataset.kind = kind;
    line.textContent = text;
    elements.terminalOutput.append(line);
    elements.terminalOutput.scrollTop = elements.terminalOutput.scrollHeight;
  }

  function clearTerminalOutput() {
    if (!elements.terminalOutput) return;
    elements.terminalOutput.replaceChildren();
  }

  function renderTerminalCommands() {
    if (!elements.terminalCommands) return;
    elements.terminalCommands.replaceChildren();
    for (const command of state.terminalCommands) {
      const item = document.createElement("li");
      item.className = "terminal-command";

      const name = document.createElement("code");
      name.className = "terminal-command-name";
      name.textContent = command.name || "";

      const description = document.createElement("span");
      description.className = "terminal-command-description";
      description.textContent = command.description_key
        ? t(command.description_key)
        : (command.description || "");

      item.append(name, description);
      elements.terminalCommands.append(item);
    }
  }

  async function loadTerminalCommands() {
    try {
      const payload = await requestJson("/api/terminal");
      state.terminalCommands = Array.isArray(payload?.commands) ? payload.commands : [];
    } catch (_error) {
      state.terminalCommands = [];
    }
    renderTerminalCommands();
  }

  async function runTerminalCommand(command) {
    const line = command.trim();
    if (!line) return;

    state.terminalHistory.push(line);
    state.terminalHistoryIndex = state.terminalHistory.length;
    appendTerminalLine(`esp32> ${line}`, "command");

    try {
      const payload = await requestJson("/api/terminal", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ command: line }),
      });
      if (payload?.clear) {
        clearTerminalOutput();
      } else if (payload?.output) {
        appendTerminalLine(payload.output, payload.ok === false ? "error" : "output");
      }
    } catch (error) {
      appendTerminalLine(error?.message || t("terminal_request_failed"), "error");
    }
  }

  function submitTerminal(event) {
    event.preventDefault();
    if (!elements.terminalInput) return;
    const command = elements.terminalInput.value;
    elements.terminalInput.value = "";
    runTerminalCommand(command);
  }

  function recallTerminalHistory(step) {
    if (!state.terminalHistory.length || !elements.terminalInput) return;
    const next = state.terminalHistoryIndex + step;
    if (next < 0) {
      state.terminalHistoryIndex = state.terminalHistory.length;
      elements.terminalInput.value = "";
      return;
    }
    if (next >= state.terminalHistory.length) {
      state.terminalHistoryIndex = state.terminalHistory.length;
      elements.terminalInput.value = "";
      return;
    }
    state.terminalHistoryIndex = next;
    elements.terminalInput.value = state.terminalHistory[next] || "";
  }

  async function loadHealth() {
    const health = await requestJson("/api/health");
    state.lastHealth = health;
    renderHealth(health);
  }

  async function loadMetrics() {
    const metrics = await requestJson("/api/system");
    state.lastMetrics = metrics;
    renderMetrics(metrics);
  }

  // Pide al firmware que suelte la memoria que puede. El heap del ESP32 no se
  // encoge por si solo: si el firmware no recupera nada apreciable, el panel
  // ofrece reiniciar el dispositivo.
  async function freeMemory() {
    const button = elements.freeMemory;
    if (button) button.disabled = true;
    try {
      const result = await requestJson("/api/system/memory/free", { method: "POST" });
      const released = Number(result?.released || 0);
      const freeAfter = Number(result?.free_after || 0);
      if (result?.restart_advised) {
        showToast(t("memory_release_small", { released: formatBytes(released) }), "info");
        elements.restartDevice?.removeAttribute("hidden");
      } else {
        showToast(
          t("memory_released", {
            released: formatBytes(released),
            free: formatBytes(freeAfter),
          }),
          "success",
        );
      }
      await loadMetrics();
    } catch (error) {
      showRequestError(error, t("memory_release_failed"));
    } finally {
      if (button) button.disabled = false;
    }
  }

  // Reinicia el dispositivo: es la unica forma de recuperar del todo la
  // memoria que el heap del ESP32 ya no devuelve.
  async function restartDevice() {
    const confirmed = await confirmAction({
      title: t("restart_confirm_title"),
      text: t("restart_confirm_text"),
      confirmText: t("restart_confirm_button"),
      danger: true,
    });
    if (!confirmed) return;
    try {
      await requestJson("/api/system/restart", { method: "POST" });
      showToast(t("restarting"), "info");
      window.setTimeout(() => window.location.reload(), 6000);
    } catch (error) {
      showRequestError(error, t("restart_failed"));
    }
  }

  async function loadFiles() {
    const query = state.currentDirectory
      ? `?path=${encodeURIComponent(state.currentDirectory)}`
      : "";
    const payload = await requestJson(`/api/files${query}`);
    state.lastFiles = payload || {};
    renderFiles(state.lastFiles);
  }

  async function navigateToDirectory(path) {
    state.currentDirectory = path || "";
    try {
      await loadFiles();
    } catch (error) {
      showRequestError(error, t("folder_open_failed"));
    }
  }

  async function loadSchedules() {
    const payload = await requestJson("/api/schedules");
    renderSchedules(payload || {});
  }

  async function loadSchedulerSettings() {
    const settings = await requestJson("/api/scheduler/settings");
    state.timezoneOffsetMinutes = Number(settings?.timezone_offset_minutes ?? -180);
    elements.timezoneOffset.value = String(offsetMinutesToHours(state.timezoneOffsetMinutes));
  }

  function applyModuleStates(modules) {
    for (const descriptor of modules) {
      // Los modulos instalados en caliente tienen su propio estado y se
      // gestionan desde el catalogo, no desde el registro de modulos.
      if (descriptor?.origin === "installed") continue;
      if (typeof descriptor?.id === "string") {
        state.moduleStates[descriptor.id] = Boolean(descriptor.enabled);
      }
    }

    for (const item of elements.navItems) {
      const moduleId = item.dataset.navSection;
      item.hidden = !isModuleEnabled(moduleId);
    }

    elements.schedulerSettingsPanel.hidden = !isModuleEnabled("cron");

    if (!isModuleEnabled(state.activeModule)) {
      setActiveModule("settings", { updateUrl: true, skipLoad: true });
    }
  }

  function renderModuleList(modules) {
    elements.moduleList.replaceChildren();

    // The required modules (Settings) are always available: they are not
    // listed because there is no switch to offer. The installed packages are
    // listed in their own panel.
    const toggleable = modules.filter(
      (descriptor) => !descriptor?.required && descriptor?.origin !== "installed",
    );
    if (!toggleable.length) {
      const empty = document.createElement("p");
      empty.className = "schedule-empty";
      empty.textContent = t("no_modules");
      elements.moduleList.append(empty);
      return;
    }

    for (const descriptor of toggleable) {
      const label = moduleLabel(descriptor);
      const row = document.createElement("div");
      row.className = "module-row";

      const copy = document.createElement("div");
      copy.className = "module-row-copy";
      const title = document.createElement("strong");
      title.textContent = label;
      const hint = document.createElement("span");
      hint.textContent = descriptor.enabled ? t("module_active") : t("module_inactive");
      copy.append(title, hint);

      const control = document.createElement("label");
      control.className = "switch";
      const input = document.createElement("input");
      input.type = "checkbox";
      input.checked = Boolean(descriptor.enabled);
      input.dataset.moduleId = descriptor.id;
      input.setAttribute("aria-label", t("module_toggle_aria", { label }));
      const track = document.createElement("span");
      track.className = "switch-track";
      track.setAttribute("aria-hidden", "true");
      control.append(input, track);
      input.addEventListener("change", () =>
        toggleModule(descriptor.id, input.checked, label));

      row.append(copy, control);
      elements.moduleList.append(row);
    }
  }

  async function loadModules() {
    const payload = await requestJson("/api/modules");
    const modules = Array.isArray(payload?.modules) ? payload.modules : [];
    state.lastModules = modules;
    applyModuleStates(modules);
    renderModuleList(modules);
    return modules;
  }

  async function toggleModule(moduleId, enabled, label = moduleId) {
    const previousModule = state.activeModule;
    try {
      const payload = await requestJson("/api/modules", {
        method: "PUT",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ modules: { [moduleId]: enabled } }),
      });
      const modules = Array.isArray(payload?.modules) ? payload.modules : [];
      applyModuleStates(modules);
      renderModuleList(modules);
      if (state.activeModule !== previousModule) {
        loadModuleData(state.activeModule);
      }
      showToast(
        enabled ? t("toast_module_enabled", { label }) : t("toast_module_disabled", { label }),
        "success",
      );
    } catch (error) {
      showRequestError(error, t("toast_module_toggle_failed"));
      await loadModules().catch(() => {});
    }
  }

  // ---------------------------------------------------------------------
  // Secciones nativas (cameras, bluetooth)
  //
  // Son secciones del panel: su interfaz vive en index.html, app.css y
  // app.js. Para hablar con el firmware usan el runtime de acciones
  // (POST /api/modules/<id>/invoke) y guardan sus datos privados en el area
  // privada del firmware ("private/<id>/data"), fuera de la raiz web.
  // ---------------------------------------------------------------------

  // Ejecuta una accion del runtime de una seccion nativa y devuelve su
  // resultado.
  async function invokeNative(moduleId, action, params = {}) {
    // Un módulo desactivado no se consulta: el firmware respondería 403
    // (module_disabled) y el navegador lo anotaría como error en la consola.
    if (!isModuleEnabled(moduleId)) {
      const error = new Error(t("module_disabled"));
      error.code = "module_disabled";
      throw error;
    }
    const payload = await requestJson(`/api/modules/${encodeURIComponent(moduleId)}/invoke`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ action, params }),
    });
    // Una respuesta sin cuerpo (conexion cortada a mitad) llega como null:
    // antes se convertia en "{}" y el panel decia "respondio 0" ocultando el
    // motivo real.
    if (!payload) {
      const error = new Error(t("incomplete_response"));
      error.code = "incomplete_response";
      throw error;
    }
    return payload.result ?? {};
  }

  // Descarga un fichero de los datos privados de una seccion y lo devuelve
  // como URL de datos: el firmware no gasta memoria con imagenes grandes.
  async function fetchNativeAsset(path) {
    const { blob } = await requestBlob(`/api/files/download?path=${encodeURIComponent(path)}`);
    return blobToDataUrl(blob);
  }

  // -------------------------------------------------------------------------
  // Sección Cámaras IP
  //
  // El ESP32 no decodifica vídeo: descubre cámaras ONVIF, consulta sus
  // perfiles, guarda instantáneas y sondea los streams RTSP. La vista en
  // directo queda en el navegador.
  // -------------------------------------------------------------------------

  const cameraSection = (() => {
    const MODULE_ID = "cameras";
    const STORAGE_FILE = "cameras.json";
    const HOSTS_FILE = "allowed_hosts.json";
    const SNAPSHOT_FOLDER = "capturas";

    const ONVIF_DEVICE = "http://www.onvif.org/ver10/device/wsdl";
    // Los espacios de nombres se prueban de mas nuevo a mas viejo: la camara
    // declara los que ofrece en GetServices.
    const MEDIA_NAMESPACES = [
      "http://www.onvif.org/ver20/media/wsdl",
      "http://www.onvif.org/ver10/media/wsdl",
    ];
    const PTZ_NAMESPACES = [
      "http://www.onvif.org/ver20/ptz/wsdl",
      "http://www.onvif.org/ver10/ptz/wsdl",
    ];

    // Datos de la sesion en curso: servicios, perfiles y URLs RTSP por camara.
    const sessions = new Map();
    let cameras = [];
    let badgeState = "pending";

    const nodes = {
      form: document.querySelector("#camera-form"),
      type: document.querySelector("#camera-type"),
      name: document.querySelector("#camera-name"),
      url: document.querySelector("#camera-url"),
      user: document.querySelector("#camera-user"),
      password: document.querySelector("#camera-password"),
      hosts: document.querySelector("#camera-hosts"),
      grid: document.querySelector("#camera-grid"),
      empty: document.querySelector("#camera-empty"),
      status: document.querySelector("#camera-status"),
      badge: document.querySelector("#camera-badge"),
      reload: document.querySelector("#camera-reload"),
      discover: document.querySelector("#camera-discover"),
      deviceList: document.querySelector("#camera-device-list"),
    };

    function setStatus(message, kind = "info") {
      if (!nodes.status) return;
      nodes.status.textContent = message || "";
      nodes.status.dataset.kind = kind;
    }

    function setBadge(state, text) {
      badgeState = state;
      if (!nodes.badge) return;
      nodes.badge.dataset.state = state;
      nodes.badge.textContent = text;
    }

    // -------------------------------------------------------------------------
    // Utilidades
    // -------------------------------------------------------------------------

    // Entidades XML. Se construyen por concatenacion para que el codigo
    // fuente no dependa de literales con entidades HTML.
    const XML_AMP = String.fromCharCode(38);
    const XML_ENTITIES = {
      "&": XML_AMP + "amp;",
      "<": XML_AMP + "lt;",
      ">": XML_AMP + "gt;",
      '"': XML_AMP + "quot;",
      "'": XML_AMP + "apos;",
    };

    function escapeXml(text) {
      return String(text ?? "").replace(/[&<>"']/g, (character) => XML_ENTITIES[character]);
    }

    function utf8Bytes(text) {
      return Array.from(new TextEncoder().encode(String(text ?? "")));
    }

    function base64Bytes(bytes) {
      let binary = "";
      for (const byte of bytes) binary += String.fromCharCode(byte);
      return btoa(binary);
    }

    function concatBytes(...lists) {
      const result = [];
      for (const list of lists) {
        for (const byte of list) result.push(byte);
      }
      return result;
    }

    function randomBytes(count) {
      const bytes = new Uint8Array(count);
      if (window.crypto && typeof window.crypto.getRandomValues === "function") {
        window.crypto.getRandomValues(bytes);
        return Array.from(bytes);
      }
      for (let index = 0; index < count; index += 1) {
        bytes[index] = Math.floor(Math.random() * 256);
      }
      return Array.from(bytes);
    }

    // SHA-1 en JavaScript puro: crypto.subtle no existe en un contexto no
    // seguro (el panel servido por IP de la red local), y ONVIF necesita el
    // sello de WS-Security con SHA-1.
    function sha1(bytes) {
      const state = [0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0];
      const message = Array.from(bytes);
      const bitLength = message.length * 8;
      message.push(0x80);
      while (message.length % 64 !== 56) message.push(0);
      message.push(0, 0, 0, 0);
      message.push(
        (bitLength >>> 24) & 0xff,
        (bitLength >>> 16) & 0xff,
        (bitLength >>> 8) & 0xff,
        bitLength & 0xff,
      );

      for (let offset = 0; offset < message.length; offset += 64) {
        const words = new Array(80);
        for (let index = 0; index < 16; index += 1) {
          const position = offset + index * 4;
          words[index] =
            ((message[position] << 24) |
              (message[position + 1] << 16) |
              (message[position + 2] << 8) |
              message[position + 3]) >>>
            0;
        }
        for (let index = 16; index < 80; index += 1) {
          const value = words[index - 3] ^ words[index - 8] ^ words[index - 14] ^ words[index - 16];
          words[index] = ((value << 1) | (value >>> 31)) >>> 0;
        }

        let a = state[0];
        let b = state[1];
        let c = state[2];
        let d = state[3];
        let e = state[4];
        for (let index = 0; index < 80; index += 1) {
          let f;
          let k;
          if (index < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999;
          } else if (index < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1;
          } else if (index < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdc;
          } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6;
          }
          const temp =
            (((((a << 5) | (a >>> 27)) >>> 0) + f + e + k + words[index]) >>> 0);
          e = d;
          d = c;
          c = ((b << 30) | (b >>> 2)) >>> 0;
          b = a;
          a = temp;
        }
        state[0] = (state[0] + a) >>> 0;
        state[1] = (state[1] + b) >>> 0;
        state[2] = (state[2] + c) >>> 0;
        state[3] = (state[3] + d) >>> 0;
        state[4] = (state[4] + e) >>> 0;
      }

      const digest = [];
      for (const value of state) {
        digest.push(
          (value >>> 24) & 0xff,
          (value >>> 16) & 0xff,
          (value >>> 8) & 0xff,
          value & 0xff,
        );
      }
      return digest;
    }

    function slugify(text) {
      return (
        String(text || "camara")
          .toLowerCase()
          .replace(/[^a-z0-9]+/g, "-")
          .replace(/^-+|-+$/g, "")
          .slice(0, 32) || "camara"
      );
    }

    function hostOf(url) {
      try {
        return new URL(url).hostname.toLowerCase();
      } catch (_error) {
        return "";
      }
    }

    function findAll(xml, localName) {
      const result = [];
      const elements = xml.getElementsByTagName("*");
      for (let index = 0; index < elements.length; index += 1) {
        if (elements[index].localName === localName) result.push(elements[index]);
      }
      return result;
    }

    function findFirst(xml, localName) {
      const elements = findAll(xml, localName);
      return elements.length ? elements[0] : null;
    }

    function directChild(element, localName) {
      if (!element) return null;
      for (let index = 0; index < element.children.length; index += 1) {
        if (element.children[index].localName === localName) return element.children[index];
      }
      return null;
    }

    function textOf(element) {
      return element ? element.textContent.trim() : "";
    }

    // -------------------------------------------------------------------------
    // Almacenamiento privado de la sección
    // -------------------------------------------------------------------------

    async function readCameras() {
      try {
        const result = await invokeNative(MODULE_ID, "storage.read", { path: STORAGE_FILE });
        if (!result?.content) return [];
        const parsed = JSON.parse(result.content);
        return Array.isArray(parsed) ? parsed : [];
      } catch (error) {
        // Todavia no hay lista guardada: se empieza con una vacia. Cualquier
        // otro fallo se propaga para no pisar la lista existente al guardar.
        if (error?.code === "not_found") return [];
        throw error;
      }
    }

    async function writeCameras(list) {
      await invokeNative(MODULE_ID, "storage.write", {
        path: STORAGE_FILE,
        content: JSON.stringify(list),
      });
    }

    // Hosts a los que el ESP32 puede descargar instantaneas. El firmware solo
    // acepta los que estan en esta lista.
    async function readAllowedHosts() {
      try {
        const result = await invokeNative(MODULE_ID, "storage.read", { path: HOSTS_FILE });
        if (!result?.content) return [];
        const parsed = JSON.parse(result.content);
        return Array.isArray(parsed) ? parsed.filter((host) => typeof host === "string") : [];
      } catch (error) {
        // Todavia no hay lista guardada: se empieza con una vacia. Cualquier
        // otro fallo se propaga para no pisar la que ya estaba.
        if (error?.code === "not_found") return [];
        throw error;
      }
    }

    async function writeAllowedHosts(hosts) {
      await invokeNative(MODULE_ID, "storage.write", {
        path: HOSTS_FILE,
        content: JSON.stringify(hosts),
      });
    }

    // Anade un host a la lista de hosts permitidos si no estaba.
    async function ensureHostAllowed(host) {
      if (!host) return;
      let hosts = [];
      try {
        hosts = await readAllowedHosts();
      } catch (_error) {
        // Si la lista no se puede leer no se pisa: se deja como estaba.
        return;
      }
      if (hosts.includes(host)) return;
      hosts.push(host);
      await writeAllowedHosts(hosts);
      if (nodes.hosts) nodes.hosts.value = hosts.join(", ");
    }

    // -------------------------------------------------------------------------
    // ONVIF
    // -------------------------------------------------------------------------

    // Bloque WS-Security UsernameToken con PasswordDigest (SHA-1).
    function securityBlock(camera) {
      if (!camera.user) return "";
      const nonce = randomBytes(16);
      const created = new Date().toISOString();
      const digest = sha1(
        concatBytes(nonce, utf8Bytes(created), utf8Bytes(camera.password || "")),
      );
      return (
        '<Security s:mustUnderstand="1" ' +
        'xmlns:s="http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd">' +
        "<UsernameToken>" +
        `<Username>${escapeXml(camera.user)}</Username>` +
        '<Password Type="http://docs.oasis-open.org/wss/2004/01/' +
        'oasis-200401-wss-username-token-profile-1.0#PasswordDigest">' +
        `${base64Bytes(digest)}</Password>` +
        '<Nonce EncodingType="http://docs.oasis-open.org/wss/2004/01/' +
        'oasis-200401-wss-soap-message-security-1.0#Base64Binary">' +
        `${base64Bytes(nonce)}</Nonce>` +
        '<Created xmlns="http://docs.oasis-open.org/wss/2004/01/' +
        `oasis-200401-wss-wssecurity-utility-1.0.xsd">${created}</Created>` +
        "</UsernameToken></Security>"
      );
    }

    async function soapRequest(camera, serviceUrl, action, bodyXml) {
      const envelope =
        '<?xml version="1.0" encoding="UTF-8"?>' +
        '<SOAP-ENV:Envelope xmlns:SOAP-ENV="http://www.w3.org/2003/05/soap-envelope">' +
        `<SOAP-ENV:Header>${securityBlock(camera)}</SOAP-ENV:Header>` +
        `<SOAP-ENV:Body>${bodyXml}</SOAP-ENV:Body>` +
        "</SOAP-ENV:Envelope>";

      await ensureHostAllowed(hostOf(serviceUrl));

      const result = await invokeNative(MODULE_ID, "http.request", {
        url: serviceUrl,
        method: "POST",
        headers: {
          "Content-Type": `application/soap+xml; charset=utf-8; action="${action}"`,
          SOAPAction: `"${action}"`,
        },
        body: envelope,
      });

      const status = Number(result?.status || 0);
      if (status === 401 || status === 403) {
        throw new Error(t("cameras_error_http_auth"));
      }
      if (status < 200 || status >= 300) {
        throw new Error(t("cameras_error_status", { status, action: action.split("/").pop() }));
      }

      const body = typeof result?.body === "string" ? result.body : "";
      if (!body) throw new Error(t("cameras_error_empty_response"));

      const xml = new DOMParser().parseFromString(body, "application/xml");
      const fault = findFirst(xml, "Fault");
      if (fault) {
        const reason =
          textOf(findFirst(fault, "Reason")) ||
          textOf(findFirst(fault, "faultstring")) ||
          fault.textContent.trim();
        throw new Error(t("cameras_error_fault", { reason: reason.slice(0, 160) }));
      }
      return xml;
    }

    // Elige el primer servicio de la lista de espacios de nombres que declare
    // la camara (se prefiere la version mas nueva).
    function pickService(all, namespaces) {
      for (const namespace of namespaces) {
        const found = all.find((service) => service.namespace === namespace);
        if (found) return found;
      }
      return null;
    }

    // Servicios ONVIF de la camara: media (perfiles) y PTZ (movimiento).
    async function loadServices(camera) {
      const xml = await soapRequest(
        camera,
        camera.url,
        `${ONVIF_DEVICE}/GetServices`,
        '<GetServices xmlns="http://www.onvif.org/ver10/device/wsdl"/>',
      );
      const all = [];
      for (const service of findAll(xml, "Service")) {
        const namespace = textOf(directChild(service, "Namespace"));
        // La direccion del servicio llega como "XAddr" (ONVIF actual) o como
        // "ServiceURL" (versiones antiguas).
        const url =
          textOf(directChild(service, "XAddr")) || textOf(directChild(service, "ServiceURL"));
        if (namespace && url) all.push({ namespace, url });
      }
      return {
        all,
        media: pickService(all, MEDIA_NAMESPACES),
        ptz: pickService(all, PTZ_NAMESPACES),
      };
    }

    // Cuanta informacion util tiene un perfil: sirve para elegir, entre las
    // dos versiones del servicio de medios, la que viene mas completa.
    function profileScore(profile) {
      return (profile.encoding ? 2 : 0) + (profile.width ? 1 : 0) + (profile.height ? 1 : 0);
    }

    function parseProfiles(xml) {
      const profiles = [];
      for (const element of findAll(xml, "Profiles")) {
        const token = element.getAttribute("token") || element.getAttribute("Token");
        if (!token) continue;
        const encoder = directChild(element, "VideoEncoderConfiguration");
        const resolution = encoder ? directChild(encoder, "Resolution") : null;
        profiles.push({
          token,
          name: textOf(directChild(element, "Name")) || token,
          encoding: encoder
            ? textOf(directChild(encoder, "Encoding")) || textOf(directChild(encoder, "Name"))
            : "",
          width: resolution ? Number(textOf(directChild(resolution, "Width"))) || 0 : 0,
          height: resolution ? Number(textOf(directChild(resolution, "Height"))) || 0 : 0,
        });
      }
      return profiles;
    }

    async function loadProfiles(camera, services) {
      if (!services.media) throw new Error(t("cameras_error_no_media"));

      // Se consultan las versiones del servicio de medios que declare la
      // camara: la ver20 devuelve la lista de perfiles y la ver10 los detalles
      // (resolucion y codificador). Se queda con la version mas completa de
      // cada perfil.
      const candidates = [];
      for (const namespace of MEDIA_NAMESPACES) {
        const service = services.all.find((item) => item.namespace === namespace);
        if (service) candidates.push(service);
      }

      const merged = new Map();
      for (const service of candidates) {
        const xml = await soapRequest(
          camera,
          service.url,
          `${service.namespace}/GetProfiles`,
          `<GetProfiles xmlns="${service.namespace}"/>`,
        );
        for (const profile of parseProfiles(xml)) {
          const previous = merged.get(profile.token);
          if (!previous || profileScore(profile) > profileScore(previous)) {
            merged.set(profile.token, profile);
          }
        }
      }

      return Array.from(merged.values());
    }

    async function getStreamUri(camera, services, token) {
      const media = services.media;
      if (!media) throw new Error(t("cameras_error_no_media"));
      const body =
        `<GetStreamUri xmlns="${media.namespace}">` +
        "<StreamSetup><Stream>RTP-Unicast</Stream>" +
        "<Transport><Protocol>RTSP</Protocol></Transport></StreamSetup>" +
        `<ProfileToken>${escapeXml(token)}</ProfileToken></GetStreamUri>`;
      const xml = await soapRequest(
        camera,
        media.url,
        `${media.namespace}/GetStreamUri`,
        body,
      );
      return textOf(findFirst(xml, "Uri"));
    }

    async function getSnapshotUri(camera, services, token) {
      const media = services.media;
      if (!media) throw new Error(t("cameras_error_no_media"));
      const body =
        `<GetSnapshotUri xmlns="${media.namespace}">` +
        `<ProfileToken>${escapeXml(token)}</ProfileToken></GetSnapshotUri>`;
      const xml = await soapRequest(
        camera,
        media.url,
        `${media.namespace}/GetSnapshotUri`,
        body,
      );
      return textOf(findFirst(xml, "Uri"));
    }

    async function ptzMove(camera, services, token, action, velocity) {
      const ptz = services.ptz;
      if (!ptz) throw new Error(t("cameras_error_no_ptz"));

      let body = "";
      if (action === "ContinuousMove") {
        body =
          `<ContinuousMove xmlns="${ptz.namespace}">` +
          `<ProfileToken>${escapeXml(token)}</ProfileToken>` +
          "<Velocity>" +
          `<Pan>${velocity.pan || 0}</Pan>` +
          `<Tilt>${velocity.tilt || 0}</Tilt>` +
          `<Zoom>${velocity.zoom || 0}</Zoom>` +
          "</Velocity></ContinuousMove>";
      } else if (action === "ContinuousZoom") {
        body =
          `<ContinuousZoom xmlns="${ptz.namespace}">` +
          `<ProfileToken>${escapeXml(token)}</ProfileToken>` +
          `<Velocity><Zoom>${velocity.zoom || 0}</Zoom></Velocity></ContinuousZoom>`;
      } else {
        body =
          `<Stop xmlns="${ptz.namespace}">` +
          `<ProfileToken>${escapeXml(token)}</ProfileToken>` +
          "<Pan>false</Pan><Tilt>false</Tilt><Zoom>false</Zoom></Stop>";
      }
      await soapRequest(camera, ptz.url, `${ptz.namespace}/${action}`, body);
    }

    // -------------------------------------------------------------------------
    // RTSP
    // -------------------------------------------------------------------------

    async function probeRtsp(url, camera) {
      const result = await invokeNative(MODULE_ID, "camera.rtsp_probe", {
        url,
        user: camera?.user || "",
        password: camera?.password || "",
      });
      return result || {};
    }

    // Devuelve la URL RTSP de la camara. Para una camara ONVIF hay que
    // consultar los servicios y los perfiles: si la sesion todavia no tiene
    // una URL, se toma la del primer perfil de video.
    async function resolveStreamUri(camera) {
      if (camera.type === "rtsp") return camera.url;

      const session = sessions.get(camera.id) || {};
      if (session.streamUri) return session.streamUri;

      const services = session.services || (await loadServices(camera));
      const profiles = session.profiles || (await loadProfiles(camera, services));
      sessions.set(camera.id, { ...session, services, profiles });

      // El video lo consume el ESP32 (captura de fotograma o directo): se
      // prefiere el perfil mas ligero (el sub-stream de 640x360) frente al
      // principal de 720p, cuyo fotograma clave pesa tres veces mas.
      const lightest = [...profiles].sort((first, second) => {
        const firstPixels = first.width && first.height ? first.width * first.height : Infinity;
        const secondPixels = second.width && second.height ? second.width * second.height : Infinity;
        return firstPixels - secondPixels;
      });
      for (const profile of lightest) {
        const uri = await getStreamUri(camera, services, profile.token);
        if (!uri) continue;
        sessions.set(camera.id, { ...sessions.get(camera.id), streamUri: uri });
        return uri;
      }
      throw new Error(t("cameras_error_no_stream_uri"));
    }

    // -------------------------------------------------------------------------
    // Interfaz
    // -------------------------------------------------------------------------

    function typeLabel(type) {
      if (type === "onvif") return "ONVIF";
      if (type === "rtsp") return "RTSP";
      return "HTTP";
    }

    function showImage(frame, source) {
      frame.replaceChildren();
      const image = document.createElement("img");
      image.alt = t("cameras_image_alt");
      image.src = source;
      image.addEventListener("error", () => {
        frame.replaceChildren();
        const text = document.createElement("span");
        text.className = "camera-frame-empty";
        text.textContent = t("cameras_image_error");
        frame.append(text);
      });
      frame.append(image);
    }

    // Sustituye la imagen por el motivo del fallo: hay camaras que no
    // entregan instantaneas (su servicio HTTP responde con un error) y el
    // panel tiene que decirlo en vez de dejar "Sin imagen" a secas.
    function showFrameError(frame, message) {
      if (!frame) return;
      frame.replaceChildren();
      const text = document.createElement("span");
      text.className = "camera-frame-empty";
      text.textContent = message || t("cameras_no_image");
      frame.append(text);
    }

    function cameraUrl(camera) {
      const url = new URL(camera.url);
      if (camera.user) {
        url.username = camera.user;
        url.password = camera.password || "";
      }
      return url.toString();
    }

    function basicHeader(camera) {
      if (!camera.user) return null;
      const raw = `${camera.user}:${camera.password || ""}`;
      let binary = "";
      for (const byte of utf8Bytes(raw)) binary += String.fromCharCode(byte);
      return `Basic ${btoa(binary)}`;
    }

    // Las instantaneas guardadas no se gestionan desde el panel: se conserva
    // solo la ultima de cada camara. Si no, la flash se llena sin que el
    // usuario lo vea y las escrituras empiezan a fallar.
    async function pruneSnapshots(slug) {
      try {
        const result = await invokeNative(MODULE_ID, "storage.list", {
          path: SNAPSHOT_FOLDER,
        });
        const files = Array.isArray(result?.files) ? result.files : [];
        for (const file of files) {
          if (!file || file.directory) continue;
          const name = String(file.name || "");
          if (!name.startsWith(`${slug}-`) || !name.endsWith(".jpg")) continue;
          await invokeNative(MODULE_ID, "storage.delete", {
            path: `${SNAPSHOT_FOLDER}/${name}`,
          }).catch(() => {});
        }
      } catch (_error) {
        // Sin listado no se borra nada: el firmware avisara si no hay espacio.
      }
    }

    // El firmware guarda la respuesta en el almacenamiento privado de la
    // seccion. Si la camara responde con un error, no hay imagen que mostrar.
    async function downloadImage(camera, uri, fileName) {
      // El nombre es "<slug>-<marca de tiempo>.jpg": se borran las copias
      // anteriores de la misma camara antes de guardar la nueva.
      await pruneSnapshots(fileName.replace(/-\d+\.jpg$/, ""));
      const header = basicHeader(camera);
      const result = await invokeNative(MODULE_ID, "http.request", {
        url: uri,
        method: "GET",
        headers: header ? { Authorization: header } : {},
        binary: true,
        save_as: `${SNAPSHOT_FOLDER}/${fileName}`,
      });
      const status = Number(result?.status || 0);
      if (status && (status < 200 || status >= 300)) {
        throw new Error(t("cameras_error_snapshot_status", { status }));
      }
      if (!result?.saved_path) {
        throw new Error(t("cameras_error_snapshot_path"));
      }
      if (!Number(result?.size || 0)) {
        throw new Error(t("cameras_error_snapshot_empty"));
      }
      return result.saved_path;
    }

    // -------------------------------------------------------------------------
    // Vista previa: fotograma H.264 capturado por el ESP32
    // -------------------------------------------------------------------------

    // Descarga los bytes de un fichero del area privada de la seccion.
    async function fetchNativeBytes(path) {
      const { blob } = await requestBlob(`/api/files/download?path=${encodeURIComponent(path)}`);
      return new Uint8Array(await blob.arrayBuffer());
    }

    // Borra una captura H.264 de la seccion. El borrado es un extra: si
    // falla, el firmware se encarga de las capturas antiguas.
    function deleteNativeCapture(path) {
      const marker = "/data/";
      const index = path.lastIndexOf(marker);
      if (index < 0) return;
      const relative = path.slice(index + marker.length);
      invokeNative(MODULE_ID, "storage.delete", { path: relative }).catch(() => {});
    }

    // Separa los NAL de un fichero Annex-B (codigos de inicio 00 00 01).
    function splitAnnexB(bytes) {
      const units = [];
      let index = 0;
      let start = -1;
      let prefixLength = 0;
      while (index + 2 < bytes.length) {
        if (bytes[index] !== 0 || bytes[index + 1] !== 0) {
          index += 1;
          continue;
        }
        let codeLength = 0;
        if (bytes[index + 2] === 1) {
          codeLength = 3;
        } else if (bytes[index + 2] === 0 && index + 3 < bytes.length && bytes[index + 3] === 1) {
          codeLength = 4;
        }
        if (!codeLength) {
          index += 1;
          continue;
        }
        if (start >= 0 && index > start) {
          units.push(bytes.subarray(start + prefixLength, index));
        }
        start = index;
        prefixLength = codeLength;
        index += codeLength;
      }
      if (start >= 0 && start + prefixLength < bytes.length) {
        units.push(bytes.subarray(start + prefixLength));
      }
      return units;
    }

    // Lector de bits para el SPS (Exp-Golomb).
    function makeBitReader(bytes) {
      let position = 0;
      const readBit = () => {
        const byte = bytes[position >> 3];
        if (byte === undefined) throw new Error("SPS incompleto");
        const bit = (byte >> (7 - (position & 7))) & 1;
        position += 1;
        return bit;
      };
      const readBits = (count) => {
        let value = 0;
        for (let index = 0; index < count; index += 1) {
          value = (value << 1) | readBit();
        }
        return value;
      };
      const readUnsigned = () => {
        let zeros = 0;
        while (readBit() === 0) {
          zeros += 1;
          if (zeros > 32) throw new Error("SPS invalido");
        }
        if (!zeros) return 0;
        return (1 << zeros) - 1 + readBits(zeros);
      };
      const readSigned = () => {
        const value = readUnsigned();
        return value % 2 === 0 ? -(value / 2) : (value + 1) / 2;
      };
      return { readBit, readBits, readUnsigned, readSigned };
    }

    // Tamano del video segun el SPS (el SDP a veces no lo anuncia).
    function spsDimensions(sps) {
      const reader = makeBitReader(sps);
      reader.readBits(8);
      const profileIdc = reader.readBits(8);
      reader.readBits(8);
      reader.readBits(8);
      reader.readUnsigned();
      let chromaFormatIdc = 1;
      const highProfiles = [100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135];
      if (highProfiles.includes(profileIdc)) {
        chromaFormatIdc = reader.readUnsigned();
        if (chromaFormatIdc === 3) reader.readBit();
        reader.readUnsigned();
        reader.readUnsigned();
        reader.readBit();
        if (reader.readBit()) {
          const count = chromaFormatIdc !== 3 ? 8 : 12;
          for (let index = 0; index < count; index += 1) {
            if (!reader.readBit()) continue;
            const size = index < 6 ? 16 : 64;
            let last = 8;
            let next = 8;
            for (let item = 0; item < size; item += 1) {
              if (next !== 0) {
                next = (last + reader.readSigned() + 256) % 256;
              }
              if (next !== 0) last = next;
            }
          }
        }
      }
      reader.readUnsigned();
      const picOrderCntType = reader.readUnsigned();
      if (picOrderCntType === 0) {
        reader.readUnsigned();
      } else if (picOrderCntType === 1) {
        reader.readBit();
        reader.readSigned();
        reader.readSigned();
        const count = reader.readUnsigned();
        for (let index = 0; index < count; index += 1) reader.readSigned();
      }
      reader.readUnsigned();
      reader.readBit();
      const widthInMbs = reader.readUnsigned() + 1;
      const heightInUnits = reader.readUnsigned() + 1;
      const frameMbsOnly = reader.readBit();
      if (!frameMbsOnly) reader.readBit();
      reader.readBit();
      let cropLeft = 0;
      let cropRight = 0;
      let cropTop = 0;
      let cropBottom = 0;
      if (reader.readBit()) {
        cropLeft = reader.readUnsigned();
        cropRight = reader.readUnsigned();
        cropTop = reader.readUnsigned();
        cropBottom = reader.readUnsigned();
      }
      const cropUnitX = chromaFormatIdc === 0 ? 1 : 2;
      const cropUnitY = (chromaFormatIdc === 0 ? 1 : chromaFormatIdc === 1 ? 2 : 1) *
        (2 - frameMbsOnly);
      const width = widthInMbs * 16 - cropUnitX * (cropLeft + cropRight);
      const height = (2 - frameMbsOnly) * heightInUnits * 16 - cropUnitY * (cropTop + cropBottom);
      return { width, height };
    }

    // Descripcion avcC (AVCDecoderConfigurationRecord) que necesita el
    // decodificador del navegador.
    function buildAvcC(sps, pps) {
      const buffer = new Uint8Array(11 + sps.length + pps.length);
      let offset = 0;
      buffer[offset++] = 1; // configurationVersion
      buffer[offset++] = sps[1]; // AVCProfileIndication
      buffer[offset++] = sps[2]; // profile_compatibility
      buffer[offset++] = sps[3]; // AVCLevelIndication
      buffer[offset++] = 0xff; // longitudes de 4 bytes
      buffer[offset++] = 0xe1; // un conjunto de parametros
      buffer[offset++] = (sps.length >> 8) & 0xff;
      buffer[offset++] = sps.length & 0xff;
      buffer.set(sps, offset);
      offset += sps.length;
      buffer[offset++] = 1; // un PPS
      buffer[offset++] = (pps.length >> 8) & 0xff;
      buffer[offset++] = pps.length & 0xff;
      buffer.set(pps, offset);
      return buffer;
    }

    // Codec del fotograma ("avc1.42E01F").
    function avcCodecString(sps) {
      const hex = (value) => value.toString(16).padStart(2, "0").toUpperCase();
      return `avc1.${hex(sps[1])}${hex(sps[2])}${hex(sps[3])}`;
    }

    // Empaquetado MP4 de un solo fotograma --------------------------------
    // WebCodecs solo existe en contextos seguros (HTTPS o localhost), pero el
    // decodificador nativo de <video> no tiene esa restriccion. Para que la
    // vista previa funcione por HTTP en la red local se empaqueta el
    // fotograma (SPS, PPS e IDR) como un MP4 de una sola muestra.

    function concatenateBytes(parts) {
      let total = 0;
      for (const part of parts) total += part.length;
      const output = new Uint8Array(total);
      let offset = 0;
      for (const part of parts) {
        output.set(part, offset);
        offset += part.length;
      }
      return output;
    }

    function uint16(value) {
      return Uint8Array.from([(value >> 8) & 0xff, value & 0xff]);
    }

    function uint32(value) {
      return Uint8Array.from([
        (value >>> 24) & 0xff,
        (value >> 16) & 0xff,
        (value >> 8) & 0xff,
        value & 0xff,
      ]);
    }

    function mp4Box(type, ...parts) {
      const payload = concatenateBytes(parts);
      return concatenateBytes([
        uint32(payload.length + 8),
        new TextEncoder().encode(type),
        payload,
      ]);
    }

    function mp4FullBox(type, version, flags, ...parts) {
      return mp4Box(
        type,
        Uint8Array.from([
          version,
          (flags >> 16) & 0xff,
          (flags >> 8) & 0xff,
          flags & 0xff,
        ]),
        ...parts,
      );
    }

    // MP4 minimo (ftyp + moov + mdat) con el IDR como unica muestra.
    function buildSingleFrameMp4(sps, pps, slices, width, height) {
      const displayWidth = width > 0 ? width : 640;
      const displayHeight = height > 0 ? height : 360;

      let sampleSize = 0;
      for (const slice of slices) sampleSize += slice.length + 4;
      const sample = new Uint8Array(sampleSize);
      let writeOffset = 0;
      for (const slice of slices) {
        sample[writeOffset++] = (slice.length >> 24) & 0xff;
        sample[writeOffset++] = (slice.length >> 16) & 0xff;
        sample[writeOffset++] = (slice.length >> 8) & 0xff;
        sample[writeOffset++] = slice.length & 0xff;
        sample.set(slice, writeOffset);
        writeOffset += slice.length;
      }

      const avc1 = mp4Box(
        "avc1",
        new Uint8Array(6), // reserved
        uint16(1), // data_reference_index
        uint16(0), uint16(0), uint32(0), uint32(0), uint32(0),
        uint16(displayWidth), uint16(displayHeight),
        uint32(0x00480000), uint32(0x00480000), // 72 ppp
        uint32(0),
        uint16(1), // frame_count
        new Uint8Array(32), // compressorname
        uint16(0x0018), // depth
        uint16(0xffff), // pre_defined
        mp4Box("avcC", buildAvcC(sps, pps)),
      );

      const matrix = concatenateBytes([
        uint32(0x00010000), uint32(0), uint32(0),
        uint32(0), uint32(0x00010000), uint32(0),
        uint32(0), uint32(0), uint32(0x40000000),
      ]);
      const timescale = 1000;
      // Una hora de duracion: el fotograma se queda a la vista sin llegar al
      // final de la reproduccion.
      const duration = 3600000;

      const ftyp = mp4Box(
        "ftyp",
        new TextEncoder().encode("isom"),
        uint32(512),
        new TextEncoder().encode("isomiso2avc1mp41"),
      );
      const mvhd = mp4FullBox(
        "mvhd", 0, 0,
        uint32(0), uint32(0), uint32(timescale), uint32(duration),
        uint32(0x00010000), uint16(0x0100), uint16(0), uint32(0), uint32(0),
        matrix, new Uint8Array(24), uint32(2),
      );
      const tkhd = mp4FullBox(
        "tkhd", 0, 3,
        uint32(0), uint32(0), uint32(1), uint32(0), uint32(duration),
        uint32(0), uint32(0), uint16(0), uint16(0), uint16(0), uint16(0),
        matrix, uint32(displayWidth * 65536), uint32(displayHeight * 65536),
      );
      const mdhd = mp4FullBox(
        "mdhd", 0, 0,
        uint32(0), uint32(0), uint32(timescale), uint32(duration),
        uint16(0x55c4), uint16(0), // idioma "und"
      );
      const hdlr = mp4FullBox(
        "hdlr", 0, 0,
        uint32(0), new TextEncoder().encode("vide"), new Uint8Array(12),
        new TextEncoder().encode("VideoHandler\0"),
      );
      const vmhd = mp4FullBox("vmhd", 0, 1, uint16(0), uint16(0), uint16(0), uint16(0));
      const dinf = mp4Box("dinf", mp4FullBox("dref", 0, 0, uint32(1), mp4FullBox("url ", 0, 1)));
      const stsd = mp4FullBox("stsd", 0, 0, uint32(1), avc1);
      const stts = mp4FullBox("stts", 0, 0, uint32(1), uint32(1), uint32(duration));
      const stsc = mp4FullBox("stsc", 0, 0, uint32(1), uint32(1), uint32(1), uint32(1));
      const stsz = mp4FullBox("stsz", 0, 0, uint32(0), uint32(1), uint32(sample.length));

      // El stco necesita la posicion final de los datos y el moov depende de
      // el: se construye una vez con offset 0 (el stco ocupa siempre lo
      // mismo) para medir y otra vez con el offset correcto.
      const buildMoov = (chunkOffset) =>
        mp4Box(
          "moov",
          mvhd,
          mp4Box(
            "trak",
            tkhd,
            mp4Box(
              "mdia",
              mdhd,
              hdlr,
              mp4Box(
                "minf",
                vmhd,
                dinf,
                mp4Box(
                  "stbl",
                  stsd, stts, stsc, stsz,
                  mp4FullBox("stco", 0, 0, uint32(1), uint32(chunkOffset)),
                ),
              ),
            ),
          ),
        );
      const moovLength = buildMoov(0).length;
      const moov = buildMoov(ftyp.length + moovLength + 8);
      return concatenateBytes([ftyp, moov, mp4Box("mdat", sample)]);
    }

    // El navegador puede reproducir H.264 con el decodificador nativo de
    // <video>, que no necesita contexto seguro.
    function canPlayNativeVideo() {
      const video = document.createElement("video");
      return typeof video.canPlayType === "function" &&
        Boolean(video.canPlayType('video/mp4; codecs="avc1.42E01E"'));
    }

    // Pinta el fotograma con el decodificador nativo de <video>. Devuelve
    // false si el navegador no admite H.264 en MP4 (por ejemplo, una build de
    // Chromium sin codecs propietarios).
    async function showNativePreview(frame, sps, pps, slices, width, height) {
      if (typeof URL.createObjectURL !== "function") return false;
      const video = document.createElement("video");
      const codec = avcCodecString(sps);
      const canPlay = typeof video.canPlayType === "function" &&
        video.canPlayType(`video/mp4; codecs="${codec}"`);
      if (!canPlay) return false;

      const source = URL.createObjectURL(
        new Blob([buildSingleFrameMp4(sps, pps, slices, width, height)], { type: "video/mp4" }),
      );
      const previous = frame.querySelector ? frame.querySelector("video.camera-preview") : null;
      if (previous && String(previous.src).startsWith("blob:")) {
        URL.revokeObjectURL(previous.src);
      }
      video.className = "camera-preview";
      video.muted = true;
      video.playsInline = true;
      video.preload = "auto";
      frame.replaceChildren(video);
      video.src = source;
      // La reproduccion no se espera: el fotograma se pinta con readyState 2
      // aunque el navegador no llegue a arrancar la reproduccion (politica de
      // autoplay). El error de play() no interesa.
      video.play().catch(() => {});

      // Se sondea readyState en vez de esperar solo eventos: un evento que
      // llega antes de enganchar el listener (o que el navegador no emite)
      // dejaba la vista previa esperando hasta el tiempo maximo.
      const deadline = Date.now() + 8000;
      while (Date.now() < deadline && video.readyState < 2 && !video.error) {
        await new Promise((resolve) => window.setTimeout(resolve, 200));
      }
      if (video.error) {
        // MediaError: 3 = error de decodificacion, 4 = formato no admitido.
        throw new Error(`${t("cameras_error_preview_decode")} (${codec}, ${video.error.code})`);
      }
      if (video.readyState < 2) {
        // readyState/networkState: 0-1 = sin datos o solo metadatos,
        // networkState 3 = el navegador rechazo el origen en silencio.
        throw new Error(
          `${t("cameras_error_preview_decode")} (${codec}, timeout, ` +
            `${video.readyState}/${video.networkState})`,
        );
      }
      return true;
    }

    // Motivo por el que la vista previa no puede funcionar en este navegador
    // (cadena vacia si puede). WebCodecs solo se expone en contextos seguros:
    // por la IP de la LAN (HTTP) el navegador no define VideoDecoder, y el
    // motivo real es que falta HTTPS, no que el navegador no lo admita.
    function previewUnavailableReason() {
      if (typeof VideoDecoder !== "undefined") return "";
      if (!window.isSecureContext) return t("cameras_preview_insecure");
      return t("cameras_preview_unsupported");
    }

    // Pinta el fotograma decodificado en el recuadro de la camara.
    async function showPreview(frame, bytes, info) {
      const units = splitAnnexB(bytes);
      // El fichero puede traer los conjuntos de parametros del SDP y los del
      // propio stream: el ultimo SPS/PPS es el que describe el fotograma.
      let sps = null;
      let pps = null;
      const slices = [];
      for (const unit of units) {
        if (!unit.length) continue;
        const type = unit[0] & 0x1f;
        if (type === 7) sps = unit;
        else if (type === 8) pps = unit;
        else if (type === 5) slices.push(unit);
      }
      if (!sps || !pps || !slices.length) {
        throw new Error(t("cameras_error_preview_decode"));
      }

      let width = Number(info?.width || 0);
      let height = Number(info?.height || 0);
      try {
        const dimensions = spsDimensions(sps);
        if (dimensions.width > 0 && dimensions.height > 0) {
          width = dimensions.width;
          height = dimensions.height;
        }
      } catch (_error) {
        // El SPS no se pudo leer: se usan las medidas del firmware.
      }

      // Sin WebCodecs (contexto no seguro) se prueba el decodificador nativo
      // de <video>, que no exige contexto seguro.
      if (typeof VideoDecoder === "undefined") {
        if (await showNativePreview(frame, sps, pps, slices, width, height)) return;
        throw new Error(previewUnavailableReason());
      }

      // WebCodecs espera los NAL con su longitud delante (formato AVCC).
      let total = 0;
      for (const slice of slices) total += slice.length + 4;
      const payload = new Uint8Array(total);
      let offset = 0;
      for (const slice of slices) {
        payload[offset++] = (slice.length >> 24) & 0xff;
        payload[offset++] = (slice.length >> 16) & 0xff;
        payload[offset++] = (slice.length >> 8) & 0xff;
        payload[offset++] = slice.length & 0xff;
        payload.set(slice, offset);
        offset += slice.length;
      }

      const config = {
        codec: avcCodecString(sps),
        description: buildAvcC(sps, pps),
        optimizeForLatency: true,
      };
      if (width > 0 && height > 0) {
        config.codedWidth = width;
        config.codedHeight = height;
      }

      const canvas = document.createElement("canvas");
      canvas.className = "camera-preview";
      const context = canvas.getContext ? canvas.getContext("2d") : null;
      let painted = false;
      let failure = null;

      const decoder = new VideoDecoder({
        output: (videoFrame) => {
          canvas.width = videoFrame.displayWidth || canvas.width || width || 640;
          canvas.height = videoFrame.displayHeight || canvas.height || height || 360;
          if (context) {
            context.drawImage(videoFrame, 0, 0, canvas.width, canvas.height);
          }
          videoFrame.close();
          painted = true;
        },
        error: (error) => {
          failure = error;
        },
      });
      try {
        decoder.configure(config);
        decoder.decode(new EncodedVideoChunk({ type: "key", timestamp: 0, data: payload }));
        await decoder.flush();
      } catch (error) {
        failure = error;
      } finally {
        try {
          decoder.close();
        } catch (_error) {
          // El decodificador ya estaba cerrado: no pasa nada.
        }
      }
      if (failure || !painted) {
        console.error("camera preview decode failed", failure);
        const detail = failure?.message ? ` (${failure.message})` : "";
        throw new Error(t("cameras_error_preview_decode") + detail);
      }

      frame.replaceChildren(canvas);
    }

    // Respaldo cuando el navegador no puede decodificar H.264: se pide una
    // instantanea JPEG por ONVIF (GetSnapshotUri) y se devuelve como URL de
    // datos. Cadena vacia si la camara no la entrega.
    async function fetchSnapshotPreview(camera) {
      if (camera.type !== "onvif") return "";
      const session = sessions.get(camera.id) || {};
      const services = session.services || (await loadServices(camera));
      const profiles = session.profiles || (await loadProfiles(camera, services));
      sessions.set(camera.id, { ...session, services, profiles });
      for (const profile of profiles) {
        const uri = await getSnapshotUri(camera, services, profile.token);
        if (!uri) continue;
        const saved = await downloadImage(
          camera,
          uri,
          `${slugify(camera.name || camera.url)}-${Date.now()}.jpg`,
        );
        return await fetchNativeAsset(saved);
      }
      return "";
    }

    // Pinta en el recuadro un fotograma del stream de la camara: el ESP32
    // captura un fotograma clave H.264 y el navegador lo decodifica. Si el
    // navegador no puede, se intenta la instantanea JPEG de la camara. Con
    // "quiet" no toca la barra de estado (la usa el boton de instantanea).
    async function showCameraPreview(frame, camera, { quiet = false } = {}) {
      const status = (message, kind) => {
        if (!quiet) setStatus(message, kind);
      };
      // WebCodecs solo existe en contextos seguros, pero el decodificador
      // nativo de <video> tambien sirve.
      const canDecode = typeof VideoDecoder !== "undefined" || canPlayNativeVideo();
      let capturePath = "";
      try {
        if (!canDecode) {
          const snapshot = await fetchSnapshotPreview(camera);
          if (!snapshot) throw new Error(previewUnavailableReason());
          showImage(frame, snapshot);
          status(t("cameras_status_preview_snapshot", { name: camera.name }), "ok");
          return true;
        }
        const uri = await resolveStreamUri(camera);
        const result = await invokeNative(MODULE_ID, "camera.capture", {
          url: uri,
          user: camera.user || "",
          password: camera.password || "",
          name: slugify(camera.name || camera.url),
        });
        if (!result?.path) throw new Error(t("cameras_error_preview_failed"));
        capturePath = result.path;
        const bytes = await fetchNativeBytes(result.path);
        await showPreview(frame, bytes, result);
        status(
          t("cameras_status_preview_done", {
            name: camera.name,
            size: formatBytes(result.bytes || bytes.length),
          }),
          "ok",
        );
        return true;
      } catch (error) {
        // El navegador puede aceptar el MP4 y fallar al decodificarlo: si la
        // camara entrega una instantanea, se muestra al menos eso.
        const snapshot = await fetchSnapshotPreview(camera).catch(() => "");
        if (snapshot) {
          showImage(frame, snapshot);
          status(t("cameras_status_preview_snapshot", { name: camera.name }), "ok");
          return true;
        }
        if (!quiet) {
          showFrameError(frame, error?.message);
          status(error?.message || t("cameras_error_preview_failed"), "error");
        }
        return false;
      } finally {
        // El fotograma ya esta (o no) en el navegador: la captura se borra
        // siempre para no ocupar espacio entre previsualizaciones.
        if (capturePath) deleteNativeCapture(capturePath);
      }
    }

    // -------------------------------------------------------------------------
    // Directo: el ESP32 reenvia los paquetes RTP por UDP y el navegador
    // reensambla el H.264 y lo reproduce con Media Source Extensions.
    // -------------------------------------------------------------------------

    // Base64 -> bytes (conjuntos de parametros que anuncia el SDP).
    function base64ToBytes(text) {
      const binary = atob(text);
      const bytes = new Uint8Array(binary.length);
      for (let index = 0; index < binary.length; index += 1) {
        bytes[index] = binary.charCodeAt(index);
      }
      return bytes;
    }

    // Cabecera RTP (RFC 3550): devuelve la carga H.264 y los datos de la
    // trama, o null si el paquete no sirve.
    function parseRtpPacket(packet) {
      if (packet.length < 13) return null;
      const first = packet[0];
      let offset = 12 + (first & 0x0f) * 4;
      if ((first & 0x10) !== 0) {
        if (packet.length < offset + 4) return null;
        offset += 4 + (((packet[offset + 2] << 8) | packet[offset + 3]) * 4);
      }
      if (packet.length <= offset) return null;
      return {
        marker: (packet[1] & 0x80) !== 0,
        timestamp: ((packet[4] << 24) | (packet[5] << 16) | (packet[6] << 8) | packet[7]) >>> 0,
        payload: packet.subarray(offset),
      };
    }

    // Deshace el empaquetado RTP del H.264 (RFC 6184): NAL simples, agregados
    // STAP-A y fragmentos FU-A. Con perdida de paquetes (UDP) un FU-A
    // incompleto se descarta en cuanto empieza otro.
    class H264Depacketizer {
      constructor() {
        this.parts = null;
        this.timestamp = 0;
      }

      push(payload, timestamp, output) {
        if (!payload.length) return;
        const type = payload[0] & 0x1f;
        if (type === 24) {
          let offset = 1;
          while (offset + 2 <= payload.length) {
            const size = (payload[offset] << 8) | payload[offset + 1];
            offset += 2;
            if (size === 0 || offset + size > payload.length) break;
            output.push(payload.subarray(offset, offset + size));
            offset += size;
          }
          return;
        }
        if (type === 28) {
          if (payload.length < 3) return;
          const header = payload[1];
          if (header & 0x80) {
            this.parts = [Uint8Array.of((payload[0] & 0xe0) | (header & 0x1f))];
            this.timestamp = timestamp;
          }
          if (!this.parts || this.timestamp !== timestamp) return;
          this.parts.push(payload.subarray(2));
          if (header & 0x40) {
            let total = 0;
            for (const part of this.parts) total += part.length;
            const nal = new Uint8Array(total);
            let offset = 0;
            for (const part of this.parts) {
              nal.set(part, offset);
              offset += part.length;
            }
            this.parts = null;
            output.push(nal);
          }
          return;
        }
        output.push(payload);
      }
    }

    // Segmento de inicializacion fMP4 del directo: ftyp + moov con el avcC y
    // la caja mvex que exige MSE.
    function buildLiveInit(sps, pps, width, height) {
      const displayWidth = width > 0 ? width : 640;
      const displayHeight = height > 0 ? height : 360;
      const timescale = 90000;
      const avc1 = mp4Box(
        "avc1",
        new Uint8Array(6),
        uint16(1),
        uint16(0), uint16(0), uint32(0), uint32(0), uint32(0),
        uint16(displayWidth), uint16(displayHeight),
        uint32(0x00480000), uint32(0x00480000),
        uint32(0),
        uint16(1),
        new Uint8Array(32),
        uint16(0x0018),
        uint16(0xffff),
        mp4Box("avcC", buildAvcC(sps, pps)),
      );
      const matrix = concatenateBytes([
        uint32(0x00010000), uint32(0), uint32(0),
        uint32(0), uint32(0x00010000), uint32(0),
        uint32(0), uint32(0), uint32(0x40000000),
      ]);
      const ftyp = mp4Box(
        "ftyp",
        new TextEncoder().encode("isom"),
        uint32(512),
        new TextEncoder().encode("isomiso2avc1mp41"),
      );
      const mvhd = mp4FullBox(
        "mvhd", 0, 0,
        uint32(0), uint32(0), uint32(timescale), uint32(0),
        uint32(0x00010000), uint16(0x0100), uint16(0), uint32(0), uint32(0),
        matrix, new Uint8Array(24), uint32(2),
      );
      const tkhd = mp4FullBox(
        "tkhd", 0, 3,
        uint32(0), uint32(0), uint32(1), uint32(0), uint32(0),
        uint32(0), uint32(0), uint16(0), uint16(0), uint16(0), uint16(0),
        matrix, uint32(displayWidth * 65536), uint32(displayHeight * 65536),
      );
      const mdhd = mp4FullBox(
        "mdhd", 0, 0,
        uint32(0), uint32(0), uint32(timescale), uint32(0),
        uint16(0x55c4), uint16(0),
      );
      const hdlr = mp4FullBox(
        "hdlr", 0, 0,
        uint32(0), new TextEncoder().encode("vide"), new Uint8Array(12),
        new TextEncoder().encode("VideoHandler\0"),
      );
      const vmhd = mp4FullBox("vmhd", 0, 1, uint16(0), uint16(0), uint16(0), uint16(0));
      const dinf = mp4Box("dinf", mp4FullBox("dref", 0, 0, uint32(1), mp4FullBox("url ", 0, 1)));
      const stsd = mp4FullBox("stsd", 0, 0, uint32(1), avc1);
      const trex = mp4FullBox(
        "trex", 0, 0,
        uint32(1), uint32(1), uint32(4500), uint32(0), uint32(0),
      );
      return concatenateBytes([
        ftyp,
        mp4Box(
          "moov",
          mvhd,
          mp4Box(
            "trak",
            tkhd,
            mp4Box(
              "mdia",
              mdhd,
              hdlr,
              mp4Box(
                "minf",
                vmhd,
                dinf,
                mp4Box(
                  "stbl",
                  stsd,
                  mp4FullBox("stts", 0, 0, uint32(0)),
                  mp4FullBox("stsc", 0, 0, uint32(0)),
                  mp4FullBox("stsz", 0, 0, uint32(0), uint32(0)),
                  mp4FullBox("stco", 0, 0, uint32(0)),
                ),
              ),
            ),
          ),
          mp4Box("mvex", trex),
        ),
      ]);
    }

    // Fragmento fMP4 (moof + mdat) con una muestra: una unidad de acceso.
    function buildLiveFragment(sequence, decodeTime, duration, sample, isKey) {
      const sampleFlags = isKey ? 0x02000000 : 0x01010000;
      const buildMoof = (dataOffset) =>
        mp4Box(
          "moof",
          mp4FullBox("mfhd", 0, 0, uint32(sequence)),
          mp4Box(
            "traf",
            // tfhd con default-base-is-moof: las direcciones se refieren al
            // principio del moof.
            mp4FullBox("tfhd", 0, 0x020000, uint32(1)),
            mp4FullBox(
              "tfdt", 1, 0,
              uint32(Math.floor(decodeTime / 0x100000000) >>> 0),
              uint32(decodeTime >>> 0),
            ),
            mp4FullBox(
              "trun", 0, 0x000701, uint32(1), uint32(dataOffset),
              uint32(duration), uint32(sample.length), uint32(sampleFlags),
            ),
          ),
        );
      const moofLength = buildMoof(0).length;
      const moof = buildMoof(moofLength + 8);
      return concatenateBytes([moof, mp4Box("mdat", sample)]);
    }

    // Directo activo: solo hay uno a la vez (el ESP32 atiende una sesion RTSP
    // de video).
    let stopActiveLive = null;

    // Abre el directo de una camara en el recuadro. Devuelve una funcion para
    // detenerlo; `onEnd` avisa cuando termina (por error o por parada).
    async function startLivePreview(frame, camera, onEnd) {
      if (typeof MediaSource === "undefined") {
        throw new Error(t("cameras_error_live_unsupported"));
      }
      if (stopActiveLive) stopActiveLive();
      const uri = await resolveStreamUri(camera);
      const mediaSource = new MediaSource();
      const video = document.createElement("video");
      video.className = "camera-preview camera-live";
      video.muted = true;
      video.playsInline = true;
      const objectUrl = URL.createObjectURL(mediaSource);
      video.src = objectUrl;
      frame.replaceChildren(video);
      video.play().catch(() => {});
      await new Promise((resolve) => {
        mediaSource.addEventListener("sourceopen", resolve, { once: true });
      });

      const controller = new AbortController();
      const state = {
        stopped: false,
        error: null,
        appended: 0,
        sourceBuffer: null,
        queue: [],
        sps: null,
        pps: null,
        firstTimestamp: null,
        lastTimestamp: null,
        sequence: 0,
        auTimestamp: null,
        auNals: [],
      };

      const pump = () => {
        const sourceBuffer = state.sourceBuffer;
        if (!sourceBuffer || sourceBuffer.updating || !state.queue.length) return;
        const next = state.queue.shift();
        try {
          sourceBuffer.appendBuffer(next);
        } catch (_error) {
          // El buffer del navegador esta lleno: se descarta lo pendiente y se
          // queda lo que ya se estaba reproduciendo.
          state.queue.length = 0;
        }
      };

      // Se descarta lo viejo para que la memoria del navegador no crezca sin
      // limite durante un directo largo.
      const trim = () => {
        const sourceBuffer = state.sourceBuffer;
        if (!sourceBuffer || sourceBuffer.updating || !sourceBuffer.buffered.length) return;
        const start = sourceBuffer.buffered.start(0);
        const keep = video.currentTime - 15;
        if (keep > start + 5) {
          try {
            sourceBuffer.remove(start, keep);
          } catch (_error) {
            // Sin margen para quitar: se deja como esta.
          }
        }
      };

      const flushAccessUnit = () => {
        const nals = state.auNals;
        state.auNals = [];
        const timestamp = state.auTimestamp;
        let hasSlice = false;
        let isKey = false;
        for (const nal of nals) {
          const type = nal[0] & 0x1f;
          if (type === 7) state.sps = nal;
          else if (type === 8) state.pps = nal;
          else if (type >= 1 && type <= 5) {
            hasSlice = true;
            if (type === 5) isKey = true;
          }
        }
        if (!hasSlice) return;
        if (!state.sourceBuffer) {
          // Se espera al primer fotograma clave: empezar a mitad de GOP deja
          // al decodificador sin referencia.
          if (!state.sps || !state.pps || !isKey) return;
          const codec = avcCodecString(state.sps);
          if (!MediaSource.isTypeSupported(`video/mp4; codecs="${codec}"`)) {
            throw new Error(t("cameras_error_live_unsupported"));
          }
          const sourceBuffer = mediaSource.addSourceBuffer(`video/mp4; codecs="${codec}"`);
          sourceBuffer.mode = "segments";
          sourceBuffer.addEventListener("updateend", () => {
            trim();
            pump();
          });
          state.sourceBuffer = sourceBuffer;
          const dimensions = spsDimensions(state.sps);
          state.queue.push(
            buildLiveInit(state.sps, state.pps, dimensions.width, dimensions.height),
          );
        }
        if (state.firstTimestamp === null) state.firstTimestamp = timestamp;
        const decodeTime = (timestamp - state.firstTimestamp) >>> 0;
        let duration = 4500;
        if (state.lastTimestamp !== null) {
          const delta = (timestamp - state.lastTimestamp) >>> 0;
          if (delta > 0 && delta < 90000) duration = delta;
        }
        state.lastTimestamp = timestamp;
        state.sequence += 1;

        // Muestra en formato AVCC: cada NAL con su longitud de 4 bytes delante.
        let size = 0;
        for (const nal of nals) size += nal.length + 4;
        const sample = new Uint8Array(size);
        let offset = 0;
        for (const nal of nals) {
          sample[offset++] = (nal.length >> 24) & 0xff;
          sample[offset++] = (nal.length >> 16) & 0xff;
          sample[offset++] = (nal.length >> 8) & 0xff;
          sample[offset++] = nal.length & 0xff;
          sample.set(nal, offset);
          offset += nal.length;
        }
        state.queue.push(
          buildLiveFragment(state.sequence, decodeTime, duration, sample, isKey),
        );
        state.appended += 1;
        pump();
      };

      const depacketizer = new H264Depacketizer();
      const handlePacket = (packet) => {
        const rtp = parseRtpPacket(packet);
        if (!rtp) return;
        const nals = [];
        depacketizer.push(rtp.payload, rtp.timestamp, nals);
        if (state.auTimestamp !== rtp.timestamp) {
          flushAccessUnit();
          state.auTimestamp = rtp.timestamp;
        }
        for (const nal of nals) state.auNals.push(nal);
        if (rtp.marker) flushAccessUnit();
      };

      // Si la reproduccion se queda esperando (nos retrasamos), se salta al
      // borde del directo.
      video.addEventListener("waiting", () => {
        const sourceBuffer = state.sourceBuffer;
        if (!sourceBuffer || !sourceBuffer.buffered.length) return;
        const edge = sourceBuffer.buffered.end(sourceBuffer.buffered.length - 1);
        if (edge - video.currentTime > 1) video.currentTime = edge - 0.2;
      });

      let watchdog = null;
      const stop = (error) => {
        if (state.stopped) return;
        state.stopped = true;
        clearTimeout(watchdog);
        controller.abort();
        try {
          video.pause();
        } catch (_error) {
          // El video ya no existe.
        }
        video.removeAttribute("src");
        video.load();
        URL.revokeObjectURL(objectUrl);
        if (stopActiveLive === stop) stopActiveLive = null;
        if (onEnd) onEnd(error);
      };
      stopActiveLive = stop;

      // Si en unos segundos no llego ni un fotograma, se avisa en vez de
      // dejar el recuadro en negro para siempre. Con el enlace lento de la
      // camara se da margen: el estado ya dice que se esta esperando video.
      watchdog = setTimeout(() => {
        if (state.appended === 0 && !state.stopped) {
          stop(t("cameras_error_live_no_video"));
        }
      }, 20000);

      const params = new URLSearchParams({ url: uri });
      if (camera.user) params.set("user", camera.user);
      if (camera.password) params.set("password", camera.password);

      (async () => {
        const response = await fetch(`/api/modules/cameras/live?${params.toString()}`, {
          signal: controller.signal,
        });
        if (!response.ok || !response.body) throw new Error(t("cameras_error_live_failed"));
        const reader = response.body.getReader();
        let pending = new Uint8Array(0);
        while (!state.stopped) {
          const { value, done } = await reader.read();
          if (done) break;
          if (!value || !value.length) continue;
          const merged = new Uint8Array(pending.length + value.length);
          merged.set(pending);
          merged.set(value, pending.length);
          pending = merged;
          let offset = 0;
          while (offset + 3 <= pending.length) {
            const kind = pending[offset];
            const length = (pending[offset + 1] << 8) | pending[offset + 2];
            if (offset + 3 + length > pending.length) break;
            const body = pending.subarray(offset + 3, offset + 3 + length);
            if (kind === 0) {
              // Conjuntos de parametros del SDP ("SPS,PPS" en base64).
              const [spsText, ppsText] = new TextDecoder().decode(body).split(",");
              if (spsText) state.sps = base64ToBytes(spsText.trim());
              if (ppsText) state.pps = base64ToBytes(ppsText.trim());
            } else if (kind === 1) {
              handlePacket(body);
            }
            offset += 3 + length;
          }
          pending = pending.slice(offset);
        }
      })()
        .catch((error) => {
          if (!state.stopped) {
            state.error = error?.message || t("cameras_error_live_failed");
          }
        })
        .finally(() => {
          stop(
            state.error ||
              (state.appended === 0 ? t("cameras_error_live_no_video") : undefined),
          );
        });

      return stop;
    }

    function infoGrid(entries) {
      const list = document.createElement("dl");
      list.className = "camera-info";
      for (const [label, value] of entries) {
        const row = document.createElement("div");
        const term = document.createElement("dt");
        term.textContent = label;
        const description = document.createElement("dd");
        description.textContent = value || "—";
        row.append(term, description);
        list.append(row);
      }
      return list;
    }

    function actionButton(label, handler) {
      const button = document.createElement("button");
      button.className = "button";
      button.type = "button";
      button.textContent = label;
      button.addEventListener("click", handler);
      return button;
    }

    function renderRtspInfo(container, info) {
      // La informacion se anade al final: la lista de perfiles se conserva (si
      // no, se perderian los botones de instantanea y de PTZ).
      let box = container.querySelector(".camera-rtsp");
      if (!box) {
        box = document.createElement("div");
        box.className = "camera-rtsp";
        container.append(box);
      }
      box.replaceChildren();
      const title = document.createElement("h4");
      title.textContent = t("cameras_rtsp_title");
      box.append(
        title,
        infoGrid([
          [t("cameras_info_codec"), info.codec],
          [t("cameras_info_format"), info.profile],
          [t("cameras_info_resolution"), info.width ? `${info.width}x${info.height}` : ""],
          [t("cameras_info_fps"), info.framerate ? `${info.framerate} fps` : ""],
          [t("cameras_info_transport"), info.transport],
          [t("cameras_info_server"), info.server],
          [t("cameras_info_methods"), info.public_methods],
          [t("cameras_info_control"), info.control_url],
        ]),
      );
    }

    function renderPtzPad(container, camera, services, token) {
      let box = container.querySelector(".camera-ptz");
      if (!box) {
        box = document.createElement("div");
        box.className = "camera-ptz";
        container.append(box);
      }
      box.replaceChildren();

      const title = document.createElement("h4");
      title.textContent = t("cameras_ptz_title");
      box.append(title);

      const move = (pan, tilt) => async () => {
        try {
          await ptzMove(camera, services, token, "ContinuousMove", { pan, tilt });
          // El movimiento es continuo: se detiene solo un instante después.
          window.setTimeout(() => {
            ptzMove(camera, services, token, "Stop", {}).catch(() => {});
          }, 400);
        } catch (error) {
          setStatus(error?.message || t("cameras_ptz_failed"), "error");
        }
      };

      const spacer = () => document.createElement("span");
      const pad = document.createElement("div");
      pad.className = "camera-ptz-pad";
      pad.append(
        spacer(),
        actionButton("▲", move(0, 0.5)),
        spacer(),
        actionButton("◀", move(-0.5, 0)),
        actionButton("■", async () => {
          try {
            await ptzMove(camera, services, token, "Stop", {});
          } catch (error) {
            setStatus(error?.message || t("cameras_ptz_failed"), "error");
          }
        }),
        actionButton("▶", move(0.5, 0)),
        spacer(),
        actionButton("▼", move(0, -0.5)),
        spacer(),
      );

      const zoom = document.createElement("div");
      zoom.className = "camera-profile-actions";
      zoom.append(
        actionButton(t("cameras_ptz_zoom_out"), async () => {
          try {
            await ptzMove(camera, services, token, "ContinuousZoom", { zoom: -0.5 });
            window.setTimeout(() => {
              ptzMove(camera, services, token, "Stop", {}).catch(() => {});
            }, 400);
          } catch (error) {
            setStatus(error?.message || t("cameras_ptz_failed"), "error");
          }
        }),
        actionButton(t("cameras_ptz_zoom_in"), async () => {
          try {
            await ptzMove(camera, services, token, "ContinuousZoom", { zoom: 0.5 });
            window.setTimeout(() => {
              ptzMove(camera, services, token, "Stop", {}).catch(() => {});
            }, 400);
          } catch (error) {
            setStatus(error?.message || t("cameras_ptz_failed"), "error");
          }
        }),
      );

      box.append(pad, zoom);
    }

    function renderProfiles(container, camera, services, profiles) {
      let box = container.querySelector(".camera-profile-list");
      if (!box) {
        box = document.createElement("div");
        box.className = "camera-profile-list";
        container.append(box);
      }
      box.replaceChildren();

      const title = document.createElement("h4");
      title.textContent = t("cameras_profiles_title");
      box.append(title);

      for (const profile of profiles) {
        const item = document.createElement("div");
        item.className = "camera-profile";

        const heading = document.createElement("div");
        heading.className = "camera-profile-header";
        const name = document.createElement("strong");
        name.textContent = profile.name;
        const size = document.createElement("span");
        size.className = "camera-profile-meta";
        size.textContent = profile.width ? `${profile.width}x${profile.height}` : "";
        heading.append(name, size);

        const meta = document.createElement("div");
        meta.className = "camera-profile-meta";
        meta.textContent = [profile.encoding].filter(Boolean).join(" · ");

        const actions = document.createElement("div");
        actions.className = "camera-profile-actions";

        actions.append(
          actionButton(t("cameras_snapshot_action"), async () => {
            const card = container.closest(".camera-card");
            try {
              setStatus(t("cameras_status_capturing", { name: profile.name }));
              const uri = await getSnapshotUri(camera, services, profile.token);
              if (!uri) throw new Error(t("cameras_error_no_snapshot_uri"));
              await ensureHostAllowed(hostOf(uri));
              const savedPath = await downloadImage(
                camera,
                uri,
                `${slugify(camera.name)}-${Date.now()}.jpg`,
              );
              const dataUrl = await fetchNativeAsset(savedPath);
              const frame = card?.querySelector(".camera-frame");
              if (frame) showImage(frame, dataUrl);
              setStatus(t("cameras_status_snapshot_saved", { path: savedPath }), "ok");
            } catch (error) {
              setStatus(error?.message || t("cameras_snapshot_failed"), "error");
              // Hay camaras sin servicio de instantaneas (responden 500): si el
              // stream RTSP existe, se muestra al menos un fotograma suyo.
              const frame = card?.querySelector(".camera-frame");
              if (frame) {
                const shown = await showCameraPreview(frame, camera, { quiet: true });
                if (shown) {
                  setStatus(t("cameras_status_snapshot_unavailable", { name: camera.name }), "ok");
                } else {
                  showFrameError(frame, error?.message);
                }
              }
            }
          }),
        );

        actions.append(
          actionButton(t("cameras_stream_action"), async () => {
            try {
              setStatus(t("cameras_status_stream", { name: profile.name }));
              const uri = await getStreamUri(camera, services, profile.token);
              if (!uri) throw new Error(t("cameras_error_no_stream_uri"));
              const session = sessions.get(camera.id) || {};
              session.streamUri = uri;
              sessions.set(camera.id, session);
              const info = await probeRtsp(uri, camera);
              renderRtspInfo(container, info);
              setStatus(t("cameras_status_stream_uri", { uri }), "ok");
            } catch (error) {
              setStatus(error?.message || t("cameras_stream_failed"), "error");
            }
          }),
        );

        // El control PTZ solo se ofrece si la camara declara el servicio.
        if (services.ptz) {
          actions.append(
            actionButton(t("cameras_ptz_action"), () => {
              renderPtzPad(container, camera, services, profile.token);
            }),
          );
        }

        item.append(heading, meta, actions);
        box.append(item);
      }
    }

    // Clic en el recuadro: la imagen se abre ampliada en un aviso (SweetAlert2
    // ya cargado en el panel). Sin la biblioteca no se hace nada.
    function enableFrameZoom(frame) {
      frame.addEventListener("click", () => {
        const media = frame.querySelector("img, video, canvas");
        const swal = alertApi();
        if (!media || !swal) return;
        let enlarged = null;
        if (media.tagName === "CANVAS") {
          enlarged = document.createElement("img");
          enlarged.src = media.toDataURL("image/png");
        } else {
          enlarged = media.cloneNode(true);
          if (enlarged.tagName === "VIDEO") {
            enlarged.controls = true;
            enlarged.play().catch(() => {});
          }
        }
        enlarged.className = "camera-zoom";
        swal.fire({
          html: enlarged,
          width: "auto",
          showConfirmButton: false,
          showCloseButton: true,
        });
      });
    }

    function renderCard(camera) {
      const card = document.createElement("article");
      card.className = "camera-card";
      card.dataset.cameraId = camera.id;

      const header = document.createElement("div");
      header.className = "camera-card-header";
      const title = document.createElement("h4");
      title.textContent = camera.name || camera.url;
      const tag = document.createElement("span");
      tag.className = "camera-tag";
      tag.textContent = typeLabel(camera.type);
      header.append(title, tag);

      const address = document.createElement("p");
      address.className = "camera-url";
      address.textContent = camera.url;

      const frame = document.createElement("div");
      frame.className = "camera-frame";
      enableFrameZoom(frame);
      const placeholder = document.createElement("span");
      placeholder.className = "camera-frame-empty";
      placeholder.textContent = t("cameras_no_image");
      frame.append(placeholder);

      const actions = document.createElement("div");
      actions.className = "camera-actions";

      const detail = document.createElement("div");
      detail.className = "camera-detail";
      detail.hidden = true;

      if (camera.type === "http") {
        actions.append(
          actionButton(t("cameras_live_action"), () => {
            try {
              showImage(frame, cameraUrl(camera));
              setStatus(t("cameras_status_live", { name: camera.name }), "ok");
            } catch (_error) {
              setStatus(t("cameras_error_invalid_url"), "error");
            }
          }),
        );
        actions.append(
          actionButton(t("cameras_capture_action"), async (event) => {
            const button = event.currentTarget;
            button.disabled = true;
            setStatus(t("cameras_status_capturing", { name: camera.name }));
            try {
              const savedPath = await downloadImage(
                camera,
                camera.url,
                `${slugify(camera.name)}-${Date.now()}.jpg`,
              );
              const dataUrl = await fetchNativeAsset(savedPath);
              showImage(frame, dataUrl);
              setStatus(t("cameras_status_snapshot_saved", { path: savedPath }), "ok");
            } catch (error) {
              showFrameError(frame, error?.message);
              setStatus(error?.message || t("cameras_snapshot_failed"), "error");
            } finally {
              button.disabled = false;
            }
          }),
        );
      }

      if (camera.type === "onvif") {
        actions.append(
          actionButton(t("cameras_profiles_action"), async (event) => {
            const button = event.currentTarget;
            button.disabled = true;
            detail.hidden = false;
            setStatus(t("cameras_status_profiles", { name: camera.name }));
            try {
              const services = await loadServices(camera);
              const profiles = await loadProfiles(camera, services);
              sessions.set(camera.id, { services, profiles });
              renderProfiles(detail, camera, services, profiles);
              setStatus(
                profiles.length
                  ? t("cameras_status_profiles_count", { count: profiles.length, name: camera.name })
                  : t("cameras_status_no_video", { name: camera.name }),
                "ok",
              );
            } catch (error) {
              detail.replaceChildren();
              setStatus(error?.message || t("cameras_profiles_failed"), "error");
            } finally {
              button.disabled = false;
            }
          }),
        );
      }

      if (camera.type === "rtsp" || camera.type === "onvif") {
        actions.append(
          actionButton(t("cameras_preview_action"), async (event) => {
            const button = event.currentTarget;
            button.disabled = true;
            setStatus(t("cameras_status_preview", { name: camera.name }));
            try {
              await showCameraPreview(frame, camera);
            } finally {
              button.disabled = false;
            }
          }),
        );

        actions.append(
          actionButton(t("cameras_live_action"), async (event) => {
            const button = event.currentTarget;
            if (button.dataset.live === "true") {
              if (stopActiveLive) stopActiveLive();
              return;
            }
            button.disabled = true;
            setStatus(t("cameras_status_live_waiting", { name: camera.name }));
            try {
              await startLivePreview(frame, camera, (error) => {
                button.dataset.live = "false";
                button.textContent = t("cameras_live_action");
                if (error) {
                  setStatus(error, "error");
                  showFrameError(frame, error);
                } else {
                  setStatus(t("cameras_status_live_stopped", { name: camera.name }), "ok");
                }
              });
              button.dataset.live = "true";
              button.textContent = t("cameras_live_stop");
              setStatus(t("cameras_status_live", { name: camera.name }), "ok");
            } catch (error) {
              showFrameError(frame, error?.message);
              setStatus(error?.message || t("cameras_error_live_failed"), "error");
            } finally {
              button.disabled = false;
            }
          }),
        );

        actions.append(
          actionButton(t("cameras_rtsp_action"), async (event) => {
            const button = event.currentTarget;
            button.disabled = true;
            detail.hidden = false;
            setStatus(t("cameras_status_probe", { name: camera.name }));
            try {
              const uri = await resolveStreamUri(camera);
              const info = await probeRtsp(uri, camera);
              renderRtspInfo(detail, info);
              setStatus(t("cameras_status_probe_done", { codec: info.codec || "—" }), "ok");
            } catch (error) {
              setStatus(error?.message || t("cameras_probe_failed"), "error");
            } finally {
              button.disabled = false;
            }
          }),
        );
      }

      actions.append(
        actionButton(t("cameras_remove_action"), async () => {
          try {
            const list = await readCameras();
            const remaining = list.filter((item) => item.id !== camera.id);
            await writeCameras(remaining);
            sessions.delete(camera.id);
            renderCameras(remaining);
            setStatus(t("cameras_status_removed", { name: camera.name }), "ok");
          } catch (error) {
            setStatus(error?.message || t("cameras_remove_failed"), "error");
          }
        }),
      );

      card.append(header, address, frame, actions, detail);
      return card;
    }

    function renderCameras(list) {
      cameras = list;
      if (!nodes.grid) return;
      nodes.grid.replaceChildren();
      if (nodes.empty) nodes.empty.hidden = list.length > 0;
      for (const camera of list) {
        nodes.grid.append(renderCard(camera));
      }
    }

    // Captura la primera instantanea de una camara ONVIF. Al dar de alta una
    // camara la tarjeta no deberia quedarse con el marcador "Sin imagen".
    async function captureFirstSnapshot(camera, card) {
      const services = await loadServices(camera);
      const profiles = await loadProfiles(camera, services);
      sessions.set(camera.id, { services, profiles });
      if (!profiles.length) {
        throw new Error(t("cameras_status_no_video", { name: camera.name }));
      }
      const uri = await getSnapshotUri(camera, services, profiles[0].token);
      if (!uri) throw new Error(t("cameras_error_no_snapshot_uri"));
      await ensureHostAllowed(hostOf(uri));
      const savedPath = await downloadImage(
        camera,
        uri,
        `${slugify(camera.name)}-${Date.now()}.jpg`,
      );
      const dataUrl = await fetchNativeAsset(savedPath);
      const frame = card?.querySelector(".camera-frame");
      if (frame) showImage(frame, dataUrl);
      return savedPath;
    }

    function renderDevices(devices) {
      if (!nodes.deviceList) return;
      nodes.deviceList.replaceChildren();

      if (!devices.length) {
        const item = document.createElement("li");
        item.className = "native-list-item";
        const copy = document.createElement("div");
        copy.className = "native-list-copy";
        const title = document.createElement("strong");
        title.textContent = t("cameras_devices_empty");
        copy.append(title);
        item.append(copy);
        nodes.deviceList.append(item);
        return;
      }

      for (const device of devices) {
        const item = document.createElement("li");
        item.className = "native-list-item";

        const copy = document.createElement("div");
        copy.className = "native-list-copy";
        const name = document.createElement("strong");
        name.textContent = device.address || t("cameras_device_name");
        const address = document.createElement("span");
        address.textContent = device.xaddrs || "";
        copy.append(name, address);

        const actions = document.createElement("div");
        actions.className = "native-list-actions";
        actions.append(
          actionButton(t("cameras_device_add"), () => {
            if (nodes.type) nodes.type.value = "onvif";
            if (nodes.name) nodes.name.value = device.address || "";
            if (nodes.url) nodes.url.value = device.xaddrs || "";
            nodes.form?.scrollIntoView({ behavior: "smooth", block: "center" });
          }),
        );

        item.append(copy, actions);
        nodes.deviceList.append(item);
      }
    }

    // -------------------------------------------------------------------------
    // Acciones
    // -------------------------------------------------------------------------

    async function discover() {
      const button = nodes.discover;
      if (button) button.disabled = true;
      setBadge("busy", t("cameras_badge_searching"));
      setStatus(t("cameras_status_discovering"));
      try {
        const result = await invokeNative(MODULE_ID, "camera.discover", { timeout_ms: 6000 });
        const devices = Array.isArray(result?.devices) ? result.devices : [];
        renderDevices(devices);
        setBadge("ready", t("cameras_badge_ready"));
        setStatus(
          devices.length
            ? t("cameras_status_found", { count: devices.length })
            : t("cameras_status_none"),
          devices.length ? "ok" : "info",
        );
      } catch (error) {
        setBadge("error", t("cameras_badge_error"));
        setStatus(error?.message || t("cameras_discover_failed"), "error");
      } finally {
        if (button) button.disabled = false;
      }
    }

    async function addCamera(event) {
      event.preventDefault();
      const type = nodes.type?.value || "http";
      const name = (nodes.name?.value || "").trim();
      const url = (nodes.url?.value || "").trim();
      if (!url) {
        setStatus(t("cameras_error_url_required"), "error");
        return;
      }

      const valid =
        type === "rtsp"
          ? url.toLowerCase().startsWith("rtsp://")
          : url.toLowerCase().startsWith("http://") || url.toLowerCase().startsWith("https://");
      if (!valid) {
        setStatus(
          t(type === "rtsp" ? "cameras_error_rtsp_scheme" : "cameras_error_http_scheme"),
          "error",
        );
        return;
      }

      const camera = {
        id: `${slugify(name || url)}-${Date.now()}`,
        name: name || url,
        type,
        url,
        user: (nodes.user?.value || "").trim(),
        password: nodes.password?.value || "",
      };

      try {
        const list = await readCameras();
        list.push(camera);
        await writeCameras(list);

        // El host de la camara tiene que estar en la lista de hosts permitidos
        // para que el ESP32 pueda descargar la instantanea.
        try {
          const host = hostOf(url);
          const hosts = (await readAllowedHosts()).slice();
          if (host && !hosts.includes(host)) hosts.push(host);
          const typed = String(nodes.hosts?.value || "")
            .split(/[\s,]+/)
            .map((value) => value.trim().toLowerCase())
            .filter(Boolean);
          for (const value of typed) {
            if (!hosts.includes(value)) hosts.push(value);
          }
          await writeAllowedHosts(hosts);
          if (nodes.hosts) nodes.hosts.value = hosts.join(", ");
        } catch (_error) {
          // Si la lista no se puede leer o guardar se deja como estaba: es
          // mejor que pisarla con una lista vacia.
        }

        renderCameras(list);
        nodes.form?.reset();
        if (nodes.type) nodes.type.value = "http";
        setStatus(t("cameras_status_added", { name: camera.name }), "ok");

        // Las camaras ONVIF enseñan su primera instantanea al instante: si no
        // se puede capturar, la tarjeta se queda con el marcador de sitio.
        if (camera.type === "onvif") {
          const card = nodes.grid?.querySelector(`[data-camera-id="${camera.id}"]`);
          captureFirstSnapshot(camera, card)
            .then((savedPath) => {
              setStatus(t("cameras_status_snapshot_saved", { path: savedPath }), "ok");
            })
            .catch((error) => {
              showFrameError(
                nodes.grid?.querySelector(`[data-camera-id="${camera.id}"] .camera-frame`),
                error?.message || t("cameras_snapshot_failed"),
              );
              setStatus(
                `${t("cameras_status_added_no_image", { name: camera.name })} ${
                  error?.message || ""
                }`.trim(),
                "error",
              );
            });
        }
      } catch (error) {
        setStatus(error?.message || t("cameras_save_failed"), "error");
      }
    }

    async function load() {
      try {
        const [list, hosts] = await Promise.all([
          readCameras(),
          // Si la lista de hosts no se puede leer, la seccion sigue siendo
          // utilizable: solo el campo de hosts se queda vacio.
          readAllowedHosts().catch(() => []),
        ]);
        if (nodes.hosts && document.activeElement !== nodes.hosts) {
          nodes.hosts.value = hosts.join(", ");
        }
        renderCameras(list);
        setBadge("ready", t("cameras_badge_ready"));
      } catch (error) {
        setBadge("error", t("cameras_badge_error"));
        setStatus(error?.message || t("cameras_load_failed"), "error");
      }
    }

    // Vuelve a pintar la seccion con el idioma activo.
    function render() {
      renderCameras(cameras);
      const texts = {
        pending: t("cameras_badge_ready"),
        ready: t("cameras_badge_ready"),
        busy: t("cameras_badge_searching"),
        error: t("cameras_badge_error"),
      };
      setBadge(badgeState, texts[badgeState] || texts.ready);
    }

    nodes.form?.addEventListener("submit", addCamera);
    nodes.reload?.addEventListener("click", load);
    nodes.discover?.addEventListener("click", discover);

    return { load, render };
  })();

  // -------------------------------------------------------------------------
  // Sección Bluetooth
  //
  // El ESP32 se anuncia como periférico BLE. Desde aquí se enlaza el móvil,
  // se le envían archivos y se reproduce multimedia con los controles del
  // sistema. El enlace Bluetooth es directo entre el navegador y el ESP32.
  // -------------------------------------------------------------------------

  const bluetoothSection = (() => {
    const MODULE_ID = "bluetooth";
    const SERVICE_UUID = "7d8f0001-4e2b-4c9e-9c1a-1f0d2b3c4d5e";
    const COMMAND_UUID = "7d8f0002-4e2b-4c9e-9c1a-1f0d2b3c4d5e";
    const STATUS_UUID = "7d8f0003-4e2b-4c9e-9c1a-1f0d2b3c4d5e";
    const FILES_UUID = "7d8f0004-4e2b-4c9e-9c1a-1f0d2b3c4d5e";
    const FILELIST_UUID = "7d8f0005-4e2b-4c9e-9c1a-1f0d2b3c4d5e";

    // Los ficheros que llegan por Bluetooth se guardan en el almacenamiento
    // privado de la sección.
    const INBOX_PATH = "private/bluetooth/data/inbox";
    const CACHE_FILE = "last-status.json";
    const PLAYLIST_FILE = "playlist.json";

    // El firmware no acepta archivos de mas de 256 KiB por Bluetooth.
    const MAX_FILE_BYTES = 256 * 1024;
    // Bloque util minimo de una escritura ATT (MTU 23 menos la cabecera).
    const DEFAULT_CHUNK_BYTES = 20;

    const link = {
      device: null,
      server: null,
      command: null,
      status: null,
      files: null,
      fileList: null,
      chunkBytes: DEFAULT_CHUNK_BYTES,
      connected: false,
      // Respuestas del dispositivo: el firmware responde en el mismo orden en
      // que recibe las ordenes, asi que se guardan en una cola.
      queue: [],
    };

    const playlist = [];
    let playingIndex = -1;
    let objectUrl = "";
    let badgeState = "pending";
    let receivedFiles = [];

    const nodes = {
      badge: document.querySelector("#bluetooth-badge"),
      connect: document.querySelector("#bluetooth-connect"),
      disconnect: document.querySelector("#bluetooth-disconnect"),
      refresh: document.querySelector("#bluetooth-refresh"),
      device: document.querySelector("#bluetooth-device"),
      service: document.querySelector("#bluetooth-service"),
      chunk: document.querySelector("#bluetooth-chunk"),
      requirements: document.querySelector("#bluetooth-requirements"),
      state: document.querySelector("#bluetooth-state"),
      advertising: document.querySelector("#bluetooth-advertising"),
      connected: document.querySelector("#bluetooth-connected"),
      name: document.querySelector("#bluetooth-name"),
      files: document.querySelector("#bluetooth-files"),
      bytes: document.querySelector("#bluetooth-bytes"),
      fileInput: document.querySelector("#bluetooth-file-input"),
      transferList: document.querySelector("#bluetooth-transfer-list"),
      receivedList: document.querySelector("#bluetooth-received-list"),
      receivedEmpty: document.querySelector("#bluetooth-received-empty"),
      localInput: document.querySelector("#bluetooth-local-input"),
      playlistList: document.querySelector("#bluetooth-playlist"),
      audio: document.querySelector("#bluetooth-audio"),
      playerTitle: document.querySelector("#bluetooth-player-title"),
      playerSubtitle: document.querySelector("#bluetooth-player-subtitle"),
      playerPrevious: document.querySelector("#bluetooth-previous"),
      playerToggle: document.querySelector("#bluetooth-toggle"),
      playerNext: document.querySelector("#bluetooth-next"),
      status: document.querySelector("#bluetooth-status"),
    };

    function setStatus(message, kind = "info") {
      if (!nodes.status) return;
      nodes.status.textContent = message || "";
      nodes.status.dataset.kind = kind;
    }

    function setBadge(state, text) {
      badgeState = state;
      if (!nodes.badge) return;
      nodes.badge.dataset.state = state;
      nodes.badge.textContent = text;
    }

    function yesNo(value) {
      return value ? t("bluetooth_yes") : t("bluetooth_no");
    }

    function extractFiles(payload) {
      const files = payload?.files;
      if (Array.isArray(files)) return files;
      if (Array.isArray(files?.files)) return files.files;
      return [];
    }

    // -------------------------------------------------------------------------
    // Estado del firmware
    // -------------------------------------------------------------------------

    async function readDeviceStatus() {
      const result = await invokeNative(MODULE_ID, "bluetooth.status", {});
      return result?.result ?? result ?? {};
    }

    function renderDeviceStatus(status) {
      if (!status || !Object.keys(status).length) return;
      if (nodes.state) nodes.state.textContent = status.state || "—";
      if (nodes.advertising) nodes.advertising.textContent = yesNo(status.advertising);
      if (nodes.connected) nodes.connected.textContent = yesNo(status.connected);
      if (nodes.name) nodes.name.textContent = status.device_name || "—";
      if (nodes.files) nodes.files.textContent = String(status.files_received ?? 0);
      if (nodes.bytes) nodes.bytes.textContent = formatBytes(status.bytes_received);
      if (status.maximum_chunk_bytes) {
        link.chunkBytes = Math.max(
          DEFAULT_CHUNK_BYTES,
          Math.min(Number(status.maximum_chunk_bytes) || DEFAULT_CHUNK_BYTES, 500),
        );
        if (nodes.chunk) nodes.chunk.textContent = `${link.chunkBytes} B`;
      }
      if (status.service_uuid && nodes.service) {
        nodes.service.textContent = status.service_uuid;
      }
    }

    async function saveCache(status) {
      try {
        await invokeNative(MODULE_ID, "storage.write", {
          path: CACHE_FILE,
          content: JSON.stringify({
            state: status.state,
            device_name: status.device_name,
            files_received: status.files_received,
            bytes_received: status.bytes_received,
            maximum_chunk_bytes: status.maximum_chunk_bytes,
          }),
        });
      } catch (_error) {
        // La cache es opcional: si no se puede guardar, no pasa nada.
      }
    }

    async function loadCache() {
      try {
        const result = await invokeNative(MODULE_ID, "storage.read", { path: CACHE_FILE });
        if (!result?.content) return null;
        return JSON.parse(result.content);
      } catch (_error) {
        return null;
      }
    }

    async function refreshStatus() {
      try {
        const status = await readDeviceStatus();
        renderDeviceStatus(status);
        renderReceived(extractFiles(status));
        await saveCache(status);
        return status;
      } catch (error) {
        setStatus(error?.message || t("bluetooth_status_failed"), "error");
        return null;
      }
    }

    // -------------------------------------------------------------------------
    // Enlace Bluetooth
    // -------------------------------------------------------------------------

    function bluetoothAvailable() {
      if (!window.isSecureContext) {
        return { ok: false, message: t("bluetooth_requires_secure") };
      }
      if (!navigator.bluetooth) {
        return { ok: false, message: t("bluetooth_requires_unsupported") };
      }
      return { ok: true, message: "" };
    }

    async function checkRequirements() {
      const availability = bluetoothAvailable();
      if (!availability.ok) {
        if (nodes.requirements) {
          nodes.requirements.hidden = false;
          nodes.requirements.textContent = availability.message;
        }
        if (nodes.connect) nodes.connect.disabled = true;
        setStatus(availability.message, "error");
        return false;
      }
      if (nodes.requirements) nodes.requirements.hidden = true;
      if (nodes.connect) nodes.connect.disabled = false;
      if (navigator.bluetooth.getAvailability) {
        try {
          const available = await navigator.bluetooth.getAvailability();
          if (!available) {
            if (nodes.requirements) {
              nodes.requirements.hidden = false;
              nodes.requirements.textContent = t("bluetooth_requires_no_adapter");
            }
            if (nodes.connect) nodes.connect.disabled = true;
            return false;
          }
        } catch (_error) {
          // Algunos navegadores no permiten consultarlo: se sigue adelante.
        }
      }
      return true;
    }

    async function connect() {
      if (!(await checkRequirements())) return;

      setBadge("busy", t("bluetooth_badge_busy"));
      setStatus(t("bluetooth_status_searching"));
      if (nodes.connect) nodes.connect.disabled = true;

      try {
        const device = await navigator.bluetooth.requestDevice({
          filters: [{ services: [SERVICE_UUID] }],
          optionalServices: [SERVICE_UUID],
        });

        device.addEventListener("gattserverdisconnected", () => {
          onDisconnected();
        });

        const server = await device.gatt.connect();
        const service = await server.getPrimaryService(SERVICE_UUID);
        const characteristics = await service.getCharacteristics();

        link.device = device;
        link.server = server;
        link.command = characteristics.find((item) => item.uuid === COMMAND_UUID) || null;
        link.status = characteristics.find((item) => item.uuid === STATUS_UUID) || null;
        link.files = characteristics.find((item) => item.uuid === FILES_UUID) || null;
        link.fileList = characteristics.find((item) => item.uuid === FILELIST_UUID) || null;
        link.connected = true;

        if (!link.command || !link.files) {
          throw new Error(t("bluetooth_error_device"));
        }

        await link.command.startNotifications();
        link.command.addEventListener("characteristicvaluechanged", onCommandNotification);

        if (nodes.device) nodes.device.textContent = device.name || "ESP32";
        if (nodes.service) nodes.service.textContent = SERVICE_UUID;
        if (nodes.connect) nodes.connect.disabled = true;
        if (nodes.disconnect) nodes.disconnect.disabled = false;
        setBadge("ready", t("bluetooth_badge_connected"));

        // El saludo confirma el enlace y devuelve el nombre del dispositivo.
        const hello = await sendCommand("hello", { name: device.name || "ESP32 Admin" });
        setStatus(t("bluetooth_status_linked", { name: hello?.device || device.name || "ESP32" }), "ok");

        await refreshStatus();
      } catch (error) {
        const message =
          error?.name === "NotFoundError" ? t("bluetooth_error_not_selected") : error?.message;
        setStatus(message || t("bluetooth_error_connect"), "error");
        setBadge("error", t("bluetooth_badge_error"));
        if (nodes.connect) nodes.connect.disabled = false;
        if (nodes.disconnect) nodes.disconnect.disabled = true;
        onDisconnected(true);
      }
    }

    function onDisconnected(keepBadge = false) {
      link.connected = false;
      link.device = null;
      link.server = null;
      link.command = null;
      link.status = null;
      link.files = null;
      link.fileList = null;
      link.queue = [];
      if (nodes.connect) nodes.connect.disabled = false;
      if (nodes.disconnect) nodes.disconnect.disabled = true;
      if (nodes.device) nodes.device.textContent = "—";
      if (!keepBadge) setBadge("pending", t("bluetooth_badge_idle"));
    }

    function disconnect() {
      try {
        if (link.device?.gatt?.connected) {
          link.device.gatt.disconnect();
        }
      } catch (_error) {
        // Nada que hacer: el enlace ya se ha cerrado.
      }
      onDisconnected();
      setStatus(t("bluetooth_status_closed"), "ok");
    }

    // -------------------------------------------------------------------------
    // Ordenes del protocolo BLE
    // -------------------------------------------------------------------------

    // Una notificacion perdida no puede dejar la promesa de una orden colgada
    // para siempre.
    const COMMAND_TIMEOUT_MS = 10000;

    function onCommandNotification(event) {
      const text = new TextDecoder().decode(event.target.value || new ArrayBuffer(0));
      let payload = null;
      try {
        payload = JSON.parse(text);
      } catch (_error) {
        return;
      }
      const entry = link.queue.shift();
      if (!entry) return;
      if (entry.settled) {
        // Respuesta tardia de una orden que ya expiro: se descarta para no
        // resolver la orden siguiente con los datos de esta.
        return;
      }
      if (payload?.ok) {
        entry.resolve(payload);
        return;
      }
      entry.reject(new Error(payload?.error || t("bluetooth_error_command")));
    }

    function sendCommand(action, params = {}) {
      return new Promise((resolve, reject) => {
        if (!link.command) {
          reject(new Error(t("bluetooth_error_no_link")));
          return;
        }
        const entry = { settled: false, resolve: null, reject: null, timer: 0 };
        entry.resolve = (payload) => {
          if (entry.settled) return;
          entry.settled = true;
          clearTimeout(entry.timer);
          resolve(payload);
        };
        entry.reject = (error) => {
          if (entry.settled) return;
          entry.settled = true;
          clearTimeout(entry.timer);
          reject(error);
        };
        entry.timer = setTimeout(() => {
          // La entrada se queda en la cola: si la respuesta llega tarde se
          // descarta en orden y no se confunde con la orden siguiente.
          entry.reject(new Error(t("bluetooth_error_timeout")));
        }, COMMAND_TIMEOUT_MS);
        link.queue.push(entry);

        const payload = JSON.stringify({ action, ...params });
        link.command
          .writeValueWithResponse(new TextEncoder().encode(payload))
          .catch((error) => {
            // La escritura fallo y no habra notificacion: se retira la propia
            // entrada (no la ultima, puede haber otras ordenes detras).
            const index = link.queue.indexOf(entry);
            if (index >= 0) link.queue.splice(index, 1);
            entry.reject(error);
          });
      });
    }

    // -------------------------------------------------------------------------
    // Envio de archivos al ESP32
    // -------------------------------------------------------------------------

    function transferEntry(name, size) {
      const item = document.createElement("li");
      item.className = "native-list-item";

      const copy = document.createElement("div");
      copy.className = "native-list-copy";
      const title = document.createElement("strong");
      title.textContent = name;
      const info = document.createElement("span");
      info.textContent = formatBytes(size);
      const bar = document.createElement("div");
      bar.className = "native-progress";
      const fill = document.createElement("span");
      bar.append(fill);
      copy.append(title, info, bar);

      item.append(copy);
      nodes.transferList?.prepend(item);
      return { fill, info };
    }

    async function sendFile(file) {
      if (!link.files) {
        throw new Error(t("bluetooth_error_no_link"));
      }
      if (file.size > MAX_FILE_BYTES) {
        throw new Error(t("bluetooth_error_limit", { limit: formatBytes(MAX_FILE_BYTES) }));
      }

      const progress = transferEntry(file.name, file.size);
      const buffer = await file.arrayBuffer();

      // Cabecera: el nombre del fichero y su tamano.
      const header = JSON.stringify({ name: file.name, size: file.size });
      await link.files.writeValueWithResponse(new TextEncoder().encode(header));

      const chunk = link.chunkBytes;
      for (let offset = 0; offset < buffer.byteLength; offset += chunk) {
        const end = Math.min(offset + chunk, buffer.byteLength);
        await link.files.writeValueWithResponse(buffer.slice(offset, end));
        const percent = Math.round((end / Math.max(1, buffer.byteLength)) * 100);
        progress.fill.style.width = `${percent}%`;
        progress.info.textContent = `${formatBytes(end)} de ${formatBytes(buffer.byteLength)}`;
      }

      // Un bloque vacio cierra la transferencia (el firmware tambien la cierra
      // solo cuando se ha recibido todo, pero el cierre explicito no falla).
      try {
        await link.files.writeValueWithResponse(new Uint8Array(0));
      } catch (_error) {
        // Algunos navegadores no permiten escrituras vacias: no hace falta.
      }

      progress.info.textContent = t("bluetooth_transfer_done", {
        size: formatBytes(buffer.byteLength),
      });
      return buffer.byteLength;
    }

    async function sendSelectedFiles(files) {
      if (!link.connected) {
        setStatus(t("bluetooth_error_connect_first"), "error");
        return;
      }
      for (const file of Array.from(files || [])) {
        try {
          setStatus(t("bluetooth_status_sending", { name: file.name }));
          await sendFile(file);
          setStatus(t("bluetooth_status_sent", { name: file.name }), "ok");
        } catch (error) {
          setStatus(
            t("bluetooth_status_send_failed", { name: file.name, error: error?.message || "" }),
            "error",
          );
        }
      }
      await refreshStatus();
    }

    // -------------------------------------------------------------------------
    // Archivos recibidos por el ESP32
    // -------------------------------------------------------------------------

    function renderReceived(files) {
      receivedFiles = files;
      if (!nodes.receivedList) return;
      nodes.receivedList.replaceChildren();
      if (nodes.receivedEmpty) nodes.receivedEmpty.hidden = files.length > 0;

      for (const file of files) {
        const item = document.createElement("li");
        item.className = "native-list-item";

        const copy = document.createElement("div");
        copy.className = "native-list-copy";
        const name = document.createElement("strong");
        name.textContent = file.name || t("bluetooth_file_name");
        const size = document.createElement("span");
        size.textContent = formatBytes(file.size);
        copy.append(name, size);

        const actions = document.createElement("div");
        actions.className = "native-list-actions";
        actions.append(
          actionButton(t("bluetooth_play_action"), () => playReceivedFile(file)),
          actionButton(t("bluetooth_download_action"), () => downloadReceivedFile(file)),
        );

        item.append(copy, actions);
        nodes.receivedList.append(item);
      }
    }

    async function fetchReceivedFile(file) {
      const path = `${INBOX_PATH}/${file.name}`;
      return fetchNativeAsset(path);
    }

    async function playReceivedFile(file) {
      try {
        setStatus(t("bluetooth_status_downloading", { name: file.name }));
        const dataUrl = await fetchReceivedFile(file);
        addToPlaylist({
          id: `ble:${file.name}`,
          name: file.name,
          size: file.size,
          source: "ble",
          dataUrl,
        });
        const index = playlist.findIndex((item) => item.id === `ble:${file.name}`);
        await playIndex(index);
        setStatus(t("bluetooth_status_playing", { name: file.name }), "ok");
      } catch (error) {
        setStatus(error?.message || t("bluetooth_error_play"), "error");
      }
    }

    async function downloadReceivedFile(file) {
      try {
        setStatus(t("bluetooth_status_downloading", { name: file.name }));
        const dataUrl = await fetchReceivedFile(file);
        const anchor = document.createElement("a");
        anchor.href = dataUrl;
        anchor.download = file.name || t("bluetooth_file_name");
        document.body.append(anchor);
        anchor.click();
        anchor.remove();
        setStatus(t("bluetooth_status_downloaded", { name: file.name }), "ok");
      } catch (error) {
        setStatus(error?.message || t("bluetooth_error_download"), "error");
      }
    }

    // -------------------------------------------------------------------------
    // Reproductor y Media Session
    // -------------------------------------------------------------------------

    function actionButton(label, handler) {
      const button = document.createElement("button");
      button.className = "button";
      button.type = "button";
      button.textContent = label;
      button.addEventListener("click", handler);
      return button;
    }

    function addToPlaylist(track) {
      const existing = playlist.findIndex((item) => item.id === track.id);
      if (existing >= 0) {
        playlist[existing] = track;
      } else {
        playlist.push(track);
      }
      renderPlaylist();
      savePlaylist();
    }

    function removeFromPlaylist(index) {
      const [removed] = playlist.splice(index, 1);
      if (removed?.dataUrl && removed.dataUrl.startsWith("blob:")) {
        URL.revokeObjectURL(removed.dataUrl);
      }
      if (playingIndex === index) {
        nodes.audio?.pause();
        nodes.audio?.removeAttribute("src");
        playingIndex = -1;
      } else if (playingIndex > index) {
        playingIndex -= 1;
      }
      renderPlaylist();
      savePlaylist();
    }

    function renderPlaylist() {
      if (!nodes.playlistList) return;
      nodes.playlistList.replaceChildren();
      playlist.forEach((track, index) => {
        const item = document.createElement("li");
        item.className = "native-list-item";

        const copy = document.createElement("div");
        copy.className = "native-list-copy";
        const name = document.createElement("strong");
        name.textContent = track.name;
        const size = document.createElement("span");
        size.textContent = `${track.source === "ble" ? t("bluetooth_source_ble") : t("bluetooth_source_local")} · ${formatBytes(track.size)}`;
        copy.append(name, size);

        const actions = document.createElement("div");
        actions.className = "native-list-actions";
        actions.append(
          actionButton("▶", () => playIndex(index)),
          actionButton("✕", () => removeFromPlaylist(index)),
        );

        item.append(copy, actions);
        nodes.playlistList.append(item);
      });
    }

    async function playIndex(index) {
      if (index < 0 || index >= playlist.length) return;
      const track = playlist[index];
      playingIndex = index;
      renderPlaylist();

      let url = track.dataUrl || "";
      if (!url && track.source === "ble") {
        try {
          url = await fetchReceivedFile({ name: track.name, size: track.size });
          track.dataUrl = url;
        } catch (error) {
          setStatus(error?.message || t("bluetooth_error_play"), "error");
          return;
        }
      }
      if (!url) {
        setStatus(t("bluetooth_error_unavailable"), "error");
        return;
      }

      if (objectUrl) URL.revokeObjectURL(objectUrl);
      objectUrl = URL.createObjectURL(await dataUrlToBlob(url));

      if (nodes.audio) nodes.audio.src = objectUrl;
      if (nodes.playerTitle) nodes.playerTitle.textContent = track.name;
      if (nodes.playerSubtitle) {
        nodes.playerSubtitle.textContent =
          track.source === "ble"
            ? t("bluetooth_media_ble")
            : t("bluetooth_media_local");
      }
      updateMediaSession(track);
      try {
        await nodes.audio?.play();
      } catch (_error) {
        setStatus(t("bluetooth_error_playback"), "error");
      }
    }

    async function dataUrlToBlob(dataUrl) {
      const response = await fetch(dataUrl);
      return response.blob();
    }

    function updateMediaSession(track) {
      if (!("mediaSession" in navigator)) return;
      try {
        navigator.mediaSession.metadata = new MediaMetadata({
          title: track?.name || "ESP32 Admin",
          artist: track?.source === "ble" ? "ESP32" : "Móvil",
          album: "Bluetooth",
        });
      } catch (_error) {
        // Algunos navegadores no aceptan los metadatos: no es critico.
      }
    }

    function setMediaHandler(action, handler) {
      if (!("mediaSession" in navigator)) return;
      try {
        navigator.mediaSession.setActionHandler(action, handler);
      } catch (_error) {
        // El navegador no admite esa accion.
      }
    }

    function installMediaSession() {
      if (!("mediaSession" in navigator)) return;
      setMediaHandler("play", () => nodes.audio?.play().catch(() => {}));
      setMediaHandler("pause", () => nodes.audio?.pause());
      setMediaHandler("stop", () => {
        nodes.audio?.pause();
        if (nodes.audio) nodes.audio.currentTime = 0;
      });
      setMediaHandler("previoustrack", () => playIndex(playingIndex - 1));
      setMediaHandler("nexttrack", () => playIndex(playingIndex + 1));
      setMediaHandler("seekbackward", (details) => {
        if (!nodes.audio) return;
        nodes.audio.currentTime = Math.max(0, nodes.audio.currentTime - (details?.seekOffset || 10));
      });
      setMediaHandler("seekforward", (details) => {
        if (!nodes.audio) return;
        nodes.audio.currentTime += details?.seekOffset || 10;
      });
    }

    async function savePlaylist() {
      // Solo se guardan las pistas que se pueden recuperar del ESP32: los
      // archivos del movil no se pueden serializar.
      const tracks = playlist
        .filter((track) => track.source === "ble")
        .map((track) => ({ id: track.id, name: track.name, size: track.size, source: track.source }));
      try {
        await invokeNative(MODULE_ID, "storage.write", {
          path: PLAYLIST_FILE,
          content: JSON.stringify(tracks),
        });
      } catch (_error) {
        // La lista es opcional.
      }
    }

    async function loadPlaylist() {
      try {
        const result = await invokeNative(MODULE_ID, "storage.read", { path: PLAYLIST_FILE });
        if (!result?.content) return;
        const parsed = JSON.parse(result.content);
        if (!Array.isArray(parsed)) return;
        for (const track of parsed) {
          if (typeof track?.name === "string") {
            playlist.push({
              id: track.id || `ble:${track.name}`,
              name: track.name,
              size: Number(track.size) || 0,
              source: "ble",
              dataUrl: "",
            });
          }
        }
        renderPlaylist();
      } catch (_error) {
        // Sin lista guardada.
      }
    }

    async function addLocalFiles(files) {
      for (const file of Array.from(files || [])) {
        addToPlaylist({
          id: `local:${file.name}:${file.size}:${Date.now()}`,
          name: file.name,
          size: file.size,
          source: "local",
          dataUrl: URL.createObjectURL(file),
        });
      }
      setStatus(t("bluetooth_status_local_added", { count: files?.length || 0 }), "ok");
    }

    // -------------------------------------------------------------------------
    // Arranque
    // -------------------------------------------------------------------------

    async function start() {
      installMediaSession();
      if (nodes.service) nodes.service.textContent = SERVICE_UUID;
      if (nodes.chunk) nodes.chunk.textContent = `${DEFAULT_CHUNK_BYTES} B`;

      // El listado dice que documentos existen: leer uno que todavia no esta
      // guardado seria un 404 que el navegador apunta en la consola aunque el
      // codigo lo maneje.
      let documents = [];
      try {
        const listed = await invokeNative(MODULE_ID, "storage.list", {});
        documents = Array.isArray(listed?.files)
          ? listed.files.map((file) => String(file?.name || ""))
          : [];
      } catch (_error) {
        // Sin listado se intenta leer igualmente: el 404 se maneja.
        documents = [CACHE_FILE, PLAYLIST_FILE];
      }

      if (documents.includes(CACHE_FILE)) {
        const cached = await loadCache();
        if (cached) {
          renderDeviceStatus(cached);
        }
      }
      if (documents.includes(PLAYLIST_FILE)) {
        await loadPlaylist();
      }
      await checkRequirements();
      await refreshStatus();
    }

    // Vuelve a pintar la seccion con el idioma activo.
    function render() {
      renderReceived(receivedFiles);
      renderPlaylist();
      const texts = {
        pending: t("bluetooth_badge_idle"),
        ready: t("bluetooth_badge_connected"),
        busy: t("bluetooth_badge_busy"),
        error: t("bluetooth_badge_error"),
      };
      setBadge(badgeState, texts[badgeState] || texts.pending);
    }

    nodes.connect?.addEventListener("click", connect);
    nodes.disconnect?.addEventListener("click", disconnect);
    nodes.refresh?.addEventListener("click", refreshStatus);
    nodes.fileInput?.addEventListener("change", (event) => {
      sendSelectedFiles(event.target.files);
      event.target.value = "";
    });
    nodes.localInput?.addEventListener("change", (event) => {
      addLocalFiles(event.target.files);
      event.target.value = "";
    });
    nodes.playerPrevious?.addEventListener("click", () => playIndex(playingIndex - 1));
    nodes.playerNext?.addEventListener("click", () => playIndex(playingIndex + 1));
    nodes.playerToggle?.addEventListener("click", () => {
      if (!nodes.audio) return;
      if (nodes.audio.paused) {
        if (playingIndex < 0) {
          playIndex(0);
          return;
        }
        nodes.audio.play().catch(() => {});
        return;
      }
      nodes.audio.pause();
    });
    nodes.audio?.addEventListener("ended", () => playIndex(playingIndex + 1));
    nodes.audio?.addEventListener("pause", () => {
      if (nodes.playerToggle) nodes.playerToggle.textContent = "▶";
    });
    nodes.audio?.addEventListener("play", () => {
      if (nodes.playerToggle) nodes.playerToggle.textContent = "⏸";
    });

    start();

    return { load: refreshStatus, render };
  })();

  // ---------------------------------------------------------------------
  // Modulos instalados en caliente
  // ---------------------------------------------------------------------

  function permissionLabels(permissions) {
    const labels = [];
    if (permissions?.storage) labels.push(t("perm_storage"));
    if (permissions?.http) labels.push(t("perm_http"));
    if (permissions?.metrics) labels.push(t("perm_metrics"));
    if (permissions?.schedule) labels.push(t("perm_schedule"));
    if (permissions?.log) labels.push(t("perm_log"));
    if (permissions?.bluetooth) labels.push(t("perm_bluetooth"));
    if (permissions?.camera) labels.push(t("perm_camera"));
    return labels;
  }

  async function loadInstalledModules() {
    const payload = await requestJson("/api/modules/catalog");
    const modules = Array.isArray(payload?.modules) ? payload.modules : [];
    state.installedModules = modules;
    renderInstalledModuleList();
    syncInstalledModuleViews();
    return modules;
  }

  function renderInstalledModuleList() {
    if (!elements.installedModuleList) return;
    elements.installedModuleList.replaceChildren();

    if (!state.installedModules.length) {
      const empty = document.createElement("p");
      empty.className = "schedule-empty";
      empty.textContent = t("installed_modules_empty");
      elements.installedModuleList.append(empty);
      return;
    }

    for (const descriptor of state.installedModules) {
      const label = descriptor.label || descriptor.id;
      const row = document.createElement("div");
      row.className = "module-row module-row--installed";

      const copy = document.createElement("div");
      copy.className = "module-row-copy";
      const title = document.createElement("strong");
      title.textContent = label;
      const hint = document.createElement("span");
      const permissions = permissionLabels(descriptor.permissions);
      const permissionText = permissions.length
        ? t("module_permissions", { permissions: permissions.join(", ") })
        : t("module_no_permissions");
      hint.textContent = `${t("module_version", { version: descriptor.version || "—" })} · ${permissionText}`;
      copy.append(title, hint);

      const actions = document.createElement("div");
      actions.className = "module-row-actions";

      const open = document.createElement("button");
      open.className = "button button--quiet";
      open.type = "button";
      open.textContent = t("open_module");
      open.addEventListener("click", () => setActiveModule(descriptor.id, { updateUrl: true }));

      const control = document.createElement("label");
      control.className = "switch";
      const input = document.createElement("input");
      input.type = "checkbox";
      input.checked = Boolean(descriptor.enabled);
      input.setAttribute("aria-label", t("module_toggle_aria", { label }));
      const track = document.createElement("span");
      track.className = "switch-track";
      track.setAttribute("aria-hidden", "true");
      control.append(input, track);
      input.addEventListener("change", () => toggleInstalledModule(descriptor, input.checked));

      const uninstall = document.createElement("button");
      uninstall.className = "button button--quiet";
      uninstall.type = "button";
      uninstall.textContent = t("uninstall_module");
      uninstall.addEventListener("click", () => uninstallInstalledModule(descriptor));

      // Los modulos integrados vienen con el firmware: no se desinstalan.
      if (descriptor.origin !== "builtin") {
        actions.append(open, control, uninstall);
      } else {
        actions.append(open, control);
      }
      row.append(copy, actions);
      elements.installedModuleList.append(row);
    }
  }

  async function toggleInstalledModule(descriptor, enabled) {
    try {
      await requestJson(
        `/api/modules/${encodeURIComponent(descriptor.id)}/${enabled ? "enable" : "disable"}`,
        { method: "POST" },
      );
      await loadInstalledModules();
      showToast(
        enabled
          ? t("toast_module_enabled", { label: descriptor.label || descriptor.id })
          : t("toast_module_disabled", { label: descriptor.label || descriptor.id }),
        "success",
      );
    } catch (error) {
      showRequestError(error, t("toast_module_toggle_failed"));
      await loadInstalledModules().catch(() => {});
    }
  }

  async function uninstallInstalledModule(descriptor) {
    const label = descriptor.label || descriptor.id;
    const confirmed = await confirmAction({
      title: t("uninstall_module"),
      text: t("uninstall_module_confirm", { label }),
      confirmText: t("uninstall_module"),
      cancelText: t("dialog_cancel"),
      danger: true,
    });
    if (!confirmed) return;

    try {
      await requestJson(`/api/modules/${encodeURIComponent(descriptor.id)}`, { method: "DELETE" });
      await loadInstalledModules();
      showToast(t("uninstall_module_success", { label }), "success");
    } catch (error) {
      showRequestError(error, t("uninstall_module_failed"));
    }
  }

  // Crea (o actualiza) la entrada del menu y la vista de un modulo instalado.
  function ensureInstalledModuleView(descriptor) {
    if (!elements.nav || !elements.content) return;
    const id = descriptor.id;
    const label = descriptor.label || id;

    let navItem = elements.nav.querySelector(`[data-installed-nav="${id}"]`);
    if (!navItem) {
      navItem = document.createElement("a");
      navItem.className = "nav-item";
      navItem.href = `#${id}`;
      navItem.dataset.navSection = id;
      navItem.dataset.installedNav = id;
      navItem.setAttribute("aria-controls", `module-${id}`);
      navItem.innerHTML =
        '<svg viewBox="0 0 24 24" fill="none" aria-hidden="true">' +
        '<path d="M10 4.5h4v3.2a2 2 0 0 0 2 2h3.3v4h-3.3a2 2 0 0 0-2 2v3.3h-4v-3.3a2 2 0 0 0-2-2H4.7v-4H8a2 2 0 0 0 2-2V4.5Z" stroke="currentColor" stroke-width="1.5" stroke-linejoin="round"/></svg>';
      const text = document.createElement("span");
      navItem.append(text);
      navItem.addEventListener("click", (event) => {
        event.preventDefault();
        setActiveModule(id, { updateUrl: true });
        if (isMobileLayout()) {
          setSidebarOpen(false);
        }
      });
      elements.nav.append(navItem);
      elements.navItems.push(navItem);
    }
    const navLabel = navItem.querySelector("span");
    if (navLabel) navLabel.textContent = label;

    const source = `/modules/${id}/${descriptor.entry || "index.html"}`;
    let view = elements.content.querySelector(`[data-installed-module="${id}"]`);
    if (!view) {
      view = document.createElement("section");
      view.className = "module-view content-section installed-module-view";
      view.id = `module-${id}`;
      view.dataset.moduleView = "";
      view.dataset.installedModule = id;
      view.hidden = true;

      const heading = document.createElement("div");
      heading.className = "section-heading";
      const headingCopy = document.createElement("div");
      const title = document.createElement("h2");
      title.textContent = label;
      const subtitle = document.createElement("p");
      subtitle.textContent = descriptor.description || "";
      headingCopy.append(title, subtitle);
      const reload = document.createElement("button");
      reload.className = "button button--quiet";
      reload.type = "button";
      reload.textContent = t("module_frame_reload");
      reload.addEventListener("click", () => {
        const frame = state.moduleFrames.get(id);
        if (frame) frame.setAttribute("src", source);
      });
      heading.append(headingCopy, reload);

      const frame = document.createElement("iframe");
      frame.className = "module-frame";
      frame.title = label;
      // El marco se ejecuta sin acceso al mismo origen: no puede tocar el
      // panel ni sus datos (con "allow-same-origin" podria leer su token y
      // su DOM). Solo puede hablar con el puente.
      frame.setAttribute("sandbox", "allow-scripts");
      frame.setAttribute("referrerpolicy", "no-referrer");
      frame.addEventListener("load", () => sendModuleHello(id));
      frame.src = source;

      view.append(heading, frame);
      elements.content.append(view);
      elements.moduleViews.push(view);
      state.moduleFrames.set(id, frame);
    } else {
      const frame = view.querySelector("iframe");
      if (frame && frame.getAttribute("src") !== source) {
        frame.setAttribute("src", source);
      }
    }
  }

  function syncInstalledModuleViews() {
    if (!elements.nav || !elements.content) return;
    const installedIds = new Set(state.installedModules.map((descriptor) => descriptor.id));

    for (const item of Array.from(elements.nav.querySelectorAll("[data-installed-nav]"))) {
      if (!installedIds.has(item.dataset.installedNav)) {
        item.remove();
        elements.navItems = elements.navItems.filter((entry) => entry !== item);
      }
    }
    for (const view of Array.from(elements.content.querySelectorAll("[data-installed-module]"))) {
      if (!installedIds.has(view.dataset.installedModule)) {
        state.moduleFrames.delete(view.dataset.installedModule);
        view.remove();
        elements.moduleViews = elements.moduleViews.filter((entry) => entry !== view);
      }
    }

    for (const descriptor of state.installedModules) {
      ensureInstalledModuleView(descriptor);
    }

    if (!knownModuleIds().includes(state.activeModule)) {
      setActiveModule("settings", { updateUrl: true, skipLoad: true });
    }
  }

  // Puente entre el panel y los modulos: el marco pide acciones y el panel
  // las ejecuta con el token de administracion.
  function sendModuleHello(id) {
    const frame = state.moduleFrames.get(id);
    // El descriptor es el de un paquete instalado por el usuario.
    const descriptor = state.installedModules.find((entry) => entry.id === id);
    if (!frame?.contentWindow || !descriptor) return;
    frame.contentWindow.postMessage(
      {
        source: "esp32-admin",
        type: "hello",
        id,
        locale: state.locale,
        permissions: descriptor.permissions || {},
        entry: descriptor.entry || "index.html",
      },
      "*",
    );
  }

  // Convierte un blob en una URL de datos para pasarla a un modulo.
  function blobToDataUrl(blob) {
    return new Promise((resolve, reject) => {
      const reader = new FileReader();
      reader.onload = () => resolve(String(reader.result || ""));
      reader.onerror = () => reject(new Error(t("module_load_failed")));
      reader.readAsDataURL(blob);
    });
  }

  async function handleModuleMessage(id, frame, data) {
    if (data.type === "ready") {
      sendModuleHello(id);
      return;
    }
    if (data.type !== "request") return;

    const action = typeof data.action === "string" ? data.action : "";
    if (!action) return;

    let response;
    try {
      if (action === "asset") {
        // El modulo pide un fichero de su almacenamiento privado. Lo sirve el
        // firmware, que solo le deja leer su propio directorio: asi no puede
        // ver los datos de otro modulo ni los del area privada del panel. El
        // panel lo descarga con su token y lo devuelve como URL de datos: el
        // firmware no tiene que gastar memoria con imagenes grandes.
        const path = typeof data.params?.path === "string" ? data.params.path : "";
        if (!path) {
          throw new Error(t("module_load_failed"));
        }
        const { blob } = await requestBlob(
          `/api/modules/${encodeURIComponent(id)}/asset?path=${encodeURIComponent(path)}`,
        );
        response = {
          source: "esp32-admin",
          type: "response",
          id: data.id || "",
          ok: true,
          result: {
            data_url: await blobToDataUrl(blob),
            content_type: blob.type || "",
          },
        };
      } else {
        const payload = await requestJson(`/api/modules/${encodeURIComponent(id)}/invoke`, {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ action, params: data.params || {} }),
        });
        response = {
          source: "esp32-admin",
          type: "response",
          id: data.id || "",
          ok: true,
          result: payload?.result ?? null,
        };
      }
    } catch (error) {
      response = {
        source: "esp32-admin",
        type: "response",
        id: data.id || "",
        ok: false,
        error: { message: error?.message || t("module_load_failed") },
      };
    }
    frame.contentWindow?.postMessage(response, "*");
  }

  window.addEventListener("message", (event) => {
    const data = event.data;
    if (!data || typeof data !== "object" || data.source !== "esp32-module") return;
    for (const [id, frame] of state.moduleFrames) {
      // El marco tiene origen opaco (sandbox sin allow-same-origin): se
      // comprueba el marco que envio el mensaje, no el origen.
      if (event.source !== frame.contentWindow) continue;
      handleModuleMessage(id, frame, data).catch(() => {});
      return;
    }
  });

  // ---------------------------------------------------------------------
  // Instalador de paquetes (.zip)
  // ---------------------------------------------------------------------

  const ZIP_SIGNATURE_LOCAL = 0x04034b50;
  const ZIP_SIGNATURE_CENTRAL = 0x02014b50;
  const ZIP_SIGNATURE_END = 0x06054b50;

  async function inflateZipEntry(bytes) {
    if (typeof DecompressionStream === "undefined") {
      throw new Error(t("install_module_failed"));
    }
    const stream = new Blob([bytes])
      .stream()
      .pipeThrough(new DecompressionStream("deflate-raw"));
    const buffer = await new Response(stream).arrayBuffer();
    return new Uint8Array(buffer);
  }

  function readZipDirectory(buffer) {
    const view = new DataView(buffer);
    const bytes = new Uint8Array(buffer);
    if (bytes.length < 22) throw new Error(t("install_module_no_manifest"));

    let end = -1;
    const lowest = Math.max(0, bytes.length - 22 - 0xffff);
    for (let offset = bytes.length - 22; offset >= lowest; offset -= 1) {
      if (view.getUint32(offset, true) === ZIP_SIGNATURE_END) {
        end = offset;
        break;
      }
    }
    if (end < 0) throw new Error(t("install_module_no_manifest"));

    const count = view.getUint16(end + 10, true);
    let offset = view.getUint32(end + 16, true);
    const entries = [];
    for (let index = 0; index < count; index += 1) {
      if (offset + 46 > bytes.length || view.getUint32(offset, true) !== ZIP_SIGNATURE_CENTRAL) {
        throw new Error(t("install_module_no_manifest"));
      }
      const method = view.getUint16(offset + 10, true);
      const compressedSize = view.getUint32(offset + 20, true);
      const nameLength = view.getUint16(offset + 28, true);
      const extraLength = view.getUint16(offset + 30, true);
      const commentLength = view.getUint16(offset + 32, true);
      const localOffset = view.getUint32(offset + 42, true);
      const name = new TextDecoder().decode(bytes.subarray(offset + 46, offset + 46 + nameLength));
      entries.push({ name, method, compressedSize, localOffset });
      offset += 46 + nameLength + extraLength + commentLength;
    }
    return { bytes, view, entries };
  }

  async function extractZipFiles(buffer) {
    const { bytes, view, entries } = readZipDirectory(buffer);
    const files = [];
    for (const entry of entries) {
      if (entry.name.endsWith("/")) continue;
      if (entry.localOffset + 30 > bytes.length) continue;
      if (view.getUint32(entry.localOffset, true) !== ZIP_SIGNATURE_LOCAL) continue;
      const nameLength = view.getUint16(entry.localOffset + 26, true);
      const extraLength = view.getUint16(entry.localOffset + 28, true);
      const start = entry.localOffset + 30 + nameLength + extraLength;
      const compressed = bytes.subarray(start, start + entry.compressedSize);
      let data;
      if (entry.method === 0) {
        data = compressed;
      } else if (entry.method === 8) {
        data = await inflateZipEntry(compressed);
      } else {
        throw new Error(t("install_module_failed"));
      }
      files.push({ name: entry.name, data });
    }
    return files;
  }

  function normalizePackageFiles(files) {
    const manifest = files.find(
      (file) => file.name === "module.json" || file.name.endsWith("/module.json"),
    );
    if (!manifest) return null;

    // Todos los archivos suelen venir dentro de una carpeta con el nombre del
    // modulo: esa carpeta es la raiz del paquete.
    const root = manifest.name.includes("/")
      ? manifest.name.slice(0, manifest.name.lastIndexOf("/") + 1)
      : "";

    const normalized = [];
    for (const file of files) {
      let path = file.name;
      if (root && path.startsWith(root)) path = path.slice(root.length);
      if (!path) continue;
      const parts = path.split("/");
      if (parts.some((part) => part === "." || part === "..")) continue;
      normalized.push({ path, data: file.data });
    }
    return normalized;
  }

  async function uploadModuleFile(id, path, data) {
    const target = `modules/${id}/${path}`;
    const response = await fetch(`/api/files/${encodePath(target)}`, {
      method: "PUT",
      headers: {
        ...authorizationHeaders(),
        "Content-Type": "application/octet-stream",
      },
      body: data,
    });
    if (response.ok) return;

    let message = t("install_module_failed");
    try {
      const payload = await response.json();
      if (payload?.message) message = payload.message;
    } catch (_error) {
      // La respuesta no era JSON: se mantiene el mensaje generico.
    }
    throw new Error(message);
  }

  async function installModulePackage() {
    const file = elements.modulePackageInput?.files?.[0];
    if (!file) {
      showToast(t("install_module_hint"), "error");
      return;
    }

    elements.installModule.disabled = true;
    try {
      const buffer = await file.arrayBuffer();
      const files = await extractZipFiles(buffer);
      const normalized = normalizePackageFiles(files);
      if (!normalized) throw new Error(t("install_module_no_manifest"));

      const manifestFile = normalized.find((entry) => entry.path === "module.json");
      if (!manifestFile) throw new Error(t("install_module_no_manifest"));

      let manifest;
      try {
        manifest = JSON.parse(new TextDecoder().decode(manifestFile.data));
      } catch (_error) {
        throw new Error(t("install_module_no_manifest"));
      }

      const id = String(manifest?.id || "");
      if (!/^[a-z0-9][a-z0-9-]*$/.test(id)) throw new Error(t("install_module_invalid_id"));
      // Las secciones del panel no son paquetes: no se pueden instalar ni
      // sustituir por un paquete del usuario.
      if (NATIVE_SECTION_IDS.includes(id)) throw new Error(t("install_module_reserved_id"));

      // Los hosts que indique el administrador se anaden a los permitidos por
      // el manifiesto: el backend solo acepta los declarados en el paquete.
      const extraHosts = String(elements.moduleAllowedHosts?.value || "")
        .split(/[\s,]+/)
        .filter(Boolean);
      if (extraHosts.length) {
        manifest.http = manifest.http || {};
        const declared = Array.isArray(manifest.http.allowed_hosts) ? manifest.http.allowed_hosts : [];
        manifest.http.allowed_hosts = [...new Set([...declared, ...extraHosts])];
        manifestFile.data = new TextEncoder().encode(JSON.stringify(manifest, null, 2));
      }

      showToast(t("installing_module"));
      for (const entry of normalized) {
        await uploadModuleFile(id, entry.path, entry.data);
      }

      await requestJson("/api/modules/install", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ id }),
      });

      elements.modulePackageInput.value = "";
      elements.moduleAllowedHosts.value = "";
      await loadInstalledModules();
      showToast(t("install_module_success", { label: manifest.label || id }), "success");
    } catch (error) {
      showToast(error?.message || t("install_module_failed"), "error");
    } finally {
      elements.installModule.disabled = false;
    }
  }

  function loadModuleData(moduleId) {
    // Una sección desactivada no se consulta: el firmware respondería 403
    // (module_disabled) y el navegador lo anotaría como error en la consola.
    if (!isModuleEnabled(moduleId)) return;
    const loaders = {
      metrics: loadMetrics,
      files: loadFiles,
      cron: loadSchedules,
      terminal: loadTerminalCommands,
      records: async () => {
        await Promise.all([loadRecords(), loadDatabaseStatus()]);
      },
      cameras: () => cameraSection.load(),
      bluetooth: () => bluetoothSection.load(),
      settings: async () => {
        await loadModules();
        // Un fallo al leer el catalogo no debe impedir ver el resto de los
        // ajustes: el error se informa al pulsar "Actualizar".
        await loadInstalledModules().catch(() => {});
        await loadTunnelStatus();
        if (!isModuleEnabled("cron")) return;
        await loadSchedulerSettings();
      },
    };
    const loader = loaders[moduleId];
    if (!loader) return;
    loader().catch((error) => showRequestError(error, t("toast_module_load_failed")));
  }

  async function refreshAll({ includeFiles = false, includeSchedules = false, includeMetrics = true } = {}) {
    const tasks = [loadHealth()];
    if (includeMetrics && isModuleEnabled("metrics")) {
      tasks.push(loadMetrics());
    }
    if (includeFiles && isModuleEnabled("files")) tasks.push(loadFiles());
    if (includeSchedules && isModuleEnabled("cron")) tasks.push(loadSchedules());
    const results = await Promise.allSettled(tasks);
    const failure = results.find((result) => result.status === "rejected");
    if (failure) throw failure.reason;
  }

  async function uploadFiles(fileList) {
    const files = Array.from(fileList || []);
    if (!files.length) return;

    for (const file of files) {
      if (file.size > MAX_UPLOAD_BYTES) {
        showToast(t("file_too_large", { name: file.name }), "error");
        continue;
      }

      const targetPath = joinPath(state.currentDirectory, file.name);
      try {
        await requestJson(`/api/files/${encodePath(targetPath)}`, {
          method: "PUT",
          headers: { "Content-Type": file.type || "application/octet-stream" },
          body: file,
        });
        showToast(t("file_published", { name: file.name }), "success");
      } catch (error) {
        showToast(error.message || t("upload_failed", { name: file.name }), "error");
      }
    }

    elements.fileInput.value = "";
    await loadFiles().catch((error) => showToast(error.message, "error"));
  }

  async function createDirectory() {
    const requestedName = await promptText({
      title: t("new_folder"),
      text: t("new_folder_prompt"),
      placeholder: t("new_folder_placeholder"),
      confirmText: t("dialog_create"),
      invalidMessage: t("folder_name_empty"),
    });
    if (requestedName === null) return;

    const name = requestedName.trim();
    if (!name) {
      showToast(t("folder_name_empty"), "error");
      return;
    }

    const path = joinPath(state.currentDirectory, name);
    try {
      await requestJson("/api/directories", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ path }),
      });
      showToast(t("folder_created", { name }), "success");
      await loadFiles();
    } catch (error) {
      showToast(error.message || t("folder_create_failed"), "error");
    }
  }

  async function downloadFileEntry(entry) {
    try {
      const { blob } = await requestBlob(`/api/files/download?path=${encodeURIComponent(entry.path)}`);
      saveBlob(blob, entry.name);
      showToast(t("file_downloaded", { name: entry.name }), "success");
    } catch (error) {
      showRequestError(error, t("file_download_failed", { name: entry.name }));
    }
  }

  async function deleteEntry(entry) {
    const isDirectory = Boolean(entry.directory);
    const question = isDirectory
      ? t("confirm_delete_folder", { name: entry.name })
      : t("confirm_delete_file", { name: entry.name });
    const confirmed = await confirmAction({
      title: isDirectory ? t("confirm_delete_folder_title") : t("confirm_delete_file_title"),
      text: question,
      confirmText: t("dialog_delete"),
      cancelText: t("dialog_cancel"),
      danger: true,
    });
    if (!confirmed) return;

    try {
      await requestJson(`/api/files/${encodePath(entry.path)}`, { method: "DELETE" });
      showToast(t("file_deleted", { name: entry.name }), "success");
      await loadFiles();
    } catch (error) {
      showToast(error.message || t("file_delete_failed", { name: entry.name }), "error");
    }
  }

  function saveToken() {
    state.token = elements.tokenInput.value.trim();
    if (state.token) {
      sessionStorage.setItem(TOKEN_STORAGE_KEY, state.token);
    } else {
      sessionStorage.removeItem(TOKEN_STORAGE_KEY);
    }
    showToast(state.token ? t("token_saved") : t("token_removed"), "success");
    // Con el token nuevo se recarga lo que antes no se pudo pedir (si el
    // arranque no tenia token, el menu de modulos se quedo vacio).
    loadModules()
      .then(() =>
        refreshAll({
          includeFiles: state.activeModule === "files",
          includeSchedules: state.activeModule === "cron",
        }),
      )
      .then(() => loadModuleData(state.activeModule))
      .catch((error) => showRequestError(error, t("panel_update_failed")));
  }

  async function saveTimezone(event) {
    event.preventDefault();
    const hours = Number(elements.timezoneOffset.value);
    // El campo se rellena en horas (-3 para Buenos Aires) y el firmware
    // guarda el desfase en minutos.
    const offset = offsetHoursToMinutes(hours);
    if (!Number.isFinite(hours) || hours < -12 || hours > 14) {
      showToast(t("offset_invalid"), "error");
      return;
    }
    try {
      const settings = await requestJson("/api/scheduler/settings", {
        method: "PUT",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ timezone_offset_minutes: offset }),
      });
      state.timezoneOffsetMinutes = Number(settings?.timezone_offset_minutes ?? offset);
      elements.timezoneOffset.value = String(offsetMinutesToHours(state.timezoneOffsetMinutes));
      showToast(t("offset_saved"), "success");
      if (state.activeModule === "cron") await loadSchedules();
    } catch (error) {
      showRequestError(error, t("offset_save_failed"));
    }
  }

  function setupNavigation() {
    for (const item of elements.navItems) {
      item.addEventListener("click", (event) => {
        event.preventDefault();
        setActiveModule(item.dataset.navSection, { updateUrl: true });
        if (isMobileLayout()) {
          setSidebarOpen(false);
        }
      });
    }

    const restoreModule = () => setActiveModule(moduleFromLocation());
    window.addEventListener("popstate", restoreModule);
    window.addEventListener("hashchange", restoreModule);
  }

  elements.themeToggle.addEventListener("click", toggleTheme);
  for (const option of elements.themeOptions) {
    option.addEventListener("click", () => {
      const theme = option.dataset.themeOption;
      if (theme !== "light" && theme !== "dark") return;
      applyTheme(theme);
      storeTheme(theme);
    });
  }
  for (const option of elements.accentOptions) {
    option.addEventListener("click", () => setAccent(option.dataset.accentOption));
  }
  elements.menuToggle.addEventListener("click", () => {
    if (isMobileLayout()) {
      setSidebarOpen(true);
    } else {
      setSidebarCollapsed(false);
    }
  });
  elements.sidebarCollapse.addEventListener("click", () => setSidebarCollapsed(true));
  elements.sidebarClose.addEventListener("click", () => setSidebarOpen(false));
  elements.sidebarBackdrop.addEventListener("click", () => setSidebarOpen(false));

  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && state.sidebarOpen) {
      setSidebarOpen(false);
      elements.menuToggle.focus();
    }
  });

  window.matchMedia(MOBILE_BREAKPOINT).addEventListener("change", () => {
    setSidebarOpen(false);
  });

  elements.tokenInput.value = state.token;
  elements.saveToken.addEventListener("click", saveToken);
  elements.tokenInput.addEventListener("keydown", (event) => {
    if (event.key === "Enter") saveToken();
  });

  elements.fileInput.addEventListener("change", () => uploadFiles(elements.fileInput.files));
  elements.createDirectory.addEventListener("click", createDirectory);
  elements.freeMemory?.addEventListener("click", freeMemory);
  elements.restartDevice?.addEventListener("click", restartDevice);
  elements.refreshFiles.addEventListener("click", () => {
    elements.refreshFiles.disabled = true;
    loadFiles()
      .catch((error) => showToast(error.message, "error"))
      .finally(() => {
        elements.refreshFiles.disabled = false;
      });
  });

  for (const eventName of ["dragenter", "dragover"]) {
    elements.dropZone.addEventListener(eventName, (event) => {
      event.preventDefault();
      elements.dropZone.classList.add("is-dragging");
    });
  }

  for (const eventName of ["dragleave", "drop"]) {
    elements.dropZone.addEventListener(eventName, (event) => {
      event.preventDefault();
      elements.dropZone.classList.remove("is-dragging");
    });
  }

  elements.dropZone.addEventListener("drop", (event) => {
    uploadFiles(event.dataTransfer?.files);
  });

  elements.scheduleForm.addEventListener("submit", submitSchedule);
  elements.scheduleMethod.addEventListener("change", updateScheduleBodyVisibility);
  elements.cancelScheduleEdit.addEventListener("click", resetScheduleForm);
  elements.refreshSchedules.addEventListener("click", () => {
    elements.refreshSchedules.disabled = true;
    loadSchedules()
      .catch((error) => showRequestError(error, t("tasks_load_failed")))
      .finally(() => {
        elements.refreshSchedules.disabled = false;
      });
  });
  elements.timezoneForm.addEventListener("submit", saveTimezone);
  elements.recordForm.addEventListener("submit", saveRecord);
  elements.cancelRecordEdit.addEventListener("click", resetRecordForm);
  elements.refreshRecords.addEventListener("click", () => {
    elements.refreshRecords.disabled = true;
    const loader = state.recordsTab === "tables" ? loadRecordTables : loadRecords;
    loader()
      .then(() => loadDatabaseStatus())
      .catch((error) =>
        showRequestError(error, t(state.recordsTab === "tables" ? "custom_tables_load_failed" : "records_load_failed")),
      )
      .finally(() => {
        elements.refreshRecords.disabled = false;
      });
  });
  for (const tab of elements.recordsTabs) {
    tab.addEventListener("click", () => switchRecordsTab(tab.dataset.recordsTab));
  }
  elements.createRecordTable.addEventListener("click", () => {
    resetRecordTableForm();
    elements.recordTableName.focus();
  });
  elements.addRecordTableField.addEventListener("click", () => {
    if (state.recordTableFields.length >= MAXIMUM_RECORD_TABLE_FIELDS) {
      showToast(t("custom_table_fields_limit"), "error");
      return;
    }
    state.recordTableFields.push({ name: "", type: "text", required: false });
    renderRecordTableFields();
  });
  elements.recordTableForm.addEventListener("submit", saveRecordTable);
  elements.cancelRecordTableEdit.addEventListener("click", resetRecordTableForm);
  elements.addRecordRow.addEventListener("click", showRecordRowForm);
  elements.recordRowsPrevious.addEventListener("click", () => moveRecordRowsPage(-1));
  elements.recordRowsNext.addEventListener("click", () => moveRecordRowsPage(1));
  elements.recordRowForm.addEventListener("submit", saveRecordRow);
  elements.cancelRecordRowEdit.addEventListener("click", resetRecordRowForm);
  // El panel de copia de seguridad puede faltar si el dispositivo tiene una
  // version antigua de los recursos publicados.
  elements.databaseBackupDownload?.addEventListener("click", downloadDatabaseBackup);
  elements.databaseBackupRestore?.addEventListener("change", () => {
    const file = elements.databaseBackupRestore.files?.[0];
    elements.databaseBackupRestore.value = "";
    restoreDatabaseBackup(file);
  });
  elements.terminalForm.addEventListener("submit", submitTerminal);
  elements.clearTerminal.addEventListener("click", clearTerminalOutput);
  elements.terminalInput.addEventListener("keydown", (event) => {
    if (event.key === "ArrowUp") {
      event.preventDefault();
      recallTerminalHistory(-1);
    } else if (event.key === "ArrowDown") {
      event.preventDefault();
      recallTerminalHistory(1);
    }
  });
  if (elements.localeSelect) {
    elements.localeSelect.value = state.locale;
    elements.localeSelect.addEventListener("change", saveLocale);
  }
  elements.refreshModules.addEventListener("click", () => {
    elements.refreshModules.disabled = true;
    loadModules()
      .catch((error) => showRequestError(error, t("modules_load_failed")))
      .finally(() => {
        elements.refreshModules.disabled = false;
      });
  });
  // El panel de modulos instalados puede faltar si el dispositivo tiene una
  // version antigua de los recursos publicados.
  elements.refreshInstalledModules?.addEventListener("click", () => {
    elements.refreshInstalledModules.disabled = true;
    loadInstalledModules()
      .catch((error) => showRequestError(error, t("modules_load_failed")))
      .finally(() => {
        elements.refreshInstalledModules.disabled = false;
      });
  });
  elements.installModule?.addEventListener("click", installModulePackage);
  // El panel del tunel puede faltar si el dispositivo tiene una version
  // antigua de los recursos publicados.
  elements.refreshTunnel?.addEventListener("click", () => {
    elements.refreshTunnel.disabled = true;
    loadTunnelStatus()
      .catch((error) => showRequestError(error, t("toast_tunnel_load_failed")))
      .finally(() => {
        elements.refreshTunnel.disabled = false;
      });
  });
  elements.copyTunnelUrl?.addEventListener("click", copyTunnelUrl);
  elements.openTunnelUrl?.addEventListener("click", (event) => {
    // Sin URL activa el enlace no debe navegar a ningun sitio.
    if (!state.lastTunnel?.url) {
      event.preventDefault();
    }
  });

  applyTranslations();
  renderTunnelStatus(state.lastTunnel);
  document.documentElement.lang = state.locale;
  applyTheme(readStoredTheme());
  applyAccent(readStoredAccent());
  setSidebarCollapsed(readStoredSidebarCollapsed(), { persist: false });
  setSidebarOpen(false);
  setupNavigation();
  updateScheduleBodyVisibility();
  resetRecordForm();
  resetRecordTableForm();
  resetRecordRowForm();

  const initialModule = moduleFromLocation();
  setActiveModule(initialModule, { skipLoad: true });

  loadLocale().catch(() => {});
  loadSiteName().catch(() => {});

  // Primero el estado del aparato: /api/health publica si la API exige token,
  // y así el arranque no pide /api/modules cuando ya se sabe que daría 401.
  refreshAll({ includeMetrics: false })
    .catch((error) => {
      renderDeviceOffline("connection_error");
      showRequestError(error, t("contact_failed"));
    })
    .then(() => loadModules())
    .then(() => loadInstalledModules().catch(() => {}))
    .then(() => {
      // El catalogo ya esta cargado: la direccion puede apuntar a un modulo
      // instalado que no se conocia al arrancar.
      const hash = window.location.hash.slice(1);
      const requested = moduleFromLocation();
      if (requested === "metrics" && hash && hash !== "metrics") {
        window.history.replaceState({ module: "metrics" }, "", "#metrics");
      }
      if (requested !== state.activeModule) {
        setActiveModule(requested, { updateUrl: true });
        return;
      }
      loadModuleData(state.activeModule);
    })
    .catch((error) => showRequestError(error, t("modules_status_failed")));

  // Sondeo periodico del estado. En un ESP32 cada peticion cuesta heap y
  // CPU, asi que se espacia a 15 s, se pausa con la pestana en segundo plano
  // y las metricas solo se piden si su seccion esta a la vista.
  const POLL_INTERVAL_MS = 15000;
  window.setInterval(() => {
    if (document.hidden) return;
    loadHealth().catch(() => {
      renderDeviceOffline("no_response_short");
    });
    if (state.activeModule === "metrics" && isModuleEnabled("metrics") &&
        (!state.authenticationRequired || state.token)) {
      loadMetrics().catch(() => {});
    }
  }, POLL_INTERVAL_MS);

  // Al volver a la pestana se actualiza en el acto en vez de esperar al
  // siguiente ciclo.
  document.addEventListener("visibilitychange", () => {
    if (document.hidden) return;
    loadHealth().catch(() => {});
    if (state.activeModule === "metrics" && isModuleEnabled("metrics")) {
      loadMetrics().catch(() => {});
    }
  });

  window.setInterval(() => {
    if (document.hidden) return;
    if (state.activeModule === "cron" && isModuleEnabled("cron")) {
      loadSchedules().catch(() => {});
    }
  }, 10000);
})();
