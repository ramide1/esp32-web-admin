/*
 * VFS de SQLite sobre POSIX para el ESP32.
 *
 * SQLite espera un "sistema de archivos virtual" (VFS) que implemente un
 * conjunto de operaciones sobre ficheros. En el ESP32 la base de datos vive en
 * una particion FAT montada sobre la capa de wear levelling, que ya esta
 * expuesta en POSIX, de modo que este VFS se limita a traducir las llamadas de
 * SQLite a open/read/write/ftruncate/fsync.
 *
 * Decisiones importantes:
 *
 *  - El bloqueo entre conexiones no se implementa (la particion FAT no ofrece
 *    flock/fcntl). El servicio de base de datos del panel usa una única
 *    conexion protegida por un mutex, por lo que no puede haber concurrencia.
 *  - xTruncate sí trunca el fichero de verdad. Un VFS que devuelva SQLITE_OK
 *    sin truncar deja la base de datos inconsistente tras un rollback o un
 *    VACUUM.
 *  - xRead devuelve SQLITE_IOERR_SHORT_READ cuando no puede leer todo lo
 *    pedido, que es lo que espera el gestor de paginas de SQLite.
 *  - xAccess usa stat() y no access(): el VFS de FAT solo implementa la
 *    consulta de existencia (F_OK).
 *  - No se anuncia ninguna capacidad de E/S (SQLITE_IOCAP_*): ni LittleFS ni
 *    FAT garantizan escrituras atomicas, asi que SQLite debe usar el modo
 *    conservador.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sqlite3.h"

#define SQLITE_FLASH_VFS_NAME "flash"
/* La particion FAT del panel usa sectores de 4096 bytes. */
#define SQLITE_FLASH_SECTOR_SIZE 4096
/* Milisegundos desde el epoch juliano (SQLite) hasta el epoch Unix. */
#define SQLITE_JULIAN_UNIX_OFFSET_MS 210866760000000LL

typedef struct FlashFile {
    sqlite3_file base; /* Debe ser el primer miembro de la estructura. */
    int fd;
    int lock_level;
    /* SQLite pide que el fichero se borre al cerrarlo (diario de rollback,
     * bases temporales). */
    int delete_on_close;
    char path[256];
} FlashFile;

static int flash_close(sqlite3_file* file);
static int flash_read(sqlite3_file* file, void* buffer, int amount, sqlite3_int64 offset);
static int flash_write(sqlite3_file* file, const void* buffer, int amount, sqlite3_int64 offset);
static int flash_truncate(sqlite3_file* file, sqlite3_int64 size);
static int flash_sync(sqlite3_file* file, int flags);
static int flash_file_size(sqlite3_file* file, sqlite3_int64* size);
static int flash_lock(sqlite3_file* file, int level);
static int flash_unlock(sqlite3_file* file, int level);
static int flash_check_reserved_lock(sqlite3_file* file, int* result);
static int flash_file_control(sqlite3_file* file, int operation, void* argument);
static int flash_sector_size(sqlite3_file* file);
static int flash_device_characteristics(sqlite3_file* file);

static const sqlite3_io_methods flash_io_methods = {
    1, /* iVersion */
    flash_close,
    flash_read,
    flash_write,
    flash_truncate,
    flash_sync,
    flash_file_size,
    flash_lock,
    flash_unlock,
    flash_check_reserved_lock,
    flash_file_control,
    flash_sector_size,
    flash_device_characteristics,
    NULL, /* xShmMap (no se usa WAL) */
    NULL, /* xShmLock */
    NULL, /* xShmBarrier */
    NULL, /* xShmUnmap */
    NULL, /* xFetch (no se usa mmap) */
    NULL, /* xUnfetch */
};

static int flash_vfs_open(sqlite3_vfs* vfs, sqlite3_filename name, sqlite3_file* file, int flags,
                        int* out_flags);
static int flash_vfs_delete(sqlite3_vfs* vfs, const char* name, int sync_directory);
static int flash_vfs_access(sqlite3_vfs* vfs, const char* name, int flags, int* result);
static int flash_vfs_full_pathname(sqlite3_vfs* vfs, const char* name, int size, char* output);
static void* flash_vfs_dl_open(sqlite3_vfs* vfs, const char* path);
static void flash_vfs_dl_error(sqlite3_vfs* vfs, int size, char* message);
static void (*flash_vfs_dl_sym(sqlite3_vfs* vfs, void* handle, const char* symbol))(void);
static void flash_vfs_dl_close(sqlite3_vfs* vfs, void* handle);
static int flash_vfs_randomness(sqlite3_vfs* vfs, int size, char* output);
static int flash_vfs_sleep(sqlite3_vfs* vfs, int microseconds);
static int flash_vfs_current_time(sqlite3_vfs* vfs, double* time);
static int flash_vfs_current_time_int64(sqlite3_vfs* vfs, sqlite3_int64* time);

static sqlite3_vfs flash_vfs = {
    3, /* iVersion */
    sizeof(FlashFile),
    256, /* mxPathname */
    NULL, /* pNext */
    SQLITE_FLASH_VFS_NAME,
    NULL, /* pAppData */
    flash_vfs_open,
    flash_vfs_delete,
    flash_vfs_access,
    flash_vfs_full_pathname,
    flash_vfs_dl_open,
    flash_vfs_dl_error,
    flash_vfs_dl_sym,
    flash_vfs_dl_close,
    flash_vfs_randomness,
    flash_vfs_sleep,
    flash_vfs_current_time,
    NULL, /* xGetLastError */
    flash_vfs_current_time_int64,
    NULL, /* xSetSystemCall */
    NULL, /* xGetSystemCall */
    NULL, /* xNextSystemCall */
};

static sqlite3_int64 unix_time_ms(void) {
    struct timeval now;
    if (gettimeofday(&now, NULL) != 0) {
        return 0;
    }
    return (sqlite3_int64)now.tv_sec * 1000LL + (sqlite3_int64)now.tv_usec / 1000LL;
}

static int flash_close(sqlite3_file* file) {
    FlashFile* handle = (FlashFile*)file;
    if (handle->fd < 0) {
        return SQLITE_OK;
    }
    const int result = close(handle->fd);
    handle->fd = -1;
    handle->lock_level = SQLITE_LOCK_NONE;
    if (handle->delete_on_close) {
        /* SQLite espera que el diario de rollback y las bases temporales
         * desaparezcan al cerrar el fichero. */
        unlink(handle->path);
        handle->delete_on_close = 0;
    }
    return result == 0 ? SQLITE_OK : SQLITE_IOERR_CLOSE;
}

static int flash_read(sqlite3_file* file, void* buffer, int amount, sqlite3_int64 offset) {
    FlashFile* handle = (FlashFile*)file;
    if (amount < 0 || offset < 0) {
        return SQLITE_IOERR_READ;
    }

    // El VFS de FAT resuelve las lecturas posicionales con f_lseek, y en un
    // fichero abierto en modo escritura un salto mas alla del final lo
    // extiende (los bytes nuevos quedan sin inicializar). SQLite usa las
    // lecturas cortas para detectar el final del fichero, asi que antes de
    // leer se comprueba el tamano y, si el offset ya esta fuera, se devuelve
    // una lectura corta sin tocar el fichero.
    struct stat information;
    if (fstat(handle->fd, &information) != 0) {
        return SQLITE_IOERR_FSTAT;
    }
    if (offset >= (sqlite3_int64)information.st_size) {
        memset(buffer, 0, (size_t)amount);
        return SQLITE_IOERR_SHORT_READ;
    }

    const ssize_t received = pread(handle->fd, buffer, (size_t)amount, (off_t)offset);
    if (received < 0) {
        return SQLITE_IOERR_READ;
    }
    if (received != amount) {
        /* Lectura corta: SQLite la interpreta como fin de fichero y espera a
         * ceros la parte que no se ha leido. */
        memset((char*)buffer + received, 0, (size_t)amount - (size_t)received);
        return SQLITE_IOERR_SHORT_READ;
    }
    return SQLITE_OK;
}

static int flash_write(sqlite3_file* file, const void* buffer, int amount, sqlite3_int64 offset) {
    FlashFile* handle = (FlashFile*)file;
    if (amount < 0 || offset < 0) {
        return SQLITE_IOERR_WRITE;
    }

    /* El VFS de FAT puede escribir menos de lo pedido: se completa el resto
     * antes de dar la escritura por fallida. */
    size_t done = 0;
    while (done < (size_t)amount) {
        const ssize_t written = pwrite(handle->fd, (const char*)buffer + done,
                                      (size_t)amount - done, (off_t)offset + (off_t)done);
        if (written <= 0) {
            return SQLITE_IOERR_WRITE;
        }
        done += (size_t)written;
    }
    return SQLITE_OK;
}

static int flash_truncate(sqlite3_file* file, sqlite3_int64 size) {
    FlashFile* handle = (FlashFile*)file;
    if (size < 0) {
        return SQLITE_IOERR_TRUNCATE;
    }
    if (ftruncate(handle->fd, (off_t)size) != 0) {
        return SQLITE_IOERR_TRUNCATE;
    }
    return SQLITE_OK;
}

static int flash_sync(sqlite3_file* file, int flags) {
    FlashFile* handle = (FlashFile*)file;
    (void)flags;
    if (fsync(handle->fd) != 0) {
        return SQLITE_IOERR_FSYNC;
    }
    return SQLITE_OK;
}

static int flash_file_size(sqlite3_file* file, sqlite3_int64* size) {
    FlashFile* handle = (FlashFile*)file;
    struct stat information;
    if (fstat(handle->fd, &information) != 0) {
        return SQLITE_IOERR_FSTAT;
    }
    *size = (sqlite3_int64)information.st_size;
    return SQLITE_OK;
}

static int flash_lock(sqlite3_file* file, int level) {
    FlashFile* handle = (FlashFile*)file;
    handle->lock_level = level;
    return SQLITE_OK;
}

static int flash_unlock(sqlite3_file* file, int level) {
    FlashFile* handle = (FlashFile*)file;
    handle->lock_level = level;
    return SQLITE_OK;
}

static int flash_check_reserved_lock(sqlite3_file* file, int* result) {
    (void)file;
    /* Solo hay una conexion en el servicio, asi que nadie mas puede tener
     * un bloqueo reservado sobre este fichero. */
    *result = 0;
    return SQLITE_OK;
}

static int flash_file_control(sqlite3_file* file, int operation, void* argument) {
    (void)file;
    if (operation == SQLITE_FCNTL_VFSNAME) {
        char* buffer = (char*)argument;
        if (buffer == NULL) {
            return SQLITE_OK;
        }
        strncpy(buffer, SQLITE_FLASH_VFS_NAME, 31);
        buffer[31] = '\0';
        return SQLITE_OK;
    }
    return SQLITE_NOTFOUND;
}

static int flash_sector_size(sqlite3_file* file) {
    (void)file;
    return SQLITE_FLASH_SECTOR_SIZE;
}

static int flash_device_characteristics(sqlite3_file* file) {
    (void)file;
    /* Ni FAT ni LittleFS garantizan escrituras atomicas ni sobrescrituras
     * seguras ante un corte de alimentacion. */
    return 0;
}

static int flash_vfs_open(sqlite3_vfs* vfs, sqlite3_filename name, sqlite3_file* file, int flags,
                        int* out_flags) {
    (void)vfs;
    if (name == NULL || file == NULL) {
        return SQLITE_CANTOPEN;
    }

    int open_flags = 0;
    if (flags & SQLITE_OPEN_READWRITE) {
        open_flags |= O_RDWR;
    } else {
        open_flags |= O_RDONLY;
    }
    if (flags & SQLITE_OPEN_CREATE) {
        open_flags |= O_CREAT;
    }
    if (flags & SQLITE_OPEN_EXCLUSIVE) {
        open_flags |= O_EXCL;
    }

    FlashFile* handle = (FlashFile*)file;
    memset(handle, 0, sizeof(FlashFile));
    handle->fd = open(name, open_flags, 0644);
    if (handle->fd < 0) {
        return SQLITE_CANTOPEN;
    }
    handle->delete_on_close = (flags & SQLITE_OPEN_DELETEONCLOSE) ? 1 : 0;
    strncpy(handle->path, name, sizeof(handle->path) - 1);

    handle->base.pMethods = &flash_io_methods;
    handle->lock_level = SQLITE_LOCK_NONE;
    if (out_flags != NULL) {
        *out_flags = flags;
    }
    return SQLITE_OK;
}

static int flash_vfs_delete(sqlite3_vfs* vfs, const char* name, int sync_directory) {
    (void)vfs;
    (void)sync_directory;
    if (name == NULL) {
        return SQLITE_IOERR_DELETE;
    }
    /* Borrar un fichero que ya no existe no es un error: SQLite borra el
     * diario a ciegas y espera que la operacion sea idempotente. */
    if (unlink(name) != 0 && errno != ENOENT) {
        return SQLITE_IOERR_DELETE;
    }
    return SQLITE_OK;
}

static int flash_vfs_access(sqlite3_vfs* vfs, const char* name, int flags, int* result) {
    (void)vfs;
    (void)flags;
    if (name == NULL || result == NULL) {
        return SQLITE_IOERR_ACCESS;
    }

    // El VFS de FAT solo implementa la consulta de existencia (F_OK), asi que
    // se usa stat() en lugar de access().
    struct stat information;
    *result = stat(name, &information) == 0 ? 1 : 0;
    return SQLITE_OK;
}

static int flash_vfs_full_pathname(sqlite3_vfs* vfs, const char* name, int size, char* output) {
    (void)vfs;
    if (name == NULL || output == NULL || size < 2) {
        return SQLITE_CANTOPEN;
    }
    strncpy(output, name, size - 1);
    output[size - 1] = '\0';
    return SQLITE_OK;
}

static void* flash_vfs_dl_open(sqlite3_vfs* vfs, const char* path) {
    (void)vfs;
    (void)path;
    return NULL;
}

static void flash_vfs_dl_error(sqlite3_vfs* vfs, int size, char* message) {
    (void)vfs;
    if (message == NULL || size <= 0) {
        return;
    }
    message[0] = '\0';
}

static void (*flash_vfs_dl_sym(sqlite3_vfs* vfs, void* handle, const char* symbol))(void) {
    (void)vfs;
    (void)handle;
    (void)symbol;
    return NULL;
}

static void flash_vfs_dl_close(sqlite3_vfs* vfs, void* handle) {
    (void)vfs;
    (void)handle;
}

static int flash_vfs_randomness(sqlite3_vfs* vfs, int size, char* output) {
    (void)vfs;
    if (size <= 0 || output == NULL) {
        return SQLITE_OK;
    }
    esp_fill_random(output, (size_t)size);
    return SQLITE_OK;
}

static int flash_vfs_sleep(sqlite3_vfs* vfs, int microseconds) {
    (void)vfs;
    if (microseconds <= 0) {
        return 0;
    }
    const TickType_t ticks = pdMS_TO_TICKS((microseconds + 999) / 1000);
    vTaskDelay(ticks > 0 ? ticks : 1);
    return 0;
}

static int flash_vfs_current_time(sqlite3_vfs* vfs, double* time) {
    (void)vfs;
    if (time == NULL) {
        return SQLITE_ERROR;
    }
    /* Dia juliano: milisegundos a dias mas el dia juliano del epoch Unix. */
    *time = (double)unix_time_ms() / 86400000.0 +
            (double)SQLITE_JULIAN_UNIX_OFFSET_MS / 86400000.0;
    return SQLITE_OK;
}

static int flash_vfs_current_time_int64(sqlite3_vfs* vfs, sqlite3_int64* time) {
    (void)vfs;
    if (time == NULL) {
        return SQLITE_ERROR;
    }
    *time = unix_time_ms() + SQLITE_JULIAN_UNIX_OFFSET_MS;
    return SQLITE_OK;
}

/*
 * SQLite llama a estas dos funciones durante sqlite3_initialize() y
 * sqlite3_shutdown(). El VFS se registra como predeterminado para que
 * sqlite3_open() lo use sin indicar el nombre.
 */
int sqlite3_os_init(void) {
    return sqlite3_vfs_register(&flash_vfs, 1);
}

int sqlite3_os_end(void) {
    return sqlite3_vfs_unregister(&flash_vfs);
}
