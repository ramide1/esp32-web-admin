# Componente SQLite para el panel ESP32.
#
# La amalgamacion oficial de SQLite (sqlite3.c / sqlite3.h) se compila aqui
# sin modificar y con un recorte de funcionalidades adaptadas al ESP32:
# sin WAL, sin extension loading, sin trazas y con una cache de pagina de
# 2 KiB. El VFS (sqlite_flash_vfs.c) lo escribimos nosotros para controlar
# correctamente truncate, lectura corta y sincronizacion sobre la particion
# FAT del panel.

idf_component_register(
    SRCS
        "sqlite3.c"
        "sqlite_flash_vfs.c"
    INCLUDE_DIRS
        "."
    PRIV_REQUIRES
        esp_hw_support
        freertos
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    # La aplicacion proporciona su propio VFS (sqlite_flash_vfs.c).
    SQLITE_OS_OTHER=1
    # Una sola conexion, protegida por un mutex en el servicio del panel.
    SQLITE_THREADSAFE=0
    # Recorte de funcionalidades que el panel no usa.
#
# Ojo: la amalgamacion lleva el parser ya generado (lemon), asi que las
# opciones que eliminan sintaxis (TRIGGER, VIEW, CTE, ALTERTABLE, ANALYZE,
# VACUUM...) o funciones que el parser llama (ATTACH, AUTHORIZATION,
# REINDEX...) no se pueden usar: la compilacion o el enlazado fallan. Solo
# se recortan las partes que no afectan al analisis sintactico.
    SQLITE_OMIT_LOAD_EXTENSION=1
    SQLITE_OMIT_WAL=1
    SQLITE_OMIT_SHARED_CACHE=1
    SQLITE_OMIT_FOREIGN_KEY=1
    SQLITE_OMIT_JSON=1
    SQLITE_OMIT_TEMPDB=1
    SQLITE_OMIT_LOOKASIDE=1
    SQLITE_OMIT_AUTOVACUUM=1
    SQLITE_OMIT_AUTORESET=1
    SQLITE_OMIT_BTREECOUNT=1
    SQLITE_OMIT_BUILTIN_TEST=1
    SQLITE_OMIT_COMPILEOPTION_DIAGS=1
    SQLITE_OMIT_FLAG_PRAGMAS=1
    SQLITE_OMIT_INTEGRITY_CHECK=1
    SQLITE_OMIT_LOCALTIME=1
    SQLITE_OMIT_QUICKBALANCE=1
    SQLITE_OMIT_TRUNCATE_OPTIMIZATION=1
    SQLITE_OMIT_XFER_OPT=1
    SQLITE_OMIT_EXPLAIN=1
    SQLITE_OMIT_AUTOINCREMENT=1
    SQLITE_OMIT_BLOB_LITERAL=1
    SQLITE_OMIT_CAST=1
    SQLITE_OMIT_CHECK=1
    SQLITE_OMIT_COMPLETE=1
    SQLITE_OMIT_DECLTYPE=1
    SQLITE_OMIT_DEPRECATED=1
    SQLITE_OMIT_DESERIALIZE=1
    SQLITE_OMIT_GET_TABLE=1
    SQLITE_OMIT_INCRBLOB=1
    SQLITE_OMIT_PARSER_TRACE=1
    SQLITE_OMIT_PROGRESS_CALLBACK=1
    SQLITE_OMIT_TCL_VARIABLE=1
    SQLITE_OMIT_TRACE=1
    SQLITE_OMIT_UTF16=1
    # Ajustes de memoria y de comportamiento.
    # YYSTACKDEPTH limita la pila del parser de lemon: con el valor por
    # defecto (100) se reservan unos 10 KB de pila y la tarea que llama a
    # SQLite desborda su pila. Con 20 basta para las consultas del panel.
    YYSTACKDEPTH=20
    SQLITE_SMALL_STACK=1
    SQLITE_DEFAULT_CACHE_SIZE=-2
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DEFAULT_SYNCHRONOUS=1
    SQLITE_DQS=0
    SQLITE_MAX_EXPR_DEPTH=0
    SQLITE_SECURE_DELETE=0
    SQLITE_TEMP_STORE=1
)

# La amalgamacion oficial genera avisos que no podemos corregir sin tocar el
# fichero original, asi que se silencian solo en esa unidad de compilacion.
set_source_files_properties("sqlite3.c" PROPERTIES COMPILE_OPTIONS "-w")
