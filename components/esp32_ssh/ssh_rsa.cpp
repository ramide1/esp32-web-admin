/*
 * Verificacion de firmas RSA PKCS#1 v1.5 (rsa-sha2-256).
 *
 * La API PSA de ESP-IDF 6.1 (mbedtls 4.1.0) devuelve
 * PSA_ERROR_INVALID_SIGNATURE al verificar firmas RSA en este ESP32 incluso
 * con vectores de prueba validos: la exponenciacion modular interna de
 * mbedtls produce un resultado distinto del esperado. Como el exponente
 * publico del servidor no es secreto, la operacion se rehace aqui con
 * Montgomery y aritmetica propia sobre limbs de 32 bits.
 *
 * Solo se admiten claves de hasta 8192 bits, mas que suficiente para las
 * claves de host que usa el tunel (RSA-4096).
 *
 * El archivo no depende de ningun modulo de ESP-IDF: asi se puede compilar
 * y probar en un host contra vectores generados con Python.
 */

#include "ssh_rsa.h"

#include <cstring>
#include <memory>

namespace {

constexpr size_t kLimbBits = 32;
constexpr size_t kMaxKeyBits = 8192;
constexpr size_t kMaxLimbs = kMaxKeyBits / kLimbBits;

using limb_t = uint32_t;
using wide_t = uint64_t;

// DigestInfo de SHA-256 (RFC 8017, 9.2 nota 1): el hash va justo detras.
constexpr uint8_t kSha256DigestInfo[] = {
    0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65,
    0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20,
};
constexpr size_t kSha256DigestInfoSize = sizeof(kSha256DigestInfo);

// Espacio de trabajo: se reserva en el heap porque la tarea del tunel tiene
// poco espacio de pila.
class Workspace {
public:
    explicit Workspace(size_t limbs)
        : limbs_(limbs), storage(new limb_t[6 * limbs + 2 * limbs + 1]()) {
        modulus = storage.get();
        value = modulus + limbs_;
        r_squared = value + limbs_;
        base = r_squared + limbs_;
        accumulator = base + limbs_;
        one = accumulator + limbs_;
        temporary = one + limbs_;
        one[0] = 1;
    }

    size_t limbs() const { return limbs_; }

    limb_t* modulus;
    limb_t* value;
    limb_t* r_squared;
    limb_t* base;
    limb_t* accumulator;
    limb_t* one;
    limb_t* temporary;

private:
    size_t limbs_;
    std::unique_ptr<limb_t[]> storage;
};

void clear_limbs(limb_t* value, size_t count) {
    memset(value, 0, count * sizeof(limb_t));
}

// Importa un entero big-endian sin signo. Devuelve false si no cabe.
bool import_big_endian(limb_t* out, size_t out_limbs, const uint8_t* data, size_t length) {
    if (data == nullptr || length > out_limbs * sizeof(limb_t)) {
        return false;
    }
    clear_limbs(out, out_limbs);
    size_t index = 0;
    for (size_t i = length; i > 0; --i) {
        out[index / 4] |= static_cast<limb_t>(data[i - 1]) << (8 * (index % 4));
        ++index;
    }
    return true;
}

// Exporta un entero en big-endian de "length" bytes.
void export_big_endian(uint8_t* out, size_t length, const limb_t* value) {
    for (size_t i = 0; i < length; ++i) {
        out[length - 1 - i] = static_cast<uint8_t>(value[i / 4] >> (8 * (i % 4)));
    }
}

// d += b * s, con d_length >= s_length. Devuelve el acarreo final.
limb_t multiply_add(limb_t* d, size_t d_length, const limb_t* s, size_t s_length, limb_t b) {
    limb_t carry = 0;
    for (size_t i = 0; i < s_length; ++i) {
        const wide_t product = static_cast<wide_t>(b) * s[i] + d[i] + carry;
        d[i] = static_cast<limb_t>(product);
        carry = static_cast<limb_t>(product >> 32);
    }
    for (size_t i = s_length; i < d_length; ++i) {
        const wide_t sum = static_cast<wide_t>(d[i]) + carry;
        d[i] = static_cast<limb_t>(sum);
        carry = static_cast<limb_t>(sum >> 32);
    }
    return carry;
}

// Compara dos numeros: true si a >= b.
bool greater_or_equal(const limb_t* a, const limb_t* b, size_t limbs) {
    for (size_t i = limbs; i > 0; --i) {
        if (a[i - 1] != b[i - 1]) {
            return a[i - 1] > b[i - 1];
        }
    }
    return true;
}

// a -= b (se supone a >= b).
void subtract(limb_t* a, const limb_t* b, size_t limbs) {
    limb_t borrow = 0;
    for (size_t i = 0; i < limbs; ++i) {
        const wide_t difference = static_cast<wide_t>(a[i]) - b[i] - borrow;
        a[i] = static_cast<limb_t>(difference);
        borrow = static_cast<limb_t>(difference >> 32) & 1u;
    }
}

// -n0^-1 mod 2^32 (n0 debe ser impar). Se calcula con la iteracion de
// Newton, que duplica la precision en cada paso.
limb_t montgomery_inverse(limb_t n0) {
    limb_t inverse = 1;
    for (int i = 0; i < 5; ++i) {
        inverse *= 2u - n0 * inverse;
    }
    return 0u - inverse;
}

// Producto de Montgomery: out = a * b * R^-1 mod n (metodo CIOS).
// Los tres operandos son menores que n y "temporary" necesita 2*limbs+1
// limbs.
void montgomery_multiply(limb_t* out, const limb_t* a, const limb_t* b, const limb_t* n,
                         size_t limbs, limb_t n0inv, limb_t* temporary) {
    memset(temporary, 0, (2 * limbs + 1) * sizeof(limb_t));
    limb_t* t = temporary;
    for (size_t i = 0; i < limbs; ++i) {
        const limb_t u0 = a[i];
        const limb_t u1 = static_cast<limb_t>(
            (static_cast<wide_t>(t[0]) + static_cast<wide_t>(u0) * b[0]) * n0inv);
        (void)multiply_add(t, limbs + 2, b, limbs, u0);
        (void)multiply_add(t, limbs + 2, n, limbs, u1);
        ++t;
    }

    // El resultado queda en t[0..limbs-1], con el posible acarreo en
    // t[limbs]. Se resta n y se restituye el valor original si hacia falta.
    const limb_t carry = t[limbs];
    limb_t borrow = 0;
    for (size_t i = 0; i < limbs; ++i) {
        const wide_t difference = static_cast<wide_t>(t[i]) - n[i] - borrow;
        out[i] = static_cast<limb_t>(difference);
        borrow = static_cast<limb_t>(difference >> 32) & 1u;
    }
    if ((carry ^ borrow) != 0) {
        memcpy(out, t, limbs * sizeof(limb_t));
    }
}

// Calcula R^2 mod n con duplicaciones sucesivas (R = 2^(32*limbs)).
void compute_r_squared(limb_t* r_squared, const limb_t* n, size_t limbs) {
    clear_limbs(r_squared, limbs);
    r_squared[0] = 1;
    const size_t iterations = 2 * kLimbBits * limbs;
    for (size_t i = 0; i < iterations; ++i) {
        limb_t carry = 0;
        for (size_t j = 0; j < limbs; ++j) {
            const limb_t next = r_squared[j] >> (kLimbBits - 1);
            r_squared[j] = (r_squared[j] << 1) | carry;
            carry = next;
        }
        // 2 * r < 2 * n, asi que basta con una resta.
        if (carry != 0 || greater_or_equal(r_squared, n, limbs)) {
            subtract(r_squared, n, limbs);
        }
    }
}

// Calcula base^exponent mod n con el exponente en simple binario.
bool modular_exponentiation(limb_t* out, const limb_t* base_value, const limb_t* exponent,
                             size_t exponent_limbs, const limb_t* n, size_t limbs,
                             Workspace& workspace) {
    const limb_t n0inv = montgomery_inverse(n[0]);
    compute_r_squared(workspace.r_squared, n, limbs);

    // base en forma de Montgomery (base * R).
    montgomery_multiply(workspace.base, base_value, workspace.r_squared, n, limbs, n0inv,
                        workspace.temporary);
    // Acumulador inicial: 1 en forma de Montgomery.
    montgomery_multiply(workspace.accumulator, workspace.one, workspace.r_squared, n, limbs,
                        n0inv, workspace.temporary);

    for (size_t limb = exponent_limbs; limb > 0; --limb) {
        const limb_t word = exponent[limb - 1];
        for (int bit = static_cast<int>(kLimbBits) - 1; bit >= 0; --bit) {
            montgomery_multiply(workspace.accumulator, workspace.accumulator,
                                workspace.accumulator, n, limbs, n0inv, workspace.temporary);
            if (((word >> bit) & 1u) != 0) {
                montgomery_multiply(workspace.accumulator, workspace.accumulator,
                                    workspace.base, n, limbs, n0inv, workspace.temporary);
            }
        }
    }

    // Vuelta a la forma normal (multiplicar por 1 * R^-1).
    montgomery_multiply(out, workspace.accumulator, workspace.one, n, limbs, n0inv,
                        workspace.temporary);
    return true;
}

// Extrae una cadena con prefijo de longitud del blob de la clave.
bool read_string(const uint8_t* payload, size_t length, size_t* offset, const uint8_t** value,
                 size_t* value_length) {
    if (payload == nullptr || offset == nullptr || value == nullptr || value_length == nullptr) {
        return false;
    }
    if (*offset + 4 > length) {
        return false;
    }
    const size_t size = (static_cast<size_t>(payload[*offset]) << 24) |
                         (static_cast<size_t>(payload[*offset + 1]) << 16) |
                         (static_cast<size_t>(payload[*offset + 2]) << 8) |
                         static_cast<size_t>(payload[*offset + 3]);
    *offset += 4;
    if (size > length - *offset) {
        return false;
    }
    *value = payload + *offset;
    *value_length = size;
    *offset += size;
    return true;
}

// Elimina los ceros iniciales de un mpint positivo.
void strip_leading_zeros(const uint8_t** value, size_t* length) {
    while (*length > 0 && (*value)[0] == 0) {
        ++(*value);
        --(*length);
    }
}

}  // namespace

extern "C" bool ssh_rsa_verify_pkcs1_sha256(const uint8_t* host_key, size_t host_key_length,
                                             const uint8_t* hash, size_t hash_length,
                                             const uint8_t* signature,
                                             size_t signature_length) {
    if (host_key == nullptr || hash == nullptr || signature == nullptr) {
        return false;
    }
    if (hash_length != 32) {
        return false;
    }

    // Clave publica SSH: "ssh-rsa" + e + n.
    size_t offset = 0;
    const uint8_t* key_type = nullptr;
    size_t key_type_length = 0;
    if (!read_string(host_key, host_key_length, &offset, &key_type, &key_type_length)) {
        return false;
    }
    if (key_type_length != 7 || memcmp(key_type, "ssh-rsa", 7) != 0) {
        return false;
    }
    const uint8_t* exponent = nullptr;
    size_t exponent_length = 0;
    const uint8_t* modulus = nullptr;
    size_t modulus_length = 0;
    if (!read_string(host_key, host_key_length, &offset, &exponent, &exponent_length)) {
        return false;
    }
    if (!read_string(host_key, host_key_length, &offset, &modulus, &modulus_length)) {
        return false;
    }
    if (offset != host_key_length) {
        return false;
    }
    strip_leading_zeros(&exponent, &exponent_length);
    strip_leading_zeros(&modulus, &modulus_length);
    if (exponent_length == 0 || modulus_length == 0) {
        return false;
    }
    if (modulus_length > kMaxKeyBits / 8 || exponent_length > sizeof(limb_t) * 4) {
        return false;
    }
    // La firma tiene la misma longitud que el modulo.
    if (signature_length != modulus_length) {
        return false;
    }

    const size_t limbs = (modulus_length + 3) / 4;
    Workspace workspace(limbs);

    if (!import_big_endian(workspace.modulus, limbs, modulus, modulus_length)) {
        return false;
    }
    // El modulo tiene que ser impar para que Montgomery sea valido.
    if ((workspace.modulus[0] & 1u) == 0) {
        return false;
    }
    limb_t exponent_value[4] = {};
    if (!import_big_endian(exponent_value, 4, exponent, exponent_length)) {
        return false;
    }

    // Firma -> entero -> base^e mod n.
    if (!import_big_endian(workspace.value, limbs, signature, signature_length)) {
        return false;
    }
    if (greater_or_equal(workspace.value, workspace.modulus, limbs)) {
        return false;
    }

    // Solo se recorren los limbs significativos del exponente.
    size_t exponent_limbs = 4;
    while (exponent_limbs > 1 && exponent_value[exponent_limbs - 1] == 0) {
        --exponent_limbs;
    }

    std::unique_ptr<limb_t[]> result(new limb_t[limbs]());
    if (!modular_exponentiation(result.get(), workspace.value, exponent_value, exponent_limbs,
                                workspace.modulus, limbs, workspace)) {
        return false;
    }

    // Codificacion PKCS#1 v1.5 esperada: 0x00 || 0x01 || 0xFF... || 0x00 ||
    // DigestInfo.
    const size_t digest_length = kSha256DigestInfoSize + hash_length;
    if (modulus_length < digest_length + 11) {
        return false;
    }
    std::unique_ptr<uint8_t[]> expected(new uint8_t[modulus_length]());
    expected[0] = 0x00;
    expected[1] = 0x01;
    memset(expected.get() + 2, 0xFF, modulus_length - digest_length - 3);
    expected[modulus_length - digest_length - 1] = 0x00;
    memcpy(expected.get() + modulus_length - digest_length, kSha256DigestInfo,
           kSha256DigestInfoSize);
    memcpy(expected.get() + modulus_length - hash_length, hash, hash_length);

    std::unique_ptr<uint8_t[]> recovered(new uint8_t[modulus_length]());
    export_big_endian(recovered.get(), modulus_length, result.get());

    // Comparacion en tiempo constante.
    uint8_t difference = 0;
    for (size_t i = 0; i < modulus_length; ++i) {
        difference |= static_cast<uint8_t>(expected[i] ^ recovered[i]);
    }
    return difference == 0;
}
