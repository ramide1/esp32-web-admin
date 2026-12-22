#include "database/database_service.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <utility>

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sqlite3.h"
#include "sys/stat.h"
#include "wear_levelling.h"

namespace esp_admin::database {
namespace {

constexpr char tag[] = "database";

// La base de datos vive en su propia particion FAT (con wear levelling) y no
// en LittleFS: LittleFS es copy-on-write, asi que cada escritura aleatoria de
// SQLite (una pagina) obliga a copiar el resto del fichero y las transacciones
// tardaban entre 5 y 12 segundos. En FAT la escritura es aleatoria de verdad.
constexpr const char* storage_partition_label = "db";
constexpr const char* storage_mount_path = "/db";
constexpr const char* database_path = "/db/records.db";
constexpr const char* vfs_name = "flash";

// Ficheros auxiliares de la particion de la base de datos:
//  - "records.previous" guarda la base actual mientras se prueba la nueva.
//    Se genera con un renombrado, asi que no ocupa espacio extra.
//  - "restore-upload.db" recibe la copia que se quiere restaurar.
//  - "records.db-journal" es el diario de rollback que SQLite reutiliza en
//    modo PERSIST.
constexpr const char* previous_database_path = "/db/records.previous";
constexpr const char* restore_temporary_file = "/db/restore-upload.db";
constexpr const char* journal_path = "/db/records.db-journal";

// Tamano de los fragmentos en los que se copia la base de datos.
constexpr std::size_t snapshot_chunk_size = 2048;

// Tope del tamano del fichero de la base de datos. La particion son 512 KiB y
// en ella conviven la base, su diario de rollback y la copia que se recibe al
// restaurar: si la base crece hasta llenar el volumen, SQLite deja de poder
// escribir y el sistema de ficheros FAT se queda incoherente. Con este tope
// la base no pasa de 320 KiB y siempre queda sitio para el diario y las
// copias.
constexpr std::size_t maximum_database_bytes = 320 * 1024;

// Cabecera de un fichero de SQLite 3 (16 bytes, el ultimo es un cero).
constexpr char sqlite_header[] = "SQLite format 3";

// Version del esquema. Si cambia, las tablas nuevas se crean con
// "IF NOT EXISTS"; las existentes se conservan porque el esquema es
// compatible.
constexpr int schema_version = 2;

constexpr const char* create_table_sql =
    "CREATE TABLE IF NOT EXISTS records ("
    " id INTEGER PRIMARY KEY,"
    " name TEXT NOT NULL,"
    " category TEXT NOT NULL DEFAULT '',"
    " quantity INTEGER NOT NULL DEFAULT 0,"
    " notes TEXT NOT NULL DEFAULT '',"
    " created_at INTEGER NOT NULL DEFAULT 0,"
    " updated_at INTEGER NOT NULL DEFAULT 0"
    ")";

constexpr const char* create_tables_metadata_sql =
    "CREATE TABLE IF NOT EXISTS record_tables ("
    " id INTEGER PRIMARY KEY,"
    " name TEXT NOT NULL UNIQUE,"
    " description TEXT NOT NULL DEFAULT '',"
    " data_table TEXT NOT NULL DEFAULT '',"
    " version INTEGER NOT NULL DEFAULT 1,"
    " created_at INTEGER NOT NULL DEFAULT 0,"
    " updated_at INTEGER NOT NULL DEFAULT 0"
    ")";

constexpr const char* create_table_fields_sql =
    "CREATE TABLE IF NOT EXISTS record_table_fields ("
    " id INTEGER PRIMARY KEY,"
    " table_id INTEGER NOT NULL,"
    " position INTEGER NOT NULL,"
    " key TEXT NOT NULL,"
    " name TEXT NOT NULL,"
    " type TEXT NOT NULL,"
    " required INTEGER NOT NULL DEFAULT 0"
    ")";

constexpr const char* select_columns =
    "SELECT id, name, category, quantity, notes, created_at, updated_at FROM records";

// Prefijo de las tablas fisicas donde se guardan las filas de cada tabla
// creada por el usuario. El identificador y la version los genera el
// servicio, nunca el usuario.
constexpr const char* data_table_prefix = "rt_";

// Envoltorio de sentencia que finalize siempre la preparacion.
class Statement {
public:
    Statement() = default;
    ~Statement() {
        if (statement_ != nullptr) {
            sqlite3_finalize(statement_);
        }
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    Statement(Statement&& other) noexcept : statement_(other.statement_) {
        other.statement_ = nullptr;
    }

    Statement& operator=(Statement&& other) noexcept {
        if (this != &other) {
            if (statement_ != nullptr) {
                sqlite3_finalize(statement_);
            }
            statement_ = other.statement_;
            other.statement_ = nullptr;
        }
        return *this;
    }

    sqlite3_stmt* get() const noexcept {
        return statement_;
    }

    esp_err_t prepare(sqlite3* database, const char* sql) {
        if (database == nullptr || sql == nullptr) {
            return ESP_ERR_INVALID_ARG;
        }
        if (statement_ != nullptr) {
            sqlite3_finalize(statement_);
            statement_ = nullptr;
        }
        const int result =
            sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr);
        if (result != SQLITE_OK) {
            statement_ = nullptr;
            return ESP_FAIL;
        }
        return ESP_OK;
    }

private:
    sqlite3_stmt* statement_{nullptr};
};

void bind_text(sqlite3_stmt* statement, int index, const std::string& value) {
    sqlite3_bind_text(statement, index, value.c_str(), static_cast<int>(value.size()),
                      SQLITE_TRANSIENT);
}

std::string column_text(sqlite3_stmt* statement, int index) {
    const unsigned char* value = sqlite3_column_text(statement, index);
    if (value == nullptr) {
        return std::string{};
    }
    return std::string(reinterpret_cast<const char*>(value));
}

Record read_record(sqlite3_stmt* statement) {
    Record record;
    record.id = sqlite3_column_int64(statement, 0);
    record.name = column_text(statement, 1);
    record.category = column_text(statement, 2);
    record.quantity = sqlite3_column_int64(statement, 3);
    record.notes = column_text(statement, 4);
    record.created_at = sqlite3_column_int64(statement, 5);
    record.updated_at = sqlite3_column_int64(statement, 6);
    return record;
}

std::int64_t current_timestamp() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

const char* type_name_for(FieldType type) {
    switch (type) {
        case FieldType::Number:
            return "number";
        case FieldType::Boolean:
            return "boolean";
        case FieldType::Date:
            return "date";
        case FieldType::Text:
        default:
            return "text";
    }
}

bool parse_field_type(const std::string& name, FieldType& type) {
    if (name == "text") {
        type = FieldType::Text;
    } else if (name == "number") {
        type = FieldType::Number;
    } else if (name == "boolean") {
        type = FieldType::Boolean;
    } else if (name == "date") {
        type = FieldType::Date;
    } else {
        return false;
    }
    return true;
}

// Tipo de columna SQLite de cada tipo de campo.
const char* column_type_for(FieldType type) {
    switch (type) {
        case FieldType::Number:
            return "REAL";
        case FieldType::Boolean:
            return "INTEGER";
        case FieldType::Text:
        case FieldType::Date:
        default:
            return "TEXT";
    }
}

// Los nombres de tabla y de columna se interpolan en el SQL, asi que solo se
// admiten identificadores generados por el servicio.
bool is_safe_identifier(const std::string& value) {
    if (value.empty() || value.size() > 48) {
        return false;
    }
    for (const char character : value) {
        const bool allowed = (character >= 'a' && character <= 'z') ||
                             (character >= 'A' && character <= 'Z') ||
                             (character >= '0' && character <= '9') || character == '_';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

// Convierte el texto de un campo booleano a 0 o 1.
bool parse_boolean(const std::string& value, int& result) {
    std::string lowered;
    lowered.reserve(value.size());
    for (const char character : value) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    if (lowered == "1" || lowered == "true" || lowered == "yes" || lowered == "si") {
        result = 1;
        return true;
    }
    if (lowered == "0" || lowered == "false" || lowered == "no") {
        result = 0;
        return true;
    }
    return false;
}

bool parse_number(const std::string& value, double& result) {
    if (value.empty()) {
        return false;
    }
    char* end = nullptr;
    const double parsed = std::strtod(value.c_str(), &end);
    if (end == value.c_str() || end == nullptr || *end != '\0') {
        return false;
    }
    result = parsed;
    return true;
}

// Enlaza un valor al parametro de una sentencia segun el tipo del campo.
bool bind_field_value(sqlite3_stmt* statement, int index, FieldType type,
                      const std::string& value) {
    switch (type) {
        case FieldType::Number: {
            double parsed = 0.0;
            if (!parse_number(value, parsed)) {
                return false;
            }
            sqlite3_bind_double(statement, index, parsed);
            return true;
        }
        case FieldType::Boolean: {
            int parsed = 0;
            if (!parse_boolean(value, parsed)) {
                return false;
            }
            sqlite3_bind_int(statement, index, parsed);
            return true;
        }
        case FieldType::Text:
        case FieldType::Date:
        default:
            bind_text(statement, index, value);
            return true;
    }
}

// Devuelve el valor de una celda como texto, listo para la interfaz.
std::string read_field_value(sqlite3_stmt* statement, int index, FieldType type) {
    switch (type) {
        case FieldType::Number: {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%g", sqlite3_column_double(statement, index));
            return std::string(buffer);
        }
        case FieldType::Boolean:
            return sqlite3_column_int(statement, index) != 0 ? "true" : "false";
        case FieldType::Text:
        case FieldType::Date:
        default:
            return column_text(statement, index);
    }
}

// Nombre de la columna fisica de un campo (c1, c2...).
std::string column_key(std::size_t position) {
    return "c" + std::to_string(position + 1);
}

// Lee una fila de una tabla propia a partir de la sentencia ya preparada
// (columnas: id, campos..., created_at, updated_at).
TableRow read_table_row(sqlite3_stmt* statement, const TableDefinition& definition) {
    TableRow row;
    row.id = sqlite3_column_int64(statement, 0);
    row.values.reserve(definition.fields.size());
    for (std::size_t index = 0; index < definition.fields.size(); ++index) {
        row.values.push_back(
            read_field_value(statement, static_cast<int>(index) + 1, definition.fields[index].type));
    }
    row.created_at =
        sqlite3_column_int64(statement, static_cast<int>(definition.fields.size()) + 1);
    row.updated_at =
        sqlite3_column_int64(statement, static_cast<int>(definition.fields.size()) + 2);
    return row;
}

// Nombre fisico de la tabla donde se guardan las filas de una tabla creada
// por el usuario. Solo se admiten identificadores generados aqui.
std::string data_table_name(std::int64_t table_id, std::int64_t version) {
    return std::string(data_table_prefix) + std::to_string(table_id) + "_" +
           std::to_string(version);
}

// Dos listas de campos son equivalentes en cuanto al almacenamiento si
// tienen el mismo numero de campos y los mismos tipos en el mismo orden.
bool fields_layout_equal(const std::vector<TableField>& left,
                         const std::vector<TableField>& right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].type != right[index].type) {
            return false;
        }
    }
    return true;
}

// Comprueba una fecha con formato AAAA-MM-DD.
bool is_valid_date(const std::string& value) {
    if (value.size() != 10 || value[4] != '-' || value[7] != '-') {
        return false;
    }
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (index == 4 || index == 7) {
            continue;
        }
        if (value[index] < '0' || value[index] > '9') {
            return false;
        }
    }
    const int month = (value[5] - '0') * 10 + (value[6] - '0');
    const int day = (value[8] - '0') * 10 + (value[9] - '0');
    return month >= 1 && month <= 12 && day >= 1 && day <= 31;
}

// Normaliza un texto para comparar nombres de tabla sin distinguir mayusculas
// ni acentos: se conservan las letras ASCII y se descartan el resto.
std::string normalized_name(const std::string& value) {
    std::string result;
    result.reserve(value.size());
    for (const char character : value) {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte >= 0x80) {
            continue;
        }
        result.push_back(static_cast<char>(std::tolower(byte)));
    }
    return result;
}

// Traduce el ultimo error de SQLite al codigo que usa el panel. SQLITE_FULL
// significa que la particion de la base de datos se ha llenado, que es un
// caso que el usuario puede resolver borrando filas o tablas.
esp_err_t sqlite_failure(sqlite3* database, const char* action) {
    const int code = sqlite3_errcode(database);
    if (code == SQLITE_FULL) {
        ESP_LOGE(tag, "The database is full while trying to %s: %s", action,
                 sqlite3_errmsg(database));
        return ESP_ERR_INVALID_SIZE;
    }
    ESP_LOGE(tag, "Unable to %s: %s", action, sqlite3_errmsg(database));
    return ESP_FAIL;
}

// Agrupa varias sentencias en una sola transaccion. Sin esto SQLite abre y
// cierra una transaccion por sentencia, y cada una paga su diario y su
// sincronizacion: en la particion FAT eso multiplica el coste de crear o
// editar una tabla. Si el bloque falla, todo se deshace y la base de datos
// nunca queda a medias.
class Transaction {
public:
    explicit Transaction(sqlite3* database) noexcept : database_(database) {}

    ~Transaction() {
        if (active_) {
            sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    bool begin() {
        if (database_ == nullptr || active_) {
            return false;
        }
        if (sqlite3_exec(database_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
            return false;
        }
        active_ = true;
        return true;
    }

    bool commit() {
        if (!active_) {
            return false;
        }
        const bool committed =
            sqlite3_exec(database_, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK;
        active_ = false;
        return committed;
    }

private:
    sqlite3* database_;
    bool active_ = false;
};

// Borra un fichero de la particion de la base de datos. Si el fichero no
// existe no se considera un error.
void remove_file(const char* path) {
    if (path == nullptr) {
        return;
    }
    if (std::remove(path) != 0 && errno != ENOENT) {
        ESP_LOGW(tag, "Unable to remove %s: errno=%d", path, errno);
    }
}

// Indica si el fichero existe y es un fichero regular.
bool file_exists_at(const char* path) {
    struct stat information{};
    return stat(path, &information) == 0 && S_ISREG(information.st_mode);
}

// Comprueba que el fichero tiene la estructura de una base de datos SQLite:
// cabecera correcta, tamaño de pagina valido y numero de paginas coherente
// con el tamaño del fichero. Es una comprobacion barata que descarta los
// archivos que no son una base de datos sin necesidad de abrirlos.
bool has_valid_sqlite_layout(const char* path) {
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) {
        return false;
    }

    char header[100] = {0};
    const std::size_t read = std::fread(header, 1, sizeof(header), file);
    if (read < 32 || std::memcmp(header, sqlite_header, sizeof(sqlite_header)) != 0) {
        std::fclose(file);
        return false;
    }

    // El tamaño de pagina esta en los bytes 16 y 17 (big endian). El valor 1
    // significa 65536 bytes.
    const unsigned page_size =
        (static_cast<unsigned>(static_cast<unsigned char>(header[16])) << 8) |
        static_cast<unsigned>(static_cast<unsigned char>(header[17]));
    const unsigned effective_page_size = page_size == 1 ? 65536U : page_size;
    if (effective_page_size < 512U || effective_page_size > 65536U ||
        (effective_page_size & (effective_page_size - 1U)) != 0U) {
        std::fclose(file);
        return false;
    }

    // El numero de paginas esta en los bytes 28 a 31.
    std::uint64_t pages = 0;
    for (int index = 28; index < 32; ++index) {
        pages = (pages << 8) | static_cast<unsigned char>(header[index]);
    }

    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return false;
    }
    const long file_size = std::ftell(file);
    std::fclose(file);

    if (file_size <= 0 || static_cast<std::uint64_t>(file_size) % effective_page_size != 0) {
        return false;
    }

    // El numero de paginas de la cabecera tiene que coincidir con el
    // fichero. El valor 0 significa que no se sabe.
    const std::uint64_t actual_pages =
        static_cast<std::uint64_t>(file_size) / effective_page_size;
    return pages == 0 || pages == actual_pages;
}

}  // namespace

DatabaseService::~DatabaseService() {
    close();
}

esp_err_t DatabaseService::mount_storage() {
    esp_vfs_fat_mount_config_t mount_config{};
    mount_config.format_if_mount_failed = true;
    // La base de datos, su diario, el fichero que se recibe al restaurar y el
    // fichero que se copia al descargar pueden estar abiertos a la vez.
    mount_config.max_files = 5;
    mount_config.allocation_unit_size = 0;
    mount_config.disk_status_check_enable = false;
    mount_config.use_one_fat = false;

    wl_handle_t wear_levelling = WL_INVALID_HANDLE;
    const esp_err_t result = esp_vfs_fat_spiflash_mount_rw_wl(
        storage_mount_path, storage_partition_label, &mount_config, &wear_levelling);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to mount the database partition '%s': %s",
                 storage_partition_label, esp_err_to_name(result));
        return result;
    }

    ESP_LOGI(tag, "Database partition mounted at %s", storage_mount_path);
    return ESP_OK;
}

esp_err_t DatabaseService::reformat_storage() {
    // Formatea la particion de la base de datos. Se usa cuando el volumen se
    // queda incoherente (por ejemplo, si el panel se apago mientras SQLite
    // escribia el diario): se pierde el contenido de la base, pero el panel
    // sigue funcionando en lugar de quedarse sin base de datos.
    esp_vfs_fat_mount_config_t mount_config{};
    mount_config.format_if_mount_failed = true;
    mount_config.max_files = 5;
    mount_config.allocation_unit_size = 0;
    mount_config.disk_status_check_enable = false;
    mount_config.use_one_fat = false;

    const esp_err_t result = esp_vfs_fat_spiflash_format_cfg_rw_wl(
        storage_mount_path, storage_partition_label, &mount_config);
    if (result != ESP_OK) {
        ESP_LOGE(tag, "Unable to format the database partition: %s",
                 esp_err_to_name(result));
        return result;
    }

    ESP_LOGW(tag, "The database partition was formatted again");
    return ESP_OK;
}

esp_err_t DatabaseService::open() {
    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ != nullptr) {
        return ESP_OK;
    }

    const esp_err_t mount_result = mount_storage();
    if (mount_result != ESP_OK) {
        return mount_result;
    }

    esp_err_t result = open_unlocked();
    if (result == ESP_OK) {
        return ESP_OK;
    }

    // El volumen se monto pero la base de datos no se puede abrir: el sistema
    // de ficheros esta roto. Se formatea la particion y se vuelve a intentar.
    ESP_LOGE(tag, "The database could not be opened; the partition is formatted again");
    const esp_err_t format_result = reformat_storage();
    if (format_result != ESP_OK) {
        return format_result;
    }

    result = open_unlocked();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "The database is still not available after formatting the partition");
    }
    return result;
}

esp_err_t DatabaseService::open_unlocked() {
    if (database_ != nullptr) {
        return ESP_OK;
    }

    // Si una restauracion se quedo a medias (por ejemplo, un corte de
    // alimentacion entre los dos renombrados), la base de datos anterior sigue
    // en "records.previous": se recupera en lugar de empezar de cero.
    if (!file_exists_at(database_path) && file_exists_at(previous_database_path)) {
        if (std::rename(previous_database_path, database_path) == 0) {
            ESP_LOGW(tag, "Recovered the database from an interrupted restore");
        }
    }

    // Una copia que se estaba subiendo y no llego a terminarse no se
    // conserva: ocupa espacio en la particion y no sirve para nada.
    remove_file(restore_temporary_file);

    const int result = sqlite3_open_v2(
        database_path, &database_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, vfs_name);
    if (result != SQLITE_OK) {
        ESP_LOGE(tag, "Unable to open the database: %s",
                 database_ != nullptr ? sqlite3_errmsg(database_) : "unknown error");
        if (database_ != nullptr) {
            sqlite3_close(database_);
            database_ = nullptr;
        }
        return ESP_FAIL;
    }

    // El diario de rollback se guarda en disco (journal_mode=PERSIST): en FAT
    // el modo MEMORY seria mas rapido, pero sin diario en disco un corte de
    // alimentacion en mitad de una transaccion deja la base incoherente. En
    // modo PERSIST el fichero del diario se crea una vez y se reutiliza, asi
    // que no hace falta borrarlo al terminar cada transaccion (borrar ficheros
    // con nombre largo en esta particion FAT es fragile).
    // "synchronous=NORMAL" deja la escritura de la pagina sincronizada al
    // final de la transaccion.
    const char* pragmas[] = {
        "PRAGMA journal_mode=PERSIST",
        "PRAGMA synchronous=NORMAL",
        "PRAGMA temp_store=MEMORY",
    };
    for (const char* pragma : pragmas) {
        char* error_message = nullptr;
        if (sqlite3_exec(database_, pragma, nullptr, nullptr, &error_message) != SQLITE_OK) {
            ESP_LOGE(tag, "Unable to apply %s: %s", pragma,
                     error_message != nullptr ? error_message : "unknown error");
            sqlite3_free(error_message);
            sqlite3_close(database_);
            database_ = nullptr;
            return ESP_FAIL;
        }
        sqlite3_free(error_message);
    }

    // Tope del tamano de la base de datos: si la base creciese hasta llenar la
    // particion, SQLite no podria escribir ni su diario y el volumen FAT se
    // quedaria incoherente. Con el tope, el error es un claro SQLITE_FULL
    // (que el panel traduce a "la base de datos esta llena").
    const int page_size = database_page_size();
    if (page_size > 0) {
        const int maximum_pages =
            static_cast<int>(maximum_database_bytes / static_cast<std::size_t>(page_size));
        const std::string limit = "PRAGMA max_page_count=" + std::to_string(maximum_pages);
        char* error_message = nullptr;
        if (sqlite3_exec(database_, limit.c_str(), nullptr, nullptr, &error_message) != SQLITE_OK) {
            ESP_LOGE(tag, "Unable to apply %s: %s", limit.c_str(),
                     error_message != nullptr ? error_message : "unknown error");
            sqlite3_free(error_message);
        } else {
            sqlite3_free(error_message);
            ESP_LOGI(tag, "The database is limited to %d pages of %d bytes",
                     maximum_pages, page_size);
        }
    }

    // La cache de paginas se limita por compilacion, pero el limite de
    // conexiones y el modo de diario se dejan explicitos.
    const esp_err_t schema_result = prepare_schema();
    if (schema_result != ESP_OK) {
        sqlite3_close(database_);
        database_ = nullptr;
        return schema_result;
    }

    ESP_LOGI(tag, "Database ready: %s", database_path);
    return ESP_OK;
}

void DatabaseService::close() {
    std::lock_guard<std::mutex> guard(mutex_);
    close_unlocked();
}

int DatabaseService::database_page_size() const {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database_, "PRAGMA page_size", -1, &statement, nullptr) != SQLITE_OK) {
        return 0;
    }
    int page_size = 0;
    if (sqlite3_step(statement) == SQLITE_ROW) {
        page_size = sqlite3_column_int(statement, 0);
    }
    sqlite3_finalize(statement);
    return page_size;
}

void DatabaseService::close_unlocked() {
    if (database_ == nullptr) {
        return;
    }
    sqlite3_close(database_);
    database_ = nullptr;
}

bool DatabaseService::ready() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return database_ != nullptr;
}

esp_err_t DatabaseService::prepare_schema() {
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    // El esquema solo anade tablas: los datos existentes se conservan. La
    // tabla "records" mantiene su estructura desde la version 1, asi que no
    // hace falta recrearla (y no se puede: SQLite esta compilado sin ALTER
    // TABLE).
    constexpr const char* statements[] = {
        create_table_sql,
        create_tables_metadata_sql,
        create_table_fields_sql,
    };

    // Todo el esquema se crea en una sola transaccion: si se crease sentencia
    // a sentencia, el arranque pagaria un diario y una sincronizacion por
    // tabla.
    Transaction transaction(database_);
    if (!transaction.begin()) {
        return ESP_FAIL;
    }

    for (const char* statement : statements) {
        char* error_message = nullptr;
        if (sqlite3_exec(database_, statement, nullptr, nullptr, &error_message) != SQLITE_OK) {
            ESP_LOGE(tag, "Unable to prepare the schema: %s",
                     error_message != nullptr ? error_message : "unknown error");
            sqlite3_free(error_message);
            return ESP_FAIL;
        }
        sqlite3_free(error_message);
    }

    char version_sql[48];
    std::snprintf(version_sql, sizeof(version_sql), "PRAGMA user_version = %d", schema_version);
    Statement version_update;
    if (version_update.prepare(database_, version_sql) != ESP_OK) {
        return ESP_FAIL;
    }
    if (sqlite3_step(version_update.get()) != SQLITE_DONE) {
        return ESP_FAIL;
    }

    if (!transaction.commit()) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

std::vector<Record> DatabaseService::list(std::size_t limit) const {
    std::vector<Record> records;
    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return records;
    }

    const std::size_t effective_limit =
        limit == 0 ? default_list_limit : std::min(limit, maximum_list_limit);

    Statement statement;
    if (statement.prepare(database_,
                          "SELECT id, name, category, quantity, notes, created_at, updated_at "
                          "FROM records ORDER BY id DESC LIMIT ?") != ESP_OK) {
        return records;
    }
    sqlite3_bind_int64(statement.get(), 1, static_cast<sqlite3_int64>(effective_limit));

    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        records.push_back(read_record(statement.get()));
    }
    return records;
}

std::optional<Record> DatabaseService::find(std::int64_t id) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return query_one_unlocked(
        "SELECT id, name, category, quantity, notes, created_at, updated_at FROM records "
        "WHERE id = ?",
        id);
}

std::optional<Record> DatabaseService::query_one_unlocked(const char* sql,
                                                          std::int64_t id) const {
    if (database_ == nullptr) {
        return std::nullopt;
    }

    Statement statement;
    if (statement.prepare(database_, sql) != ESP_OK) {
        return std::nullopt;
    }
    sqlite3_bind_int64(statement.get(), 1, id);

    if (sqlite3_step(statement.get()) != SQLITE_ROW) {
        return std::nullopt;
    }
    return read_record(statement.get());
}

std::size_t DatabaseService::count() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return count_unlocked();
}

std::size_t DatabaseService::count_unlocked() const {
    if (database_ == nullptr) {
        return 0;
    }

    Statement statement;
    if (statement.prepare(database_, "SELECT COUNT(*) FROM records") != ESP_OK) {
        return 0;
    }
    if (sqlite3_step(statement.get()) != SQLITE_ROW) {
        return 0;
    }
    return static_cast<std::size_t>(sqlite3_column_int64(statement.get(), 0));
}

esp_err_t DatabaseService::validate(const RecordInput& input, std::string& error_message) {
    if (input.name.empty()) {
        error_message = "El nombre es obligatorio";
        return ESP_ERR_INVALID_ARG;
    }
    if (input.name.size() > maximum_name_length) {
        error_message = "El nombre no puede superar 64 caracteres";
        return ESP_ERR_INVALID_ARG;
    }
    if (input.category.size() > maximum_category_length) {
        error_message = "La categoria no puede superar 32 caracteres";
        return ESP_ERR_INVALID_ARG;
    }
    if (input.notes.size() > maximum_notes_length) {
        error_message = "Las notas no pueden superar 256 caracteres";
        return ESP_ERR_INVALID_ARG;
    }
    if (input.quantity < 0 || input.quantity > maximum_quantity) {
        error_message = "La cantidad debe estar entre 0 y 1000000";
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t DatabaseService::create(const RecordInput& input, Record& created) {
    std::string error_message;
    const esp_err_t validation = validate(input, error_message);
    if (validation != ESP_OK) {
        return validation;
    }

    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    if (count_unlocked() >= maximum_record_count) {
        return ESP_ERR_NO_MEM;
    }

    const std::int64_t now = current_timestamp();
    Statement statement;
    if (statement.prepare(
            database_,
            "INSERT INTO records (name, category, quantity, notes, created_at, updated_at) "
            "VALUES (?, ?, ?, ?, ?, ?)") != ESP_OK) {
        return ESP_FAIL;
    }
    bind_text(statement.get(), 1, input.name);
    bind_text(statement.get(), 2, input.category);
    sqlite3_bind_int64(statement.get(), 3, input.quantity);
    bind_text(statement.get(), 4, input.notes);
    sqlite3_bind_int64(statement.get(), 5, now);
    sqlite3_bind_int64(statement.get(), 6, now);

    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
        return sqlite_failure(database_, "insert the record");
    }

    const std::int64_t id = sqlite3_last_insert_rowid(database_);
    const std::optional<Record> stored = query_one_unlocked(
        "SELECT id, name, category, quantity, notes, created_at, updated_at FROM records "
        "WHERE id = ?",
        id);
    if (!stored.has_value()) {
        return ESP_FAIL;
    }
    created = *stored;
    return ESP_OK;
}

esp_err_t DatabaseService::update(std::int64_t id, const RecordInput& input, Record& updated) {
    std::string error_message;
    const esp_err_t validation = validate(input, error_message);
    if (validation != ESP_OK) {
        return validation;
    }

    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    const std::optional<Record> existing = query_one_unlocked(
        "SELECT id, name, category, quantity, notes, created_at, updated_at FROM records "
        "WHERE id = ?",
        id);
    if (!existing.has_value()) {
        return ESP_ERR_NOT_FOUND;
    }

    Statement statement;
    if (statement.prepare(
            database_,
            "UPDATE records SET name = ?, category = ?, quantity = ?, notes = ?, "
            "updated_at = ? WHERE id = ?") != ESP_OK) {
        return ESP_FAIL;
    }
    bind_text(statement.get(), 1, input.name);
    bind_text(statement.get(), 2, input.category);
    sqlite3_bind_int64(statement.get(), 3, input.quantity);
    bind_text(statement.get(), 4, input.notes);
    sqlite3_bind_int64(statement.get(), 5, current_timestamp());
    sqlite3_bind_int64(statement.get(), 6, id);

    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
        return sqlite_failure(database_, "update the record");
    }

    const std::optional<Record> stored = query_one_unlocked(
        "SELECT id, name, category, quantity, notes, created_at, updated_at FROM records "
        "WHERE id = ?",
        id);
    if (!stored.has_value()) {
        return ESP_FAIL;
    }
    updated = *stored;
    return ESP_OK;
}

esp_err_t DatabaseService::remove(std::int64_t id) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    Statement statement;
    if (statement.prepare(database_, "DELETE FROM records WHERE id = ?") != ESP_OK) {
        return ESP_FAIL;
    }
    sqlite3_bind_int64(statement.get(), 1, id);

    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
        ESP_LOGE(tag, "Unable to delete the record: %s", sqlite3_errmsg(database_));
        return ESP_FAIL;
    }
    if (sqlite3_changes(database_) == 0) {
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

/*
 * Tablas creadas por el usuario.
 *
 * Los metadatos (nombre, descripcion y campos) viven en dos tablas del
 * esquema: "record_tables" y "record_table_fields". Las filas se guardan en
 * una tabla fisica por tabla ("rt_<id>_<version>") con una columna por campo
 * ("c1", "c2"...). Los nombres de campo que ve el usuario nunca se
 * interpolan en el SQL, solo las claves generadas por el servicio.
 */

std::vector<TableDefinition> DatabaseService::list_tables() const {
    std::vector<TableDefinition> tables;
    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return tables;
    }

    Statement statement;
    if (statement.prepare(database_,
                          "SELECT id, name, description, data_table, version, created_at, "
                          "updated_at FROM record_tables ORDER BY id") != ESP_OK) {
        return tables;
    }

    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        TableDefinition definition;
        definition.id = sqlite3_column_int64(statement.get(), 0);
        definition.name = column_text(statement.get(), 1);
        definition.description = column_text(statement.get(), 2);
        definition.data_table = column_text(statement.get(), 3);
        definition.version = sqlite3_column_int64(statement.get(), 4);
        definition.created_at = sqlite3_column_int64(statement.get(), 5);
        definition.updated_at = sqlite3_column_int64(statement.get(), 6);
        definition.fields = load_fields_unlocked(definition.id);
        definition.row_count = count_rows_unlocked(definition.data_table);
        tables.push_back(std::move(definition));
    }
    return tables;
}

std::optional<TableDefinition> DatabaseService::find_table(std::int64_t id) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return find_table_unlocked(id);
}

std::optional<TableDefinition> DatabaseService::find_table_unlocked(std::int64_t id) const {
    if (database_ == nullptr) {
        return std::nullopt;
    }

    Statement statement;
    if (statement.prepare(database_,
                          "SELECT id, name, description, data_table, version, created_at, "
                          "updated_at FROM record_tables WHERE id = ?") != ESP_OK) {
        return std::nullopt;
    }
    sqlite3_bind_int64(statement.get(), 1, id);
    if (sqlite3_step(statement.get()) != SQLITE_ROW) {
        return std::nullopt;
    }

    TableDefinition definition;
    definition.id = sqlite3_column_int64(statement.get(), 0);
    definition.name = column_text(statement.get(), 1);
    definition.description = column_text(statement.get(), 2);
    definition.data_table = column_text(statement.get(), 3);
    definition.version = sqlite3_column_int64(statement.get(), 4);
    definition.created_at = sqlite3_column_int64(statement.get(), 5);
    definition.updated_at = sqlite3_column_int64(statement.get(), 6);
    definition.fields = load_fields_unlocked(definition.id);
    definition.row_count = count_rows_unlocked(definition.data_table);
    return definition;
}

std::vector<TableField> DatabaseService::load_fields_unlocked(std::int64_t table_id) const {
    std::vector<TableField> fields;
    if (database_ == nullptr) {
        return fields;
    }

    Statement statement;
    if (statement.prepare(database_,
                          "SELECT key, name, type, required FROM record_table_fields "
                          "WHERE table_id = ? ORDER BY position") != ESP_OK) {
        return fields;
    }
    sqlite3_bind_int64(statement.get(), 1, table_id);

    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        TableField field;
        field.key = column_text(statement.get(), 0);
        field.name = column_text(statement.get(), 1);
        if (!parse_field_type(column_text(statement.get(), 2), field.type)) {
            continue;
        }
        field.required = sqlite3_column_int(statement.get(), 3) != 0;
        fields.push_back(std::move(field));
    }
    return fields;
}

std::int64_t DatabaseService::count_rows_unlocked(const std::string& data_table) const {
    if (database_ == nullptr || !is_safe_identifier(data_table)) {
        return 0;
    }

    const std::string sql = "SELECT COUNT(*) FROM " + data_table;
    Statement statement;
    if (statement.prepare(database_, sql.c_str()) != ESP_OK) {
        return 0;
    }
    if (sqlite3_step(statement.get()) != SQLITE_ROW) {
        return 0;
    }
    return sqlite3_column_int64(statement.get(), 0);
}

esp_err_t DatabaseService::create_data_table_unlocked(const std::string& data_table,
                                                      const std::vector<TableField>& fields) const {
    if (database_ == nullptr || !is_safe_identifier(data_table)) {
        return ESP_ERR_INVALID_ARG;
    }

    std::string sql = "CREATE TABLE " + data_table + " ( id INTEGER PRIMARY KEY";
    for (const TableField& field : fields) {
        if (!is_safe_identifier(field.key)) {
            return ESP_ERR_INVALID_ARG;
        }
        sql += ", " + field.key + " " + column_type_for(field.type);
    }
    sql += ", created_at INTEGER NOT NULL DEFAULT 0, updated_at INTEGER NOT NULL DEFAULT 0)";

    char* error_message = nullptr;
    if (sqlite3_exec(database_, sql.c_str(), nullptr, nullptr, &error_message) != SQLITE_OK) {
        const esp_err_t failure = sqlite_failure(database_, "create the data table");
        sqlite3_free(error_message);
        return failure;
    }
    sqlite3_free(error_message);
    return ESP_OK;
}

esp_err_t DatabaseService::drop_data_table_unlocked(const std::string& data_table) const {
    if (database_ == nullptr || !is_safe_identifier(data_table)) {
        return ESP_ERR_INVALID_ARG;
    }

    const std::string sql = "DROP TABLE IF EXISTS " + data_table;
    char* error_message = nullptr;
    if (sqlite3_exec(database_, sql.c_str(), nullptr, nullptr, &error_message) != SQLITE_OK) {
        ESP_LOGE(tag, "Unable to drop the data table: %s",
                 error_message != nullptr ? error_message : "unknown error");
        sqlite3_free(error_message);
        return ESP_FAIL;
    }
    sqlite3_free(error_message);
    return ESP_OK;
}

esp_err_t DatabaseService::store_fields_unlocked(std::int64_t table_id,
                                                  const std::vector<TableField>& fields) const {
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    Statement remove;
    if (remove.prepare(database_, "DELETE FROM record_table_fields WHERE table_id = ?") !=
        ESP_OK) {
        return ESP_FAIL;
    }
    sqlite3_bind_int64(remove.get(), 1, table_id);
    if (sqlite3_step(remove.get()) != SQLITE_DONE) {
        return ESP_FAIL;
    }

    Statement insert;
    if (insert.prepare(database_,
                       "INSERT INTO record_table_fields (table_id, position, key, name, type, "
                       "required) VALUES (?, ?, ?, ?, ?, ?)") != ESP_OK) {
        return ESP_FAIL;
    }
    for (std::size_t index = 0; index < fields.size(); ++index) {
        const TableField& field = fields[index];
        sqlite3_reset(insert.get());
        sqlite3_clear_bindings(insert.get());
        sqlite3_bind_int64(insert.get(), 1, table_id);
        sqlite3_bind_int64(insert.get(), 2, static_cast<sqlite3_int64>(index));
        bind_text(insert.get(), 3, field.key);
        bind_text(insert.get(), 4, field.name);
        bind_text(insert.get(), 5, type_name_for(field.type));
        sqlite3_bind_int(insert.get(), 6, field.required ? 1 : 0);
        if (sqlite3_step(insert.get()) != SQLITE_DONE) {
            return sqlite_failure(database_, "store the field definition");
        }
    }
    return ESP_OK;
}

bool DatabaseService::field_type_from_name(const std::string& name, FieldType& type) {
    return parse_field_type(name, type);
}

const char* DatabaseService::field_type_name(FieldType type) {
    return type_name_for(type);
}

esp_err_t DatabaseService::validate_table(const TableDefinition& definition,
                                           std::string& error_message) {
    if (normalized_name(definition.name).empty()) {
        error_message = "El nombre de la tabla es obligatorio";
        return ESP_ERR_INVALID_ARG;
    }
    if (definition.name.size() > maximum_table_name_length) {
        error_message = "El nombre de la tabla no puede superar 32 caracteres";
        return ESP_ERR_INVALID_ARG;
    }
    if (definition.description.size() > maximum_table_description_length) {
        error_message = "La descripcion no puede superar 120 caracteres";
        return ESP_ERR_INVALID_ARG;
    }
    if (definition.fields.empty()) {
        error_message = "La tabla necesita al menos un campo";
        return ESP_ERR_INVALID_ARG;
    }
    if (definition.fields.size() > maximum_field_count) {
        error_message = "La tabla admite hasta 8 campos";
        return ESP_ERR_INVALID_ARG;
    }

    for (const TableField& field : definition.fields) {
        if (normalized_name(field.name).empty()) {
            error_message = "Todos los campos necesitan un nombre";
            return ESP_ERR_INVALID_ARG;
        }
        if (field.name.size() > maximum_field_name_length) {
            error_message = "El nombre de un campo no puede superar 32 caracteres";
            return ESP_ERR_INVALID_ARG;
        }
        for (const char character : field.name) {
            if (static_cast<unsigned char>(character) < 0x20) {
                error_message = "El nombre de un campo no puede llevar caracteres de control";
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    return ESP_OK;
}

esp_err_t DatabaseService::validate_values(const std::vector<TableField>& fields,
                                           const std::vector<std::string>& values,
                                           std::string& error_message) {
    if (values.size() != fields.size()) {
        error_message = "La cantidad de valores no coincide con los campos de la tabla";
        return ESP_ERR_INVALID_ARG;
    }

    for (std::size_t index = 0; index < fields.size(); ++index) {
        const TableField& field = fields[index];
        const std::string& value = values[index];

        if (value.size() > maximum_value_length) {
            error_message = "El valor de «" + field.name + "» es demasiado largo";
            return ESP_ERR_INVALID_ARG;
        }
        if (field.required && value.empty()) {
            error_message = "El campo «" + field.name + "» es obligatorio";
            return ESP_ERR_INVALID_ARG;
        }
        if (value.empty()) {
            continue;
        }

        switch (field.type) {
            case FieldType::Number: {
                double parsed = 0.0;
                if (!parse_number(value, parsed)) {
                    error_message = "«" + field.name + "» debe ser un numero";
                    return ESP_ERR_INVALID_ARG;
                }
                break;
            }
            case FieldType::Boolean: {
                int parsed = 0;
                if (!parse_boolean(value, parsed)) {
                    error_message = "«" + field.name + "» debe ser verdadero o falso";
                    return ESP_ERR_INVALID_ARG;
                }
                break;
            }
            case FieldType::Date:
                if (!is_valid_date(value)) {
                    error_message = "«" + field.name + "» debe tener el formato AAAA-MM-DD";
                    return ESP_ERR_INVALID_ARG;
                }
                break;
            case FieldType::Text:
            default:
                break;
        }
    }
    return ESP_OK;
}

esp_err_t DatabaseService::create_table(const TableDefinition& definition,
                                         TableDefinition& created) {
    std::string error_message;
    const esp_err_t validation = validate_table(definition, error_message);
    if (validation != ESP_OK) {
        return validation;
    }

    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    Transaction transaction(database_);
    if (!transaction.begin()) {
        return ESP_FAIL;
    }

    Statement count_statement;
    if (count_statement.prepare(database_, "SELECT COUNT(*) FROM record_tables") != ESP_OK) {
        return ESP_FAIL;
    }
    if (sqlite3_step(count_statement.get()) == SQLITE_ROW &&
        sqlite3_column_int64(count_statement.get(), 0) >=
            static_cast<sqlite3_int64>(maximum_table_count)) {
        return ESP_ERR_NO_MEM;
    }

    const std::string wanted = normalized_name(definition.name);
    Statement names_statement;
    if (names_statement.prepare(database_, "SELECT name FROM record_tables") != ESP_OK) {
        return ESP_FAIL;
    }
    while (sqlite3_step(names_statement.get()) == SQLITE_ROW) {
        if (normalized_name(column_text(names_statement.get(), 0)) == wanted) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    const std::int64_t now = current_timestamp();
    Statement insert;
    if (insert.prepare(database_,
                       "INSERT INTO record_tables (name, description, data_table, version, "
                       "created_at, updated_at) VALUES (?, ?, '', 1, ?, ?)") != ESP_OK) {
        return ESP_FAIL;
    }
    bind_text(insert.get(), 1, definition.name);
    bind_text(insert.get(), 2, definition.description);
    sqlite3_bind_int64(insert.get(), 3, now);
    sqlite3_bind_int64(insert.get(), 4, now);
    if (sqlite3_step(insert.get()) != SQLITE_DONE) {
        return sqlite_failure(database_, "create the table");
    }
    const std::int64_t table_id = sqlite3_last_insert_rowid(database_);

    // Las claves de las columnas las genera el servicio, nunca el usuario.
    std::vector<TableField> fields = definition.fields;
    for (std::size_t index = 0; index < fields.size(); ++index) {
        fields[index].key = column_key(index);
    }

    const std::string data_table = data_table_name(table_id, 1);
    if (create_data_table_unlocked(data_table, fields) != ESP_OK) {
        return ESP_FAIL;
    }

    Statement update;
    if (update.prepare(database_, "UPDATE record_tables SET data_table = ? WHERE id = ?") !=
        ESP_OK) {
        return ESP_FAIL;
    }
    bind_text(update.get(), 1, data_table);
    sqlite3_bind_int64(update.get(), 2, table_id);
    if (sqlite3_step(update.get()) != SQLITE_DONE) {
        return ESP_FAIL;
    }

    if (store_fields_unlocked(table_id, fields) != ESP_OK) {
        return ESP_FAIL;
    }

    const std::optional<TableDefinition> stored = find_table_unlocked(table_id);
    if (!stored.has_value()) {
        return ESP_FAIL;
    }
    created = *stored;
    if (!transaction.commit()) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t DatabaseService::update_table(std::int64_t id, const TableDefinition& definition) {
    std::string error_message;
    const esp_err_t validation = validate_table(definition, error_message);
    if (validation != ESP_OK) {
        return validation;
    }

    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    Transaction transaction(database_);
    if (!transaction.begin()) {
        return ESP_FAIL;
    }

    const std::optional<TableDefinition> existing = find_table_unlocked(id);
    if (!existing.has_value()) {
        return ESP_ERR_NOT_FOUND;
    }

    const std::string wanted = normalized_name(definition.name);
    Statement names_statement;
    if (names_statement.prepare(database_, "SELECT id, name FROM record_tables") != ESP_OK) {
        return ESP_FAIL;
    }
    while (sqlite3_step(names_statement.get()) == SQLITE_ROW) {
        const std::int64_t other_id = sqlite3_column_int64(names_statement.get(), 0);
        if (other_id != id &&
            normalized_name(column_text(names_statement.get(), 1)) == wanted) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    std::vector<TableField> fields = definition.fields;
    for (std::size_t index = 0; index < fields.size(); ++index) {
        fields[index].key = column_key(index);
    }

    const std::int64_t now = current_timestamp();
    const std::string previous_data_table = existing->data_table;

    if (!fields_layout_equal(existing->fields, fields)) {
        // El almacenamiento cambia: se crea una tabla nueva y se copian las
        // columnas comunes. SQLite esta compilado sin ALTER TABLE, asi que
        // no se puede modificar la tabla en su sitio.
        const std::int64_t version = existing->version + 1;
        const std::string data_table = data_table_name(id, version);
        if (create_data_table_unlocked(data_table, fields) != ESP_OK) {
            return ESP_FAIL;
        }
        const std::size_t common = std::min(existing->fields.size(), fields.size());
        if (common > 0 && !previous_data_table.empty()) {
            std::string columns;
            for (std::size_t index = 0; index < common; ++index) {
                columns += ", " + column_key(index);
            }
            const std::string copy_sql =
                "INSERT INTO " + data_table + " (id" + columns + ", created_at, updated_at) " +
                "SELECT id" + columns + ", created_at, updated_at FROM " + previous_data_table;
            char* copy_error = nullptr;
            if (sqlite3_exec(database_, copy_sql.c_str(), nullptr, nullptr, &copy_error) !=
                SQLITE_OK) {
                const esp_err_t failure = sqlite_failure(database_, "copy the rows");
                sqlite3_free(copy_error);
                return failure;
            }
            sqlite3_free(copy_error);
        }

        Statement update;
        if (update.prepare(database_,
                           "UPDATE record_tables SET name = ?, description = ?, data_table = ?, "
                           "version = ?, updated_at = ? WHERE id = ?") != ESP_OK) {
            return ESP_FAIL;
        }
        bind_text(update.get(), 1, definition.name);
        bind_text(update.get(), 2, definition.description);
        bind_text(update.get(), 3, data_table);
        sqlite3_bind_int64(update.get(), 4, version);
        sqlite3_bind_int64(update.get(), 5, now);
        sqlite3_bind_int64(update.get(), 6, id);
        if (sqlite3_step(update.get()) != SQLITE_DONE) {
            return ESP_FAIL;
        }
        drop_data_table_unlocked(previous_data_table);
    } else {
        // Solo cambian el nombre, la descripcion o los campos: basta con
        // actualizar los metadatos.
        Statement update;
        if (update.prepare(database_,
                           "UPDATE record_tables SET name = ?, description = ?, updated_at = ? "
                           "WHERE id = ?") != ESP_OK) {
            return ESP_FAIL;
        }
        bind_text(update.get(), 1, definition.name);
        bind_text(update.get(), 2, definition.description);
        sqlite3_bind_int64(update.get(), 3, now);
        sqlite3_bind_int64(update.get(), 4, id);
        if (sqlite3_step(update.get()) != SQLITE_DONE) {
            return ESP_FAIL;
        }
    }

    if (store_fields_unlocked(id, fields) != ESP_OK) {
        return ESP_FAIL;
    }
    if (!transaction.commit()) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t DatabaseService::remove_table(std::int64_t id) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    Transaction transaction(database_);
    if (!transaction.begin()) {
        return ESP_FAIL;
    }

    const std::optional<TableDefinition> existing = find_table_unlocked(id);
    if (!existing.has_value()) {
        return ESP_ERR_NOT_FOUND;
    }

    Statement remove_fields;
    if (remove_fields.prepare(database_, "DELETE FROM record_table_fields WHERE table_id = ?") !=
        ESP_OK) {
        return ESP_FAIL;
    }
    sqlite3_bind_int64(remove_fields.get(), 1, id);
    if (sqlite3_step(remove_fields.get()) != SQLITE_DONE) {
        return ESP_FAIL;
    }

    if (!existing->data_table.empty()) {
        drop_data_table_unlocked(existing->data_table);
    }

    Statement remove;
    if (remove.prepare(database_, "DELETE FROM record_tables WHERE id = ?") != ESP_OK) {
        return ESP_FAIL;
    }
    sqlite3_bind_int64(remove.get(), 1, id);
    if (sqlite3_step(remove.get()) != SQLITE_DONE) {
        ESP_LOGE(tag, "Unable to delete the table: %s", sqlite3_errmsg(database_));
        return ESP_FAIL;
    }
    if (!transaction.commit()) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

std::vector<TableRow> DatabaseService::list_rows(std::int64_t table_id, std::size_t limit,
                                                  std::size_t offset) const {
    std::vector<TableRow> rows;
    std::lock_guard<std::mutex> guard(mutex_);

    const std::optional<TableDefinition> definition = find_table_unlocked(table_id);
    if (!definition.has_value() || !is_safe_identifier(definition->data_table)) {
        return rows;
    }

    const std::size_t effective_limit =
        limit == 0 ? default_list_limit : std::min(limit, maximum_list_limit);

    std::string sql = "SELECT id";
    for (const TableField& field : definition->fields) {
        sql += ", " + field.key;
    }
    sql += ", created_at, updated_at FROM " + definition->data_table +
           " ORDER BY id DESC LIMIT ? OFFSET ?";

    Statement statement;
    if (statement.prepare(database_, sql.c_str()) != ESP_OK) {
        return rows;
    }
    sqlite3_bind_int64(statement.get(), 1, static_cast<sqlite3_int64>(effective_limit));
    sqlite3_bind_int64(statement.get(), 2, static_cast<sqlite3_int64>(offset));

    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        rows.push_back(read_table_row(statement.get(), *definition));
    }
    return rows;
}

std::optional<TableRow> DatabaseService::get_row(std::int64_t table_id,
                                                 std::int64_t row_id) const {
    std::lock_guard<std::mutex> guard(mutex_);

    const std::optional<TableDefinition> definition = find_table_unlocked(table_id);
    if (!definition.has_value() || !is_safe_identifier(definition->data_table)) {
        return std::nullopt;
    }

    std::string sql = "SELECT id";
    for (const TableField& field : definition->fields) {
        sql += ", " + field.key;
    }
    sql += ", created_at, updated_at FROM " + definition->data_table + " WHERE id = ?";

    Statement statement;
    if (statement.prepare(database_, sql.c_str()) != ESP_OK) {
        return std::nullopt;
    }
    sqlite3_bind_int64(statement.get(), 1, row_id);

    if (sqlite3_step(statement.get()) != SQLITE_ROW) {
        return std::nullopt;
    }
    return read_table_row(statement.get(), *definition);
}

esp_err_t DatabaseService::create_row(std::int64_t table_id,
                                      const std::vector<std::string>& values,
                                      std::int64_t& created_id) {
    std::lock_guard<std::mutex> guard(mutex_);

    const std::optional<TableDefinition> definition = find_table_unlocked(table_id);
    if (!definition.has_value()) {
        return ESP_ERR_NOT_FOUND;
    }

    std::string error_message;
    if (validate_values(definition->fields, values, error_message) != ESP_OK) {
        return ESP_ERR_INVALID_ARG;
    }
    if (count_rows_unlocked(definition->data_table) >=
        static_cast<std::int64_t>(maximum_row_count)) {
        return ESP_ERR_NO_MEM;
    }

    std::string sql = "INSERT INTO " + definition->data_table + " (";
    for (std::size_t index = 0; index < definition->fields.size(); ++index) {
        sql += definition->fields[index].key + ", ";
    }
    sql += "created_at, updated_at) VALUES (";
    for (std::size_t index = 0; index < definition->fields.size(); ++index) {
        sql += "?, ";
    }
    sql += "?, ?)";

    Statement statement;
    if (statement.prepare(database_, sql.c_str()) != ESP_OK) {
        return ESP_FAIL;
    }
    for (std::size_t index = 0; index < definition->fields.size(); ++index) {
        if (!bind_field_value(statement.get(), static_cast<int>(index) + 1,
                              definition->fields[index].type, values[index])) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    const std::int64_t now = current_timestamp();
    sqlite3_bind_int64(statement.get(), static_cast<int>(definition->fields.size()) + 1, now);
    sqlite3_bind_int64(statement.get(), static_cast<int>(definition->fields.size()) + 2, now);

    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
        return sqlite_failure(database_, "insert the row");
    }
    created_id = sqlite3_last_insert_rowid(database_);
    return ESP_OK;
}

esp_err_t DatabaseService::update_row(std::int64_t table_id, std::int64_t row_id,
                                      const std::vector<std::string>& values) {
    std::lock_guard<std::mutex> guard(mutex_);

    const std::optional<TableDefinition> definition = find_table_unlocked(table_id);
    if (!definition.has_value()) {
        return ESP_ERR_NOT_FOUND;
    }

    std::string error_message;
    if (validate_values(definition->fields, values, error_message) != ESP_OK) {
        return ESP_ERR_INVALID_ARG;
    }

    std::string sql = "UPDATE " + definition->data_table + " SET ";
    for (std::size_t index = 0; index < definition->fields.size(); ++index) {
        sql += definition->fields[index].key + " = ?, ";
    }
    sql += "updated_at = ? WHERE id = ?";

    Statement statement;
    if (statement.prepare(database_, sql.c_str()) != ESP_OK) {
        return ESP_FAIL;
    }
    for (std::size_t index = 0; index < definition->fields.size(); ++index) {
        if (!bind_field_value(statement.get(), static_cast<int>(index) + 1,
                              definition->fields[index].type, values[index])) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    sqlite3_bind_int64(statement.get(), static_cast<int>(definition->fields.size()) + 1,
                       current_timestamp());
    sqlite3_bind_int64(statement.get(), static_cast<int>(definition->fields.size()) + 2, row_id);

    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
        return sqlite_failure(database_, "update the row");
    }
    if (sqlite3_changes(database_) == 0) {
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

esp_err_t DatabaseService::remove_row(std::int64_t table_id, std::int64_t row_id) {
    std::lock_guard<std::mutex> guard(mutex_);

    const std::optional<TableDefinition> definition = find_table_unlocked(table_id);
    if (!definition.has_value()) {
        return ESP_ERR_NOT_FOUND;
    }

    const std::string sql = "DELETE FROM " + definition->data_table + " WHERE id = ?";
    Statement statement;
    if (statement.prepare(database_, sql.c_str()) != ESP_OK) {
        return ESP_FAIL;
    }
    sqlite3_bind_int64(statement.get(), 1, row_id);

    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
        ESP_LOGE(tag, "Unable to delete the row: %s", sqlite3_errmsg(database_));
        return ESP_FAIL;
    }
    if (sqlite3_changes(database_) == 0) {
        return ESP_ERR_NOT_FOUND;
    }
    return ESP_OK;
}

/*
 * Copias de seguridad.
 *
 * La copia se hace copiando el fichero de la base de datos con el mutex
 * tomado: como todas las escrituras pasan por la misma conexion, el
 * contenido es siempre el de una base de datos coherente. No se puede usar
 * la API de copia de SQLite (sqlite3_backup) porque la copia intermedia
 * ocuparia tanto espacio como la base de datos, y la particion es de 512 KiB.
 */

const char* DatabaseService::restore_temporary_path() noexcept {
    return restore_temporary_file;
}

esp_err_t DatabaseService::free_space(std::size_t& free_bytes) {
    std::uint64_t total_bytes = 0;
    std::uint64_t available_bytes = 0;
    const esp_err_t result =
        esp_vfs_fat_info(storage_mount_path, &total_bytes, &available_bytes);
    if (result != ESP_OK) {
        return result;
    }
    free_bytes = static_cast<std::size_t>(available_bytes);
    return ESP_OK;
}

std::size_t DatabaseService::snapshot_size() const {
    std::lock_guard<std::mutex> guard(mutex_);

    struct stat information{};
    if (stat(database_path, &information) != 0) {
        return 0;
    }
    return static_cast<std::size_t>(information.st_size);
}

esp_err_t DatabaseService::export_snapshot(const SnapshotSink& sink) const {
    if (!sink) {
        return ESP_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    FILE* file = std::fopen(database_path, "rb");
    if (file == nullptr) {
        ESP_LOGE(tag, "Unable to read the database file: errno=%d", errno);
        return ESP_ERR_NOT_FOUND;
    }

    char buffer[snapshot_chunk_size];
    bool aborted = false;
    while (true) {
        const std::size_t read = std::fread(buffer, 1, sizeof(buffer), file);
        if (read > 0 && !sink(buffer, read)) {
            aborted = true;
            break;
        }
        if (read < sizeof(buffer)) {
            break;
        }
    }
    const bool failed = std::ferror(file) != 0;
    std::fclose(file);

    if (aborted || failed) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

std::unique_lock<std::mutex> DatabaseService::lock_restore() const {
    return std::unique_lock<std::mutex>(restore_mutex_);
}

esp_err_t DatabaseService::restore_snapshot(const std::string& path) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (database_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (path.empty()) {
        return ESP_ERR_INVALID_ARG;
    }

    // Comprobacion barata de la estructura del fichero: si no es una base de
    // datos, la base de datos actual se queda como estaba.
    if (!has_valid_sqlite_layout(path.c_str())) {
        ESP_LOGE(tag, "The uploaded file is not a SQLite database");
        return ESP_ERR_INVALID_ARG;
    }

    // La copia se valida abriéndola como la base de datos del panel (la
    // unica conexion que hay), no con una segunda conexion: SQLite esta
    // compilado sin soporte de hilos y el servicio solo garantiza una
    // conexion activa. Si la copia no se puede abrir, se vuelve atras.
    close_unlocked();

    // El diario de rollback pertenece a la base de datos anterior: si
    // existiera y estuviera "caliente", SQLite intentaria deshacer la
    // transaccion sobre la base restaurada. En modo PERSIST la cabecera del
    // diario se pone a cero al terminar cada transaccion, asi que no deberia
    // pasar, pero se limpia igualmente.
    remove_file(journal_path);

    // La base actual se aparta con un renombrado (que no ocupa espacio) para
    // poder volver atras si la nueva no se puede abrir.
    remove_file(previous_database_path);
    if (std::rename(database_path, previous_database_path) != 0) {
        ESP_LOGE(tag, "Unable to move the current database aside: errno=%d", errno);
        open_unlocked();
        return ESP_FAIL;
    }

    if (std::rename(path.c_str(), database_path) != 0) {
        ESP_LOGE(tag, "Unable to publish the restored database: errno=%d", errno);
        std::rename(previous_database_path, database_path);
        open_unlocked();
        return ESP_FAIL;
    }

    const esp_err_t result = open_unlocked();
    if (result != ESP_OK) {
        ESP_LOGE(tag, "The restored database could not be opened: %s",
                 esp_err_to_name(result));
        close_unlocked();
        remove_file(database_path);
        std::rename(previous_database_path, database_path);
        open_unlocked();
        return ESP_ERR_INVALID_ARG;
    }

    remove_file(previous_database_path);
    ESP_LOGI(tag, "The database was restored from a backup");
    return ESP_OK;
}

}  // namespace esp_admin::database
