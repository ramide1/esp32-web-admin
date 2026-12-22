#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "esp_err.h"

// La amalgamacion de SQLite se declara aqui para no arrastrar su cabecera
// (700 KB) a todos los ficheros que usan este servicio.
struct sqlite3;

namespace esp_admin::database {

// Un registro de la tabla generica que gestiona el modulo "Registros".
struct Record {
    std::int64_t id{};
    std::string name;
    std::string category;
    std::int64_t quantity{};
    std::string notes;
    std::int64_t created_at{};
    std::int64_t updated_at{};
};

// Datos que se envian al crear o editar un registro.
struct RecordInput {
    std::string name;
    std::string category;
    std::int64_t quantity{};
    std::string notes;
};

// Tipo de dato de un campo de una tabla creada por el usuario.
enum class FieldType {
    Text,
    Number,
    Boolean,
    Date,
};

// Campo de una tabla personalizada. La clave es un identificador interno
// (c1, c2...) que se usa como nombre de columna; el nombre es la etiqueta
// que ve el usuario.
struct TableField {
    std::string key;
    std::string name;
    FieldType type{FieldType::Text};
    bool required{false};
};

// Definicion de una tabla creada por el usuario.
struct TableDefinition {
    std::int64_t id{};
    std::string name;
    std::string description;
    // Nombre fisico de la tabla donde se guardan las filas. Lo genera el
    // servicio ("rt_<id>_<version>"), nunca el usuario.
    std::string data_table;
    // Version del esquema de la tabla. Cada vez que cambian los campos se
    // crea una tabla fisica nueva y se copian las columnas comunes.
    std::int64_t version{1};
    std::vector<TableField> fields;
    std::int64_t created_at{};
    std::int64_t updated_at{};
    std::int64_t row_count{};
};

// Fila de una tabla personalizada. Los valores siguen el orden de los campos
// de la definicion.
struct TableRow {
    std::int64_t id{};
    std::vector<std::string> values;
    std::int64_t created_at{};
    std::int64_t updated_at{};
};

// Base de datos SQLite que respalda el modulo "Registros" del panel: una
// tabla de registros predefinidos y las tablas que crea el usuario con sus
// propios campos.
//
// La base vive en la particion "db" (FAT con wear levelling), montada en /db y
// fuera de la raiz web, para que no se pueda descargar por HTTP. Hay una unica
// conexion, protegida por un mutex, porque SQLite esta compilado sin soporte
// de hilos.
class DatabaseService {
public:
    DatabaseService() = default;
    ~DatabaseService();

    DatabaseService(const DatabaseService&) = delete;
    DatabaseService& operator=(const DatabaseService&) = delete;

    // Abre la base de datos y prepara el esquema. Si el esquema cambio desde
    // la ultima ejecucion, la tabla se recrea vacia.
    esp_err_t open();

    // Cierra la conexion. Se puede llamar aunque la base nunca se abrio.
    void close();

    bool ready() const;

    std::vector<Record> list(std::size_t limit) const;
    std::optional<Record> find(std::int64_t id) const;
    std::size_t count() const;

    esp_err_t create(const RecordInput& input, Record& created);
    esp_err_t update(std::int64_t id, const RecordInput& input, Record& updated);
    esp_err_t remove(std::int64_t id);

    // Valida los datos de entrada. Devuelve ESP_ERR_INVALID_ARG y rellena
    // error_message con el motivo en Castellano.
    static esp_err_t validate(const RecordInput& input, std::string& error_message);

    // --- Tablas creadas por el usuario -----------------------------------

    std::vector<TableDefinition> list_tables() const;
    std::optional<TableDefinition> find_table(std::int64_t id) const;
    esp_err_t create_table(const TableDefinition& definition, TableDefinition& created);
    esp_err_t update_table(std::int64_t id, const TableDefinition& definition);
    esp_err_t remove_table(std::int64_t id);

    // Lista las filas de una tabla. "limit" acota el numero de filas de la
    // pagina y "offset" indica cuantas se saltan (paginacion).
    std::vector<TableRow> list_rows(std::int64_t table_id, std::size_t limit,
                                     std::size_t offset) const;
    // Devuelve una fila concreta por su identificador.
    std::optional<TableRow> get_row(std::int64_t table_id, std::int64_t row_id) const;
    esp_err_t create_row(std::int64_t table_id, const std::vector<std::string>& values,
                         std::int64_t& created_id);
    esp_err_t update_row(std::int64_t table_id, std::int64_t row_id,
                         const std::vector<std::string>& values);
    esp_err_t remove_row(std::int64_t table_id, std::int64_t row_id);

    // Valida la definicion de una tabla y los valores de una fila.
    static esp_err_t validate_table(const TableDefinition& definition, std::string& error_message);
    static esp_err_t validate_values(const std::vector<TableField>& fields,
                                      const std::vector<std::string>& values,
                                      std::string& error_message);

    // --- Copias de seguridad ----------------------------------------------

    // Receptor de los fragmentos de una copia binaria de la base de datos.
    // Se llama con los trozos en orden y devuelve false para abortar la copia
    // (por ejemplo, si el cliente corta la conexion).
    using SnapshotSink = std::function<bool(const char* data, std::size_t size)>;

    // Escribe una copia binaria de la base de datos. El mutex permanece
    // tomado durante la copia, de modo que el contenido corresponde siempre a
    // una base de datos coherente.
    esp_err_t export_snapshot(const SnapshotSink& sink) const;

    // Sustituye la base de datos por la copia binaria guardada en "path". La
    // copia se valida antes de tocar nada y la base actual se conserva (con un
    // renombrado, que no ocupa espacio) hasta que la nueva se abre sin
    // errores.
    //
    // El llamante debe tener el mutex de restauracion tomado (vease
    // "lock_restore()"): el fichero temporal de la particion es unico y dos
    // restauraciones simultaneas lo pisarian.
    esp_err_t restore_snapshot(const std::string& path);

    // Serializa las restauraciones. El llamante toma este mutex antes de
    // escribir la copia en el fichero temporal y lo suelta cuando la base de
    // datos ya esta restaurada.
    std::unique_lock<std::mutex> lock_restore() const;

    // Tamano del fichero de la base de datos, en bytes.
    std::size_t snapshot_size() const;

    // Espacio libre de la particion de la base de datos, en bytes.
    static esp_err_t free_space(std::size_t& free_bytes);

    // Fichero donde se recibe una copia antes de validarla.
    static const char* restore_temporary_path() noexcept;

    // Traduce el nombre de un tipo de campo ("text", "number", "boolean",
    // "date") al enumerado. Devuelve false si el nombre no es valido.
    static bool field_type_from_name(const std::string& name, FieldType& type);

    // Nombre textual del tipo de campo ("text", "number", ...).
    static const char* field_type_name(FieldType type);

    static constexpr std::size_t maximum_name_length = 64;
    static constexpr std::size_t maximum_category_length = 32;
    static constexpr std::size_t maximum_notes_length = 256;
    static constexpr std::int64_t maximum_quantity = 1000000;
    static constexpr std::size_t maximum_record_count = 500;
    static constexpr std::size_t default_list_limit = 100;
    static constexpr std::size_t maximum_list_limit = 500;

    static constexpr std::size_t maximum_table_name_length = 32;
    static constexpr std::size_t maximum_table_description_length = 120;
    static constexpr std::size_t maximum_field_name_length = 32;
    static constexpr std::size_t maximum_field_count = 8;
    static constexpr std::size_t maximum_table_count = 8;
    static constexpr std::size_t maximum_row_count = 500;
    static constexpr std::size_t maximum_value_length = 256;

private:
    esp_err_t prepare_schema();
    esp_err_t mount_storage();
    // Formatea la particion de la base de datos. Se usa cuando el volumen se
    // queda incoherente y la base no se puede abrir.
    esp_err_t reformat_storage();
    // Tamano de pagina de SQLite, en bytes (0 si no se puede consultar).
    int database_page_size() const;

    // Variantes que el llamante ya tiene el mutex tomado.
    esp_err_t open_unlocked();
    void close_unlocked();
    std::optional<Record> query_one_unlocked(const char* sql, std::int64_t id) const;
    std::size_t count_unlocked() const;

    // Tablas personalizadas (el llamante ya tiene el mutex tomado).
    std::optional<TableDefinition> find_table_unlocked(std::int64_t id) const;
    std::vector<TableField> load_fields_unlocked(std::int64_t table_id) const;
    esp_err_t create_data_table_unlocked(const std::string& data_table,
                                          const std::vector<TableField>& fields) const;
    esp_err_t drop_data_table_unlocked(const std::string& data_table) const;
    esp_err_t store_fields_unlocked(std::int64_t table_id,
                                     const std::vector<TableField>& fields) const;
    std::int64_t count_rows_unlocked(const std::string& data_table) const;

    mutable std::mutex mutex_;
    // Serializa las restauraciones: el fichero temporal de la particion es
    // unico, asi que dos restauraciones simultaneas lo pisarian.
    mutable std::mutex restore_mutex_;
    sqlite3* database_{nullptr};
};

}  // namespace esp_admin::database
