#include "camera/camera_service.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <freertos/task.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "storage/filesystem_service.h"

namespace esp_admin::camera {
namespace {

constexpr char tag[] = "camera";

// Grupo y puerto multicast de WS-Discovery.
constexpr const char* discovery_group = "239.255.255.250";
constexpr std::uint16_t discovery_port = 3702;
constexpr std::uint32_t maximum_discovery_timeout_ms = 8000;

constexpr std::size_t maximum_devices = 16;
constexpr std::size_t maximum_datagram = 4096;
constexpr std::size_t maximum_rtsp_response = 8192;
constexpr std::uint32_t rtsp_timeout_ms = 5000;
// Tiempo que se espera a que la camara entregue un fotograma clave.
constexpr std::uint32_t capture_timeout_ms = 8000;

std::string to_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    return value;
}

std::string trim(const std::string& text) {
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && std::isspace(static_cast<unsigned char>(text[start])) != 0) {
        ++start;
    }
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return text.substr(start, end - start);
}

// Recorre las lineas de un texto sin usar std::istringstream: los streams
// arrastran toda la maquinaria de std::locale, que ocupa cientos de
// kilobytes de flash.
class LineReader {
public:
    explicit LineReader(const std::string& text) : text_(text) {}

    bool next(std::string& line) {
        if (position_ >= text_.size()) {
            return false;
        }
        const std::size_t end = text_.find('\n', position_);
        std::size_t stop = end == std::string::npos ? text_.size() : end;
        if (stop > position_ && text_[stop - 1] == '\r') {
            --stop;
        }
        line = text_.substr(position_, stop - position_);
        position_ = end == std::string::npos ? text_.size() : end + 1;
        return true;
    }

private:
    const std::string& text_;
    std::size_t position_{0};
};

// Separa un texto en palabras separadas por espacios.
std::vector<std::string> split_words(const std::string& text) {
    std::vector<std::string> words;
    std::size_t position = 0;
    while (position < text.size()) {
        while (position < text.size() &&
               std::isspace(static_cast<unsigned char>(text[position])) != 0) {
            ++position;
        }
        const std::size_t start = position;
        while (position < text.size() &&
               std::isspace(static_cast<unsigned char>(text[position])) == 0) {
            ++position;
        }
        if (position > start) {
            words.push_back(text.substr(start, position - start));
        }
    }
    return words;
}

// ---------------------------------------------------------------------------
// MD5 (RFC 1321)
//
// Se implementa aqui porque mbedtls 4.x solo ofrece el modulo MD5 como API
// privada y el hash por PSA no es fiable en este ESP32 (ver AGENTS.md).
// ---------------------------------------------------------------------------

class Md5 {
public:
    Md5() { reset(); }

    void reset() {
        state_[0] = 0x67452301U;
        state_[1] = 0xefcdab89U;
        state_[2] = 0x98badcfeU;
        state_[3] = 0x10325476U;
        length_ = 0;
        buffered_ = 0;
    }

    void update(const char* data, std::size_t size) {
        length_ += static_cast<std::uint64_t>(size) * 8U;
        while (size > 0) {
            const std::size_t room = 64U - buffered_;
            const std::size_t chunk = std::min(room, size);
            std::memcpy(buffer_ + buffered_, data, chunk);
            buffered_ += chunk;
            data += chunk;
            size -= chunk;
            if (buffered_ == 64U) {
                transform(buffer_);
                buffered_ = 0;
            }
        }
    }

    void finish(unsigned char digest[16]) {
        const std::uint64_t bits = length_;
        static const unsigned char padding[64] = {0x80};
        const std::size_t pad_size = (buffered_ < 56U) ? (56U - buffered_) : (120U - buffered_);
        update(reinterpret_cast<const char*>(padding), pad_size);
        unsigned char tail[8];
        for (int index = 0; index < 8; ++index) {
            tail[index] = static_cast<unsigned char>((bits >> (8 * index)) & 0xffU);
        }
        update(reinterpret_cast<const char*>(tail), sizeof(tail));
        for (int index = 0; index < 4; ++index) {
            digest[index * 4] = static_cast<unsigned char>(state_[index] & 0xffU);
            digest[index * 4 + 1] = static_cast<unsigned char>((state_[index] >> 8) & 0xffU);
            digest[index * 4 + 2] = static_cast<unsigned char>((state_[index] >> 16) & 0xffU);
            digest[index * 4 + 3] = static_cast<unsigned char>((state_[index] >> 24) & 0xffU);
        }
    }

private:
    static std::uint32_t rotate_left(std::uint32_t value, int count) {
        return (value << count) | (value >> (32 - count));
    }

    void transform(const unsigned char block[64]) {
        static const std::uint32_t k[64] = {
            0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU, 0xf57c0fafU, 0x4787c62aU,
            0xa8304613U, 0xfd469501U, 0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
            0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U, 0xf61e2562U, 0xc040b340U,
            0x265e5a51U, 0xe9b6c7aaU, 0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
            0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU, 0xa9e3e905U, 0xfcefa3f8U,
            0x676f02d9U, 0x8d2a4c8aU, 0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
            0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U, 0x289b7ec6U, 0xeaa127faU,
            0xd4ef3085U, 0x04881d05U, 0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
            0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U, 0x655b59c3U, 0x8f0ccc92U,
            0xffeff47dU, 0x85845dd1U, 0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
            0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U};
        static const int shifts[64] = {
            7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
            5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
            4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
            6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};

        std::uint32_t words[16];
        for (int index = 0; index < 16; ++index) {
            words[index] = static_cast<std::uint32_t>(block[index * 4]) |
                           (static_cast<std::uint32_t>(block[index * 4 + 1]) << 8) |
                           (static_cast<std::uint32_t>(block[index * 4 + 2]) << 16) |
                           (static_cast<std::uint32_t>(block[index * 4 + 3]) << 24);
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        for (int index = 0; index < 64; ++index) {
            std::uint32_t function = 0;
            int word = 0;
            if (index < 16) {
                function = (b & c) | (~b & d);
                word = index;
            } else if (index < 32) {
                function = (d & b) | (~d & c);
                word = (5 * index + 1) % 16;
            } else if (index < 48) {
                function = b ^ c ^ d;
                word = (3 * index + 5) % 16;
            } else {
                function = c ^ (b | ~d);
                word = (7 * index) % 16;
            }
            const std::uint32_t previous = d;
            d = c;
            c = b;
            b = b + rotate_left(a + function + k[index] + words[word], shifts[index]);
            a = previous;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
    }

    std::uint32_t state_[4]{};
    std::uint64_t length_{0};
    unsigned char buffer_[64]{};
    std::size_t buffered_{0};
};

std::string md5_hex(const std::string& data) {
    Md5 context;
    context.update(data.data(), data.size());
    unsigned char digest[16];
    context.finish(digest);
    static const char* digits = "0123456789abcdef";
    std::string result;
    result.reserve(32);
    for (const unsigned char byte : digest) {
        result.push_back(digits[(byte >> 4) & 0x0fU]);
        result.push_back(digits[byte & 0x0fU]);
    }
    return result;
}

std::string base64_encode(const std::string& data) {
    if (data.empty()) {
        return {};
    }
    std::size_t output_size = 0;
    if (mbedtls_base64_encode(nullptr, 0, &output_size,
                              reinterpret_cast<const unsigned char*>(data.data()),
                              data.size()) != 0) {
        return {};
    }
    std::string encoded(output_size, '\0');
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(encoded.data()), encoded.size(),
                              &output_size,
                              reinterpret_cast<const unsigned char*>(data.data()),
                              data.size()) != 0) {
        return {};
    }
    encoded.resize(output_size);
    return encoded;
}

// Decodifica un texto en base64 (los conjuntos de parametros del SDP).
bool base64_decode(const std::string& encoded, std::string& decoded) {
    decoded.clear();
    if (encoded.empty()) {
        return true;
    }
    std::size_t capacity = (encoded.size() / 4) * 3 + 3;
    std::string result(capacity, '\0');
    std::size_t length = 0;
    if (mbedtls_base64_decode(reinterpret_cast<unsigned char*>(result.data()), result.size(),
                              &length,
                              reinterpret_cast<const unsigned char*>(encoded.data()),
                              encoded.size()) != 0) {
        return false;
    }
    result.resize(length);
    decoded = std::move(result);
    return true;
}

std::string random_hex(std::size_t bytes) {
    static const char* digits = "0123456789abcdef";
    std::string result;
    result.reserve(bytes * 2);
    for (std::size_t index = 0; index < bytes; ++index) {
        const std::uint8_t value = static_cast<std::uint8_t>(esp_random());
        result.push_back(digits[(value >> 4) & 0x0fU]);
        result.push_back(digits[value & 0x0fU]);
    }
    return result;
}

// ---------------------------------------------------------------------------
// XML
// ---------------------------------------------------------------------------

// Extrae el contenido de los elementos cuyo nombre local coincide. Se usa
// con las respuestas de WS-Discovery, que no tienen un esquema fijo.
std::vector<std::string> extract_elements(const std::string& xml, const std::string& local_name) {
    std::vector<std::string> values;
    const std::string wanted = to_lower(local_name);
    std::size_t position = 0;
    while (position < xml.size()) {
        const std::size_t open = xml.find('<', position);
        if (open == std::string::npos) {
            break;
        }
        if (xml.compare(open, 4, "<!--") == 0) {
            const std::size_t close = xml.find("-->", open);
            position = close == std::string::npos ? xml.size() : close + 3;
            continue;
        }
        if (open + 1 < xml.size() && (xml[open + 1] == '?' || xml[open + 1] == '!')) {
            const std::size_t close = xml.find('>', open);
            position = close == std::string::npos ? xml.size() : close + 1;
            continue;
        }

        std::size_t name_end = open + 1;
        while (name_end < xml.size() && std::isspace(static_cast<unsigned char>(xml[name_end])) == 0 &&
               xml[name_end] != '>' && xml[name_end] != '/') {
            ++name_end;
        }
        std::string name = xml.substr(open + 1, name_end - open - 1);
        const std::size_t colon = name.rfind(':');
        if (colon != std::string::npos) {
            name = name.substr(colon + 1);
        }
        if (to_lower(name) != wanted) {
            position = name_end;
            continue;
        }

        const std::size_t tag_end = xml.find('>', name_end);
        if (tag_end == std::string::npos) {
            break;
        }
        if (xml[tag_end - 1] == '/') {
            values.emplace_back();
            position = tag_end + 1;
            continue;
        }

        const std::size_t content_start = tag_end + 1;
        std::size_t content_end = std::string::npos;
        std::size_t search = content_start;
        while (search < xml.size()) {
            const std::size_t close = xml.find("</", search);
            if (close == std::string::npos) {
                break;
            }
            std::size_t close_name_end = close + 2;
            while (close_name_end < xml.size() &&
                   std::isspace(static_cast<unsigned char>(xml[close_name_end])) == 0 &&
                   xml[close_name_end] != '>') {
                ++close_name_end;
            }
            std::string close_name = xml.substr(close + 2, close_name_end - close - 2);
            const std::size_t close_colon = close_name.rfind(':');
            if (close_colon != std::string::npos) {
                close_name = close_name.substr(close_colon + 1);
            }
            if (to_lower(close_name) == wanted) {
                content_end = close;
                position = xml.find('>', close_name_end);
                position = position == std::string::npos ? xml.size() : position + 1;
                break;
            }
            search = close + 2;
        }
        if (content_end == std::string::npos) {
            break;
        }
        values.push_back(trim(xml.substr(content_start, content_end - content_start)));
    }
    return values;
}

// Host (o direccion IP) de una URL http/https.
std::string host_of(const std::string& url) {
    const std::size_t scheme = url.find("://");
    if (scheme == std::string::npos) {
        return {};
    }
    std::size_t start = scheme + 3;
    const std::size_t slash = url.find('/', start);
    std::string authority = slash == std::string::npos ? url.substr(start)
                                                       : url.substr(start, slash - start);
    const std::size_t at = authority.rfind('@');
    if (at != std::string::npos) {
        authority = authority.substr(at + 1);
    }
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(']') == std::string::npos) {
        authority = authority.substr(0, colon);
    }
    return authority;
}

void add_probe_match(const std::string& xml, std::vector<OnvifDevice>& devices) {
    const std::vector<std::string> xaddrs = extract_elements(xml, "XAddrs");
    if (xaddrs.empty()) {
        ESP_LOGD(tag, "WS-Discovery datagram without XAddrs (%u bytes)",
                 static_cast<unsigned>(xml.size()));
        return;
    }
    std::string scopes;
    for (const std::string& scope : extract_elements(xml, "Scopes")) {
        scopes += scope;
        scopes.push_back(' ');
    }

    for (const std::string& value : xaddrs) {
        for (const std::string& url : split_words(value)) {
            const std::string lowered = to_lower(url);
            if (lowered.rfind("http://", 0) != 0 && lowered.rfind("https://", 0) != 0) {
                continue;
            }
            bool known = false;
            for (const OnvifDevice& device : devices) {
                if (device.xaddrs == url) {
                    known = true;
                    break;
                }
            }
            if (known || devices.size() >= maximum_devices) {
                continue;
            }
            OnvifDevice device;
            device.xaddrs = url;
            device.address = host_of(url);
            device.scopes = trim(scopes);
            ESP_LOGD(tag, "WS-Discovery device %s", device.address.c_str());
            devices.push_back(std::move(device));
        }
    }
}

// ---------------------------------------------------------------------------
// RTSP
// ---------------------------------------------------------------------------

struct RtspTarget {
    std::string host;
    std::uint16_t port{554};
    std::string path{"/"};
};

bool parse_rtsp_url(const std::string& url, RtspTarget& target) {
    const std::string lowered = to_lower(url);
    if (lowered.rfind("rtsp://", 0) != 0) {
        return false;
    }
    std::string remainder = url.substr(7);
    const std::size_t slash = remainder.find('/');
    std::string authority = slash == std::string::npos ? remainder : remainder.substr(0, slash);
    target.path = slash == std::string::npos ? "/" : remainder.substr(slash);
    if (target.path.empty()) {
        target.path = "/";
    }

    const std::size_t at = authority.rfind('@');
    if (at != std::string::npos) {
        authority = authority.substr(at + 1);
    }
    if (authority.empty()) {
        return false;
    }
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(']') == std::string::npos) {
        const std::string port_text = authority.substr(colon + 1);
        if (!port_text.empty() && port_text.find_first_not_of("0123456789") == std::string::npos) {
            const long value = std::strtol(port_text.c_str(), nullptr, 10);
            if (value > 0 && value < 65536) {
                target.port = static_cast<std::uint16_t>(value);
            }
        }
        authority = authority.substr(0, colon);
    }
    if (authority.size() >= 2 && authority.front() == '[' && authority.back() == ']') {
        authority = authority.substr(1, authority.size() - 2);
    }
    if (authority.empty()) {
        return false;
    }
    target.host = authority;
    return true;
}

int connect_socket(const std::string& host, std::uint16_t port, std::uint32_t timeout_ms) {
    char service[8];
    std::snprintf(service, sizeof(service), "%u", static_cast<unsigned>(port));
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* addresses = nullptr;
    if (getaddrinfo(host.c_str(), service, &hints, &addresses) != 0) {
        return -1;
    }

    int connected = -1;
    for (addrinfo* address = addresses; address != nullptr; address = address->ai_next) {
        const int fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (fd < 0) {
            continue;
        }
        const int flags = fcntl(fd, F_GETFL, 0);
        if (flags < 0) {
            close(fd);
            continue;
        }
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int result = connect(fd, address->ai_addr, address->ai_addrlen);
        if (result < 0 && errno == EINPROGRESS) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(fd, &writable);
            timeval timeout{};
            timeout.tv_sec = static_cast<long>(timeout_ms / 1000U);
            timeout.tv_usec = static_cast<long>((timeout_ms % 1000U) * 1000U);
            if (select(fd + 1, nullptr, &writable, nullptr, &timeout) > 0) {
                int error = 0;
                socklen_t error_size = sizeof(error);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_size) == 0 && error == 0) {
                    result = 0;
                } else {
                    errno = error;
                }
            }
        }
        if (result == 0) {
            fcntl(fd, F_SETFL, flags);
            connected = fd;
            break;
        }
        close(fd);
    }
    freeaddrinfo(addresses);
    return connected;
}

int rtsp_status(const std::string& response) {
    // Primera linea: "RTSP/1.0 200 OK".
    const std::size_t end = response.find("\r\n");
    const std::string line = response.substr(0, end == std::string::npos ? response.size() : end);
    const std::size_t space = line.find(' ');
    if (space == std::string::npos) {
        return 0;
    }
    return std::atoi(line.c_str() + space + 1);
}

std::string header_value(const std::string& response, const char* name) {
    const std::size_t end = response.find("\r\n\r\n");
    const std::string headers = response.substr(0, end == std::string::npos ? response.size() : end);
    LineReader reader(headers);
    std::string line;
    bool first = true;
    while (reader.next(line)) {
        if (first) {
            first = false;
            continue;
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        if (to_lower(line.substr(0, colon)) == to_lower(name)) {
            return trim(line.substr(colon + 1));
        }
    }
    return {};
}

// Valor de un parametro del desafio Digest ("realm", "nonce", "qop"...).
bool challenge_parameter(const std::string& header, const std::string& name, std::string& value) {
    const std::string lowered = to_lower(header);
    const std::string key = to_lower(name) + "=";
    std::size_t position = lowered.find(key);
    while (position != std::string::npos) {
        const bool boundary = position == 0 || header[position - 1] == ',' ||
                              std::isspace(static_cast<unsigned char>(header[position - 1])) != 0;
        if (boundary) {
            std::size_t start = position + key.size();
            while (start < header.size() &&
                   std::isspace(static_cast<unsigned char>(header[start])) != 0) {
                ++start;
            }
            if (start < header.size() && header[start] == '"') {
                const std::size_t end = header.find('"', start + 1);
                if (end != std::string::npos) {
                    value = header.substr(start + 1, end - start - 1);
                    return true;
                }
            } else {
                const std::size_t end = header.find_first_of(",;", start);
                value = trim(header.substr(start, end - start));
                return true;
            }
        }
        position = lowered.find(key, position + 1);
    }
    return false;
}

std::string build_authorization(const std::string& challenge, const std::string& user,
                                const std::string& password, const std::string& method,
                                const std::string& uri) {
    if (to_lower(challenge).rfind("basic", 0) == 0) {
        return "Basic " + base64_encode(user + ":" + password);
    }

    std::string realm;
    std::string nonce;
    std::string qop;
    std::string opaque;
    challenge_parameter(challenge, "realm", realm);
    challenge_parameter(challenge, "nonce", nonce);
    challenge_parameter(challenge, "qop", qop);
    challenge_parameter(challenge, "opaque", opaque);
    if (nonce.empty()) {
        return {};
    }

    const std::string ha1 = md5_hex(user + ":" + realm + ":" + password);
    const std::string ha2 = md5_hex(method + ":" + uri);
    std::string response;
    std::string extra;
    if (!qop.empty()) {
        const std::string cnonce = random_hex(8);
        response = md5_hex(ha1 + ":" + nonce + ":00000001:" + cnonce + ":" + qop + ":" + ha2);
        extra = ", qop=" + qop + ", nc=00000001, cnonce=\"" + cnonce + "\"";
    } else {
        response = md5_hex(ha1 + ":" + nonce + ":" + ha2);
    }

    std::string header = "Digest username=\"" + user + "\", realm=\"" + realm + "\", nonce=\"" +
                         nonce + "\", uri=\"" + uri + "\", response=\"" + response + "\"";
    if (!opaque.empty()) {
        header += ", opaque=\"" + opaque + "\"";
    }
    header += extra;
    return header;
}

bool send_and_receive(int fd, const std::string& request, std::string& response) {
    response.clear();
    std::size_t sent = 0;
    while (sent < request.size()) {
        const ssize_t written = send(fd, request.data() + sent, request.size() - sent, 0);
        if (written <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(written);
    }

    char chunk[512];
    std::size_t header_end = std::string::npos;
    while (true) {
        header_end = response.find("\r\n\r\n");
        if (header_end != std::string::npos) {
            break;
        }
        const ssize_t received = recv(fd, chunk, sizeof(chunk), 0);
        if (received <= 0) {
            return false;
        }
        response.append(chunk, static_cast<std::size_t>(received));
        if (response.size() > maximum_rtsp_response) {
            return false;
        }
    }

    // Cuerpo segun Content-Length.
    const std::string length_text = header_value(response, "Content-Length");
    const std::size_t content_length =
        length_text.empty() ? 0U : static_cast<std::size_t>(std::strtoul(length_text.c_str(), nullptr, 10));
    const std::size_t body_start = header_end + 4;
    while (content_length > 0 && response.size() - body_start < content_length) {
        const ssize_t received = recv(fd, chunk, sizeof(chunk), 0);
        if (received <= 0) {
            break;
        }
        response.append(chunk, static_cast<std::size_t>(received));
        if (response.size() > maximum_rtsp_response) {
            break;
        }
    }
    return true;
}

std::string response_body(const std::string& response) {
    const std::size_t end = response.find("\r\n\r\n");
    if (end == std::string::npos) {
        return {};
    }
    return response.substr(end + 4);
}

// ---------------------------------------------------------------------------
// Captura de un fotograma
// ---------------------------------------------------------------------------

// Lee del socket RTSP sin perder datos: despues de PLAY el servidor
// intercala las tramas RTP con las respuestas, asi que no se puede leer el
// socket a trozos como se hace con una peticion HTTP.
//
// El buffer es de capacidad fija y se reserva de una vez al empezar. Antes
// era un std::string que crecia: al terminar de capturar el IDR el heap
// quedaba agotado y el crecimiento por duplicacion abortaba el proceso
// (ESP-IDF compila sin excepciones) al leer la respuesta del TEARDOWN.
class SocketReader {
public:
    explicit SocketReader(int fd) : fd_(fd) {}
    ~SocketReader() { heap_caps_free(buffer_); }
    SocketReader(const SocketReader&) = delete;
    SocketReader& operator=(const SocketReader&) = delete;

    // Reserva el buffer. Devuelve false si no hay memoria: la captura se
    // abandona con un error en vez de arriesgar un abort.
    bool begin(std::size_t capacity = maximum_rtsp_response) {
        buffer_ = static_cast<char*>(heap_caps_malloc(capacity, MALLOC_CAP_8BIT));
        capacity_ = buffer_ != nullptr ? capacity : 0;
        return buffer_ != nullptr;
    }

    // Fija el tiempo maximo que se espera a leer del socket.
    void set_deadline(std::uint32_t timeout_ms) {
        deadline_us_ = esp_timer_get_time() + static_cast<std::int64_t>(timeout_ms) * 1000;
    }

    // Descarta lo que quede sin leer (restos del stream tras el fotograma).
    void reset() {
        position_ = 0;
        end_ = 0;
    }

    // Lee una linea terminada en "\r\n".
    bool read_line(std::string& line) {
        while (true) {
            const char* begin = buffer_ + position_;
            const char* finish = buffer_ + end_;
            for (const char* cursor = begin; cursor + 1 < finish; ++cursor) {
                if (cursor[0] == '\r' && cursor[1] == '\n') {
                    line.assign(begin, static_cast<std::size_t>(cursor - begin));
                    position_ = static_cast<std::size_t>(cursor - buffer_) + 2;
                    return true;
                }
            }
            if (available() > maximum_rtsp_response) {
                return false;
            }
            if (!fill()) {
                return false;
            }
        }
    }

    // Lee un numero exacto de bytes.
    bool read_bytes(std::size_t size, std::string& data) {
        if (size > capacity_) {
            return false;
        }
        while (available() < size) {
            if (!fill()) {
                return false;
            }
        }
        data.assign(buffer_ + position_, size);
        position_ += size;
        return true;
    }

    // Prepara `size` bytes contiguos sin copiarlos. El puntero solo vale hasta
    // la siguiente lectura (fill() puede mover el contenido). Devuelve nullptr
    // si no llegan a tiempo.
    const char* take(std::size_t size) {
        if (size > capacity_) {
            return nullptr;
        }
        while (available() < size) {
            if (!fill()) {
                return nullptr;
            }
        }
        const char* data = buffer_ + position_;
        position_ += size;
        return data;
    }

    // Lee un byte sin reservar memoria: la captura H.264 pasa por aqui
    // decenas de miles de veces y cada "std::string" seria una asignacion en
    // el heap.
    bool read_byte(char& value) {
        while (available() < 1) {
            if (!fill()) {
                return false;
            }
        }
        value = buffer_[position_++];
        return true;
    }

    int fd() const { return fd_; }

private:
    std::size_t available() const { return end_ - position_; }

    bool fill() {
        // Lo ya consumido se descarta: el buffer no crece.
        if (position_ > 0) {
            if (end_ > position_) {
                std::memmove(buffer_, buffer_ + position_, end_ - position_);
            }
            end_ -= position_;
            position_ = 0;
        }
        if (end_ == capacity_) {
            ESP_LOGW(tag, "The RTSP buffer is full (%u bytes)",
                     static_cast<unsigned>(capacity_));
            return false;
        }

        std::uint32_t wait_ms = 1000;
        if (deadline_us_ > 0) {
            const std::int64_t remaining = deadline_us_ - esp_timer_get_time();
            if (remaining <= 0) {
                return false;
            }
            wait_ms = static_cast<std::uint32_t>(remaining / 1000) + 1;
        }

        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(fd_, &readable);
        timeval timeout{};
        timeout.tv_sec = static_cast<long>(wait_ms / 1000U);
        timeout.tv_usec = static_cast<long>((wait_ms % 1000U) * 1000U);
        const int ready = select(fd_ + 1, &readable, nullptr, nullptr, &timeout);
        if (ready == 0) {
            ESP_LOGW(tag, "The RTSP socket stopped delivering data");
            return false;
        }
        if (ready < 0) {
            ESP_LOGW(tag, "The RTSP socket failed to wait (%d)", errno);
            return false;
        }

        const ssize_t received = recv(fd_, buffer_ + end_, capacity_ - end_, 0);
        if (received <= 0) {
            ESP_LOGW(tag, "The RTSP connection closed (%d)", errno);
            return false;
        }
        end_ += static_cast<std::size_t>(received);
        return true;
    }

    int fd_;
    char* buffer_{nullptr};
    std::size_t capacity_{0};
    std::size_t position_{0};
    std::size_t end_{0};
    std::int64_t deadline_us_{0};
};

// Lee una respuesta RTSP completa (cabeceras y cuerpo segun Content-Length).
bool read_rtsp_response(SocketReader& reader, std::string& response);

// Ruta de la peticion: es lo que se manda en el parametro "uri" del Digest.
std::string request_path(const std::string& url) {
    const std::size_t scheme = url.find("://");
    if (scheme == std::string::npos) {
        return url;
    }
    const std::size_t slash = url.find('/', scheme + 3);
    if (slash == std::string::npos) {
        return "/";
    }
    return url.substr(slash);
}

// Envia una peticion RTSP y lee la respuesta. Si el servidor pide
// credenciales, la repite con la cabecera de autorizacion (basica o digest).
bool rtsp_exchange(SocketReader& reader, const std::string& method, const std::string& url,
                   const std::string& user, const std::string& password,
                   const std::string& extra_headers, std::string& response, int& status,
                   int& cseq) {
    std::string authorization;
    // Algunos servidores calculan el Digest con la ruta y otros con la URL
    // completa: se prueban las dos formas.
    std::string authorization_uri = request_path(url);

    for (int attempt = 0; attempt < 3; ++attempt) {
        std::string request = method + " " + url + " RTSP/1.0\r\n";
        request += "CSeq: " + std::to_string(cseq++) + "\r\n";
        request += "User-Agent: ESP32Admin/1.0\r\n";
        if (!authorization.empty()) {
            request += "Authorization: " + authorization + "\r\n";
        }
        request += extra_headers;
        request += "\r\n";

        std::size_t sent = 0;
        while (sent < request.size()) {
            const ssize_t written =
                send(reader.fd(), request.data() + sent, request.size() - sent, 0);
            if (written <= 0) {
                return false;
            }
            sent += static_cast<std::size_t>(written);
        }

        if (!read_rtsp_response(reader, response)) {
            return false;
        }
        status = rtsp_status(response);
        if (status != 401) {
            return true;
        }
        if (user.empty()) {
            return true;
        }
        const std::string challenge = header_value(response, "WWW-Authenticate");
        authorization = build_authorization(challenge, user, password, method, authorization_uri);
        if (authorization.empty()) {
            return true;
        }
        authorization_uri = url;
    }
    return true;
}

// Lee una respuesta RTSP completa (cabeceras y cuerpo segun Content-Length).
bool read_rtsp_response(SocketReader& reader, std::string& response) {
    response.clear();
    std::string line;
    if (!reader.read_line(line)) {
        return false;
    }
    response = line + "\r\n";

    std::size_t content_length = 0;
    while (true) {
        if (!reader.read_line(line)) {
            return false;
        }
        if (line.empty()) {
            break;
        }
        response += line + "\r\n";
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        if (to_lower(trim(line.substr(0, colon))) == "content-length") {
            content_length = static_cast<std::size_t>(
                std::strtoul(trim(line.substr(colon + 1)).c_str(), nullptr, 10));
        }
    }
    response += "\r\n";

    if (content_length > 0) {
        std::string body;
        if (!reader.read_bytes(content_length, body)) {
            return false;
        }
        response += body;
    }
    return true;
}

// Resuelve la URL de control de un track. Un control relativo ("track1") se
// resuelve como manda el RFC 2326: se quita el ultimo segmento de la ruta
// del URL base y se pega el control. Un control absoluto se usa tal cual.
std::string resolve_control_url(const std::string& base, const std::string& control) {
    if (control.empty()) {
        return {};
    }
    if (control == "*") {
        return base;
    }
    if (control.find("rtsp://") == 0 || control.find("rtsps://") == 0) {
        return control;
    }
    if (control.front() == '/') {
        const std::size_t scheme = base.find("://");
        if (scheme == std::string::npos) {
            return control;
        }
        const std::size_t host_end = base.find('/', scheme + 3);
        if (host_end == std::string::npos) {
            return base + control;
        }
        return base.substr(0, host_end) + control;
    }
    const std::size_t scheme = base.find("://");
    const std::size_t slash = base.find_last_of('/');
    if (scheme == std::string::npos || slash == std::string::npos || slash < scheme + 3) {
        return control;
    }
    return base.substr(0, slash + 1) + control;
}

// Valor de un parametro de la linea "a=fmtp" del SDP.
std::string fmtp_parameter(const std::string& parameters, const char* name) {
    const std::string key = std::string(name) + "=";
    std::size_t position = parameters.find(key);
    while (position != std::string::npos) {
        const bool boundary =
            position == 0 || parameters[position - 1] == ';' ||
            std::isspace(static_cast<unsigned char>(parameters[position - 1])) != 0;
        if (boundary) {
            std::size_t start = position + key.size();
            std::size_t end = parameters.find(';', start);
            if (end == std::string::npos) {
                end = parameters.size();
            }
            return trim(parameters.substr(start, end - start));
        }
        position = parameters.find(key, position + 1);
    }
    return {};
}

// El "profile-level-id" son seis digitos hexadecimales. Hay camaras que
// anuncian un valor invalido ("TeAo"): se descarta.
bool is_valid_profile_level_id(const std::string& value) {
    if (value.size() != 6) {
        return false;
    }
    for (const char character : value) {
        if (std::isxdigit(static_cast<unsigned char>(character)) == 0) {
            return false;
        }
    }
    return true;
}

void parse_sdp(const std::string& sdp, RtspInfo& info) {
    LineReader reader(sdp);
    std::string line;
    std::string payload_type;
    // El SDP describe cada medio en su propia seccion ("m=video", "m=audio"):
    // solo interesan los datos del track de video.
    bool in_video = false;
    while (reader.next(line)) {
        if (line.rfind("m=", 0) == 0) {
            // "m=video <puerto> <protocolo> <tipo de carga>"
            const std::vector<std::string> parts = split_words(line);
            in_video = !parts.empty() && parts[0] == "m=video";
            payload_type.clear();
            if (in_video) {
                if (parts.size() >= 3) {
                    info.transport = parts[2];
                }
                if (parts.size() >= 4) {
                    payload_type = parts[3];
                }
            }
            continue;
        }
        if (line.rfind("a=control:", 0) == 0) {
            // El control de la sesion ("a=control:*") llega antes de cualquier
            // "m=": se ignora. Del track de video se guarda el primero.
            if (in_video && info.control_url.empty()) {
                info.control_url = trim(line.substr(10));
            }
            continue;
        }
        if (!in_video) {
            continue;
        }
        if (line.rfind("a=rtpmap:", 0) == 0) {
            const std::size_t space = line.find(' ');
            if (space == std::string::npos) {
                continue;
            }
            const std::string type = line.substr(9, space - 9);
            if (!payload_type.empty() && type != payload_type) {
                continue;
            }
            const std::string value = line.substr(space + 1);
            const std::size_t slash = value.find('/');
            info.profile = value;
            info.codec = slash == std::string::npos ? value : value.substr(0, slash);
        } else if (line.rfind("a=framesize:", 0) == 0) {
            const std::size_t space = line.find(' ');
            if (space == std::string::npos) {
                continue;
            }
            const std::string type = line.substr(12, space - 12);
            if (!payload_type.empty() && type != payload_type) {
                continue;
            }
            const std::string size = line.substr(space + 1);
            const std::size_t cross = size.find('x');
            if (cross != std::string::npos) {
                info.width = static_cast<std::uint16_t>(std::atoi(size.substr(0, cross).c_str()));
                info.height = static_cast<std::uint16_t>(std::atoi(size.substr(cross + 1).c_str()));
            }
        } else if (line.rfind("a=framerate:", 0) == 0) {
            info.framerate = std::strtof(line.c_str() + 12, nullptr);
        } else if (line.rfind("a=fmtp:", 0) == 0) {
            const std::size_t space = line.find(' ');
            if (space == std::string::npos) {
                continue;
            }
            const std::string type = line.substr(7, space - 7);
            if (!payload_type.empty() && type != payload_type) {
                continue;
            }
            const std::string parameters = line.substr(space + 1);
            const std::string level_id = fmtp_parameter(parameters, "profile-level-id");
            if (is_valid_profile_level_id(level_id)) {
                info.profile_level_id = level_id;
            }
            const std::string sets = fmtp_parameter(parameters, "sprop-parameter-sets");
            if (!sets.empty()) {
                info.parameter_sets = sets;
            }
        }
    }
}

const char* discovery_probe_message() {
    static char message[1024];
    static bool initialized = false;
    if (!initialized) {
        std::snprintf(
            message, sizeof(message),
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<e:Envelope xmlns:e=\"http://www.w3.org/2003/05/soap-envelope\""
            " xmlns:w=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\""
            " xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\""
            " xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\">"
            "<e:Header>"
            "<w:MessageID>uuid:%s</w:MessageID>"
            "<w:To e:mustUnderstand=\"1\">urn:schemas-xmlsoap-org:ws:2005:04:discovery</w:To>"
            "<w:Action e:mustUnderstand=\"1\">"
            "http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</w:Action>"
            "</e:Header>"
            "<e:Body><d:Probe><d:Types>dn:NetworkVideoTransmitter</d:Types></d:Probe></e:Body>"
            "</e:Envelope>",
            random_hex(16).c_str());
        initialized = true;
    }
    return message;
}

// URL de control del track de video. El SDP puede dar una URL absoluta, una
// ruta o un nombre relativo ("track1"): se prueban varias formas porque cada
// camara lo resuelve de una manera.
std::vector<std::string> setup_candidates(const std::string& url, const std::string& control) {
    std::vector<std::string> candidates;
    if (control.empty() || control == "*") {
        candidates.push_back(url);
        return candidates;
    }
    if (control.find("rtsp://") == 0 || control.find("rtsps://") == 0) {
        candidates.push_back(control);
        return candidates;
    }

    // La URL consultada ya puede apuntar al track (".../live/ch00_0/track1").
    candidates.push_back(url);

    // El control pegado al final de la URL: algunas camaras lo esperan asi.
    std::string appended = url;
    if (!appended.empty() && appended.back() != '/') {
        appended.push_back('/');
    }
    appended += control;
    if (appended != url) {
        candidates.push_back(appended);
    }

    // El control resuelto como manda el RFC 2326 (pegado al directorio de la
    // URL): es la forma que usan la mayoria de las camaras.
    const std::string resolved = resolve_control_url(url, control);
    if (!resolved.empty() && resolved != url &&
        std::find(candidates.begin(), candidates.end(), resolved) == candidates.end()) {
        candidates.push_back(resolved);
    }
    return candidates;
}

// Observa un stream Annex-B mientras se escribe y avisa cuando empieza un
// NAL de tipo IDR (el fotograma clave).
class NalTracker {
public:
    // Procesa los datos escritos. Devuelve true si con estos datos empieza
    // un fotograma clave.
    bool feed(const char* data, std::size_t size) {
        bool started = false;
        for (std::size_t index = 0; index < size; ++index) {
            const std::uint8_t byte = static_cast<std::uint8_t>(data[index]);
            if (byte == 0x00) {
                ++zeros_;
                continue;
            }
            if (byte == 0x01 && zeros_ >= 2) {
                // Codigo de inicio de un NAL: el siguiente byte es su
                // cabecera.
                expecting_header_ = true;
                zeros_ = 0;
                continue;
            }
            if (expecting_header_) {
                expecting_header_ = false;
                if ((byte & 0x1FU) == 5U) {
                    idr_ = true;
                    started = true;
                }
            }
            zeros_ = 0;
        }
        return started;
    }

    bool idr_started() const { return idr_; }

private:
    int zeros_{0};
    bool expecting_header_{false};
    bool idr_{false};
};

}  // namespace

esp_err_t CameraService::discover(std::vector<OnvifDevice>& devices, std::uint32_t timeout_ms) {
    devices.clear();
    if (timeout_ms == 0) {
        timeout_ms = 2500;
    }
    if (timeout_ms > maximum_discovery_timeout_ms) {
        timeout_ms = maximum_discovery_timeout_ms;
    }

    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        ESP_LOGW(tag, "Unable to open the discovery socket: %d", errno);
        return ESP_FAIL;
    }

    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(discovery_port);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        ESP_LOGW(tag, "Unable to bind the discovery socket: %d", errno);
        close(fd);
        return ESP_FAIL;
    }

    ip_mreq membership{};
    membership.imr_multiaddr.s_addr = inet_addr(discovery_group);
    membership.imr_interface.s_addr = htonl(INADDR_ANY);
    setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership));

    // La sonda tambien se envia a la direccion de difusion: hay camaras que
    // ignoran los avisos multicast y solo contestan a la difusion.
    int broadcast = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));

    unsigned char ttl = 2;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    unsigned char loop = 0;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    timeval receive_timeout{};
    receive_timeout.tv_sec = 0;
    receive_timeout.tv_usec = 400000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &receive_timeout, sizeof(receive_timeout));

    sockaddr_in group{};
    group.sin_family = AF_INET;
    group.sin_port = htons(discovery_port);
    group.sin_addr.s_addr = inet_addr(discovery_group);

    sockaddr_in diffusion{};
    diffusion.sin_family = AF_INET;
    diffusion.sin_port = htons(discovery_port);
    diffusion.sin_addr.s_addr = htonl(INADDR_BROADCAST);

    const char* message = discovery_probe_message();
    // La sonda se envia al grupo multicast (como manda ONVIF) y a la direccion
    // de difusion: hay camaras que contestan a una y callan a la otra. Se
    // repite un par de veces porque alguna se calla si se pierde la trama.
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (sendto(fd, message, std::strlen(message), 0,
                   reinterpret_cast<sockaddr*>(&group), sizeof(group)) < 0) {
            ESP_LOGW(tag, "Unable to send the discovery probe: %d", errno);
        }
        if (sendto(fd, message, std::strlen(message), 0,
                   reinterpret_cast<sockaddr*>(&diffusion), sizeof(diffusion)) < 0) {
            ESP_LOGW(tag, "Unable to send the broadcast discovery probe: %d", errno);
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    const std::int64_t deadline = esp_timer_get_time() + static_cast<std::int64_t>(timeout_ms) * 1000;
    char buffer[maximum_datagram];
    while (esp_timer_get_time() < deadline) {
        sockaddr_in peer{};
        socklen_t peer_length = sizeof(peer);
        const ssize_t received =
            recvfrom(fd, buffer, sizeof(buffer) - 1, 0,
                     reinterpret_cast<sockaddr*>(&peer), &peer_length);
        if (received <= 0) {
            continue;
        }
        buffer[received] = '\0';
        char source[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &peer.sin_addr, source, sizeof(source));
        ESP_LOGD(tag, "WS-Discovery datagram from %s (%d bytes)", source,
                 static_cast<int>(received));
        add_probe_match(std::string(buffer, static_cast<std::size_t>(received)), devices);
    }
    close(fd);

    ESP_LOGI(tag, "WS-Discovery found %u devices", static_cast<unsigned>(devices.size()));
    return devices.empty() ? ESP_ERR_NOT_FOUND : ESP_OK;
}

esp_err_t CameraService::probe_rtsp(const std::string& url, const std::string& user,
                                    const std::string& password, RtspInfo& info) {
    info = RtspInfo{};
    RtspTarget target;
    if (!parse_rtsp_url(url, target)) {
        return ESP_ERR_INVALID_ARG;
    }
    info.url = url;

    const int fd = connect_socket(target.host, target.port, rtsp_timeout_ms);
    if (fd < 0) {
        ESP_LOGW(tag, "Unable to connect to %s:%u", target.host.c_str(),
                 static_cast<unsigned>(target.port));
        return ESP_ERR_TIMEOUT;
    }

    timeval timeout{};
    timeout.tv_sec = static_cast<long>(rtsp_timeout_ms / 1000U);
    timeout.tv_usec = static_cast<long>((rtsp_timeout_ms % 1000U) * 1000U);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    // OPTIONS: informa de los metodos que admite el servidor.
    std::string response;
    std::string request = "OPTIONS " + url + " RTSP/1.0\r\nCSeq: 1\r\nUser-Agent: ESP32Admin/1.0\r\n\r\n";
    if (!send_and_receive(fd, request, response)) {
        close(fd);
        return ESP_ERR_TIMEOUT;
    }
    int status = rtsp_status(response);
    if (status == 401 && !user.empty()) {
        const std::string challenge = header_value(response, "WWW-Authenticate");
        const std::string authorization =
            build_authorization(challenge, user, password, "OPTIONS", target.path);
        if (!authorization.empty()) {
            request = "OPTIONS " + url + " RTSP/1.0\r\nCSeq: 2\r\nUser-Agent: ESP32Admin/1.0\r\n"
                     "Authorization: " + authorization + "\r\n\r\n";
            if (send_and_receive(fd, request, response)) {
                status = rtsp_status(response);
            }
        }
    }
    if (status < 200 || status >= 300) {
        ESP_LOGW(tag, "RTSP OPTIONS to %s returned %d", url.c_str(), status);
        close(fd);
        return ESP_FAIL;
    }
    info.public_methods = header_value(response, "Public");
    info.server = header_value(response, "Server");

    // DESCRIBE: devuelve el SDP con los parametros del stream.
    std::string authorization;
    for (int attempt = 0; attempt < 3; ++attempt) {
        request = "DESCRIBE " + url + " RTSP/1.0\r\nCSeq: " + std::to_string(2 + attempt) +
                  "\r\nAccept: application/sdp\r\nUser-Agent: ESP32Admin/1.0\r\n";
        if (!authorization.empty()) {
            request += "Authorization: " + authorization + "\r\n";
        }
        request += "\r\n";
        if (!send_and_receive(fd, request, response)) {
            close(fd);
            return ESP_ERR_TIMEOUT;
        }
        status = rtsp_status(response);
        if (status != 401) {
            break;
        }
        if (user.empty()) {
            ESP_LOGW(tag, "RTSP server asks for credentials");
            close(fd);
            return ESP_FAIL;
        }
        const std::string challenge = header_value(response, "WWW-Authenticate");
        authorization = build_authorization(challenge, user, password, "DESCRIBE", target.path);
        if (authorization.empty()) {
            close(fd);
            return ESP_FAIL;
        }
    }
    close(fd);

    if (status < 200 || status >= 300) {
        ESP_LOGW(tag, "RTSP DESCRIBE to %s returned %d", url.c_str(), status);
        return ESP_FAIL;
    }

    const std::string sdp = response_body(response);
    if (sdp.empty()) {
        return ESP_FAIL;
    }
    parse_sdp(sdp, info);
    info.control_url = resolve_control_url(url, info.control_url);
    if (info.codec.empty()) {
        // Sin rtpmap no se puede saber el codec: el SDP no es de video.
        return ESP_FAIL;
    }
    return ESP_OK;
}

// Abre la sesion RTSP (DESCRIBE, SETUP y PLAY) sobre un socket ya conectado.
// `transport` es la cabecera Transport del SETUP (TCP intercalado o UDP).
// Al volver con ESP_OK el lector queda recibiendo las tramas RTP intercaladas.
esp_err_t open_rtsp_session(const std::string& url, const std::string& user,
                            const std::string& password, SocketReader& reader,
                            const std::string& transport, RtspInfo& info,
                            std::string& session) {
    std::string response;
    int status = 0;
    int cseq = 1;

    // DESCRIBE: el SDP dice el codec, la resolucion y los conjuntos de
    // parametros (SPS y PPS).
    reader.set_deadline(rtsp_timeout_ms);
    if (!rtsp_exchange(reader, "DESCRIBE", url, user, password, "Accept: application/sdp\r\n",
                       response, status, cseq)) {
        return ESP_ERR_TIMEOUT;
    }
    if (status < 200 || status >= 300) {
        ESP_LOGW(tag, "RTSP DESCRIBE to %s returned %d", url.c_str(), status);
        return ESP_FAIL;
    }

    parse_sdp(response_body(response), info);
    if (to_lower(info.codec) != "h264") {
        ESP_LOGW(tag, "The stream %s is not H.264 (%s)", url.c_str(), info.codec.c_str());
        return ESP_ERR_INVALID_ARG;
    }
    // SETUP: se pide el transporte TCP para que las tramas de video lleguen
    // intercaladas en el mismo socket (no hay puertos UDP que abrir). Si el
    // SDP no anuncia control, se usa la URL del stream.
    const std::vector<std::string> candidates = setup_candidates(url, info.control_url);
    std::string setup_url;
    for (const std::string& candidate : candidates) {
        reader.set_deadline(rtsp_timeout_ms);
        if (!rtsp_exchange(reader, "SETUP", candidate, user, password,
                           transport + "\r\n", response, status,
                           cseq)) {
            return ESP_ERR_TIMEOUT;
        }
        if (status < 200 || status >= 300) {
            ESP_LOGD(tag, "RTSP SETUP to %s returned %d", candidate.c_str(), status);
            continue;
        }
        setup_url = candidate;
        session = header_value(response, "Session");
        const std::size_t parameters = session.find(';');
        if (parameters != std::string::npos) {
            session.resize(parameters);
        }
        session = trim(session);
        break;
    }
    if (setup_url.empty() || session.empty()) {
        ESP_LOGW(tag, "RTSP SETUP to %s did not work", url.c_str());
        return ESP_FAIL;
    }

    // PLAY: a partir de aqui llegan las tramas RTP.
    reader.set_deadline(rtsp_timeout_ms);
    if (!rtsp_exchange(reader, "PLAY", url, user, password, "Session: " + session + "\r\n",
                       response, status, cseq)) {
        return ESP_ERR_TIMEOUT;
    }
    if (status < 200 || status >= 300) {
        ESP_LOGW(tag, "RTSP PLAY to %s returned %d", url.c_str(), status);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t CameraService::capture_keyframe(const std::string& url, const std::string& user,
                                          const std::string& password, const std::string& path,
                                          KeyframeCapture& capture) {
    capture = KeyframeCapture{};

    RtspTarget target;
    if (!parse_rtsp_url(url, target)) {
        return ESP_ERR_INVALID_ARG;
    }

    const int fd = connect_socket(target.host, target.port, rtsp_timeout_ms);
    if (fd < 0) {
        ESP_LOGW(tag, "Unable to connect to %s:%u", target.host.c_str(),
                 static_cast<unsigned>(target.port));
        return ESP_ERR_TIMEOUT;
    }

    SocketReader reader(fd);
    if (!reader.begin()) {
        ESP_LOGW(tag, "No memory for the RTSP buffer");
        close(fd);
        return ESP_ERR_NO_MEM;
    }
    std::string response;
    int status = 0;
    int cseq = 1;

    RtspInfo info;
    std::string session;
    {
        const esp_err_t opened = open_rtsp_session(
            url, user, password, reader, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1", info,
            session);
        if (opened != ESP_OK) {
            close(fd);
            return opened;
        }
    }

    // Los conjuntos de parametros del SDP ("sprop-parameter-sets") se escriben
    // al principio: si el stream no los manda, el navegador los tiene igual.
    std::string sps;
    std::string pps;
    const std::size_t comma = info.parameter_sets.find(',');
    const std::string encoded_sps =
        comma == std::string::npos ? info.parameter_sets : info.parameter_sets.substr(0, comma);
    const std::string encoded_pps =
        comma == std::string::npos ? std::string() : info.parameter_sets.substr(comma + 1);
    if (!base64_decode(trim(encoded_sps), sps) || !base64_decode(trim(encoded_pps), pps)) {
        sps.clear();
        pps.clear();
    }

    TemporaryUpload upload;
    if (storage_.begin_upload(path, upload) != ESP_OK) {
        ESP_LOGW(tag, "Unable to create the capture file %s", path.c_str());
        close(fd);
        return ESP_FAIL;
    }
    // El temporal se cierra y, si no se publica, se borra con el bloqueo del
    // almacenamiento tomado: su limpieza tambien escribe en LittleFS.
    struct UploadCleanup {
        FileSystemService& storage;
        TemporaryUpload& upload;
        ~UploadCleanup() {
            const auto storage_guard = storage.lock();
            upload = TemporaryUpload{};
        }
    } upload_cleanup{storage_, upload};

    static const char start_code[4] = {0, 0, 0, 1};
    NalTracker tracker;
    bool found = false;
    bool write_failed = false;
    bool too_large = false;
    std::size_t written = 0;
    const std::int64_t deadline =
        esp_timer_get_time() + static_cast<std::int64_t>(capture_timeout_ms) * 1000;
    reader.set_deadline(capture_timeout_ms);

    // Escribe en el fichero. El rastreador avisa cuando empieza un NAL de
    // tipo IDR (el fotograma clave).
    const auto write = [&](const char* data, std::size_t size) -> bool {
        if (size == 0) {
            return true;
        }
        // El tope se comprueba antes de escribir: despues seria demasiado
        // tarde, la trama ya estaria en la particion.
        if (written + size > maximum_capture_bytes) {
            too_large = true;
            return false;
        }
        // Cada bloque se escribe con el almacenamiento bloqueado: LittleFS no
        // admite dos operaciones a la vez (el servicio Bluetooth tambien
        // escribe). El bloqueo no cubre la espera de las tramas de vídeo.
        const auto storage_guard = storage_.lock();
        if (upload.write(data, size) != ESP_OK) {
            write_failed = true;
            return false;
        }
        written += size;
        tracker.feed(data, size);
        return true;
    };

    // Los conjuntos de parametros del SDP se escriben primero: si el stream
    // no los manda, el navegador los tiene igual.
    if (!sps.empty()) {
        write(start_code, sizeof(start_code));
        write(sps.data(), sps.size());
    }
    if (!pps.empty()) {
        write(start_code, sizeof(start_code));
        write(pps.data(), pps.size());
    }

    while (!found && esp_timer_get_time() < deadline) {
        char marker = '\0';
        if (!reader.read_byte(marker)) {
            break;
        }
        if (marker != '$') {
            // Dato que no es una trama intercalada: se descarta.
            continue;
        }
        std::string frame_header;
        if (!reader.read_bytes(3, frame_header)) {
            break;
        }
        const std::uint8_t channel = static_cast<std::uint8_t>(frame_header[0]);
        const std::size_t length = (static_cast<std::uint8_t>(frame_header[1]) << 8) |
                                   static_cast<std::uint8_t>(frame_header[2]);
        if (length == 0) {
            continue;
        }
        std::string frame;
        if (!reader.read_bytes(length, frame)) {
            break;
        }
        if (channel != 0) {
            // Canal RTCP: no hace falta para la vista previa.
            continue;
        }
        if (frame.size() < 12) {
            continue;
        }

        // Cabecera RTP: version, CSRC, extension, marca y tipo de carga.
        const std::uint8_t first = static_cast<std::uint8_t>(frame[0]);
        const std::uint8_t second = static_cast<std::uint8_t>(frame[1]);
        const bool end_of_frame = (second & 0x80U) != 0;
        std::size_t header_size = 12 + static_cast<std::size_t>(first & 0x0FU) * 4;
        if ((first & 0x10U) != 0) {
            if (frame.size() < header_size + 4) {
                continue;
            }
            const std::size_t words = (static_cast<std::uint8_t>(frame[header_size + 2]) << 8) |
                                      static_cast<std::uint8_t>(frame[header_size + 3]);
            header_size += 4 + words * 4;
        }
        if (frame.size() <= header_size) {
            continue;
        }
        const std::string data = frame.substr(header_size);
        if (data.empty()) {
            continue;
        }

        // El video se reconstruye en Annex-B, como espera el navegador. Se
        // sigue el mismo criterio que ffmpeg (rtpdec_h264): los NAL simples
        // y los agregados (STAP-A) se copian tal cual y los fragmentos
        // (FU-A) se unen recoupiendo la cabecera del NAL.
        const std::uint8_t nal_type = static_cast<std::uint8_t>(data[0]) & 0x1FU;
        bool nal_complete = false;
        if (nal_type >= 1 && nal_type <= 23) {
            if (!write(start_code, sizeof(start_code)) || !write(data.data(), data.size())) {
                break;
            }
            nal_complete = true;
        } else if (nal_type == 24) {
            // STAP-A: varios NAL en un mismo paquete.
            std::size_t offset = 1;
            while (offset + 2 <= data.size()) {
                const std::size_t size = (static_cast<std::uint8_t>(data[offset]) << 8) |
                                         static_cast<std::uint8_t>(data[offset + 1]);
                offset += 2;
                if (size == 0 || offset + size > data.size()) {
                    break;
                }
                if (!write(start_code, sizeof(start_code)) ||
                    !write(data.data() + offset, size)) {
                    break;
                }
                offset += size;
            }
            nal_complete = true;
        } else if (nal_type == 28) {
            // FU-A: un NAL partido en varios fragmentos.
            if (data.size() < 3) {
                continue;
            }
            const std::uint8_t indicator = static_cast<std::uint8_t>(data[0]);
            const std::uint8_t fu_header = static_cast<std::uint8_t>(data[1]);
            if ((fu_header & 0x80U) != 0) {
                // Cabecera NAL reconstruida: F, NRI y tipo.
                const char nal_header =
                    static_cast<char>((indicator & 0xE0U) | (fu_header & 0x1FU));
                if (!write(start_code, sizeof(start_code)) || !write(&nal_header, 1)) {
                    break;
                }
            }
            if (!write(data.data() + 2, data.size() - 2)) {
                break;
            }
            // El ultimo fragmento del NAL lleva el bit de fin.
            nal_complete = (fu_header & 0x40U) != 0;
        }

        if (tracker.idr_started() && (end_of_frame || nal_complete)) {
            // El fotograma clave ha terminado: lo dicen la marca del RTP o el
            // final del NAL.
            found = true;
        }
    }

    if (too_large) {
        // El fotograma no cabe en el tope: el fichero temporal se borra y no
        // se publica nada.
        ESP_LOGW(tag, "The capture of %s is too large", url.c_str());
        close(fd);
        return ESP_ERR_INVALID_SIZE;
    }

    if (write_failed) {
        // No se ha podido escribir el fotograma (la flash esta llena): el
        // fichero temporal se borra y no se publica nada.
        ESP_LOGW(tag, "Unable to write the capture of %s", url.c_str());
        close(fd);
        return ESP_FAIL;
    }

    if (!found || !tracker.idr_started()) {
        // No ha llegado un fotograma clave: el fichero no se publica.
        ESP_LOGW(tag, "The stream %s did not deliver a keyframe", url.c_str());
        close(fd);
        return ESP_ERR_TIMEOUT;
    }

    // El fichero se publica antes del TEARDOWN: cerrar el fichero libera los
    // buffers de LittleFS que luego hacen falta para leer la respuesta RTSP.
    esp_err_t commit_result = ESP_OK;
    {
        const auto storage_guard = storage_.lock();
        commit_result = upload.commit();
        upload = TemporaryUpload{};
    }
    if (commit_result != ESP_OK) {
        ESP_LOGW(tag, "Unable to publish the capture %s", path.c_str());
        close(fd);
        return ESP_FAIL;
    }

    // TEARDOWN: se cierra la sesion de la camara (best effort). Los restos
    // del stream se descartan antes: solo interesa la respuesta.
    reader.reset();
    reader.set_deadline(500);
    rtsp_exchange(reader, "TEARDOWN", url, user, password, "Session: " + session + "\r\n",
                  response, status, cseq);
    close(fd);

    capture.path = path;
    capture.bytes = written;
    capture.codec = info.codec;
    capture.profile = info.profile;
    capture.profile_level_id = info.profile_level_id;
    capture.width = info.width;
    capture.height = info.height;
    capture.framerate = info.framerate;
    ESP_LOGI(tag, "Captured a keyframe of %s (%u bytes)", url.c_str(),
             static_cast<unsigned>(written));
    return ESP_OK;
}

esp_err_t CameraService::stream_rtsp(const std::string& url, const std::string& user,
                                     const std::string& password, const RtspStreamSink& sink) {
    RtspTarget target;
    if (!parse_rtsp_url(url, target)) {
        return ESP_ERR_INVALID_ARG;
    }

    // TCP intercalado: la camara entrega el stream fiabilizado y a su ritmo,
    // sin perder paquetes por rafagas (UDP desbordaba los buffers del ESP32 y
    // ningun fotograma llegaba completo). Es el mismo transporte que usa la
    // captura de fotograma.
    const int fd = connect_socket(target.host, target.port, rtsp_timeout_ms);
    if (fd < 0) {
        ESP_LOGW(tag, "Unable to connect to %s:%u", target.host.c_str(),
                 static_cast<unsigned>(target.port));
        return ESP_ERR_TIMEOUT;
    }
    SocketReader reader(fd);
    // 4 KB bastan para el SDP y para un paquete RTP, y el heap de esta placa
    // esta fragmentado: reservar 8 KB podia fallar.
    if (!reader.begin(4096)) {
        ESP_LOGW(tag, "No memory for the RTSP buffer");
        close(fd);
        return ESP_ERR_NO_MEM;
    }

    RtspInfo info;
    std::string session;
    const esp_err_t result = open_rtsp_session(
        url, user, password, reader, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1", info,
        session);

    if (result == ESP_OK) {
        // Los conjuntos de parametros del SDP van primero: hay camaras que no
        // los repiten dentro del stream y el navegador los necesita para el
        // segmento de inicializacion.
        bool keep = true;
        if (!info.parameter_sets.empty()) {
            keep = sink(true, info.parameter_sets.data(), info.parameter_sets.size());
        }
        while (keep) {
            // Cada lectura espera como mucho 10 s: un silencio mayor cierra el
            // directo en vez de dejarlo colgado.
            reader.set_deadline(10000);
            char marker = '\0';
            if (!reader.read_byte(marker)) {
                break;
            }
            if (marker != '$') {
                // Dato que no es una trama intercalada: se descarta.
                continue;
            }
            const char* header = reader.take(3);
            if (header == nullptr) {
                break;
            }
            const std::uint8_t channel = static_cast<std::uint8_t>(header[0]);
            const std::size_t length = (static_cast<std::uint8_t>(header[1]) << 8) |
                                       static_cast<std::uint8_t>(header[2]);
            if (length == 0) {
                continue;
            }
            if (length > 2048) {
                // No es un paquete RTP normal: se descarta entero.
                std::size_t remaining = length;
                while (remaining > 0) {
                    const std::size_t piece = std::min<std::size_t>(remaining, 1024);
                    if (reader.take(piece) == nullptr) {
                        keep = false;
                        break;
                    }
                    remaining -= piece;
                }
                continue;
            }
            const char* payload = reader.take(length);
            if (payload == nullptr) {
                break;
            }
            if (channel != 0) {
                // Canal RTCP: el reenvio solo lleva el video.
                continue;
            }
            // El consumidor puede pedir el corte (el navegador se desconecto).
            keep = sink(false, payload, length);
        }
    }

    // TEARDOWN: se cierra la sesion de la camara (best effort).
    reader.reset();
    reader.set_deadline(500);
    std::string response;
    int status = 0;
    int cseq = 1000;
    rtsp_exchange(reader, "TEARDOWN", url, user, password, "Session: " + session + "\r\n",
                  response, status, cseq);
    close(fd);
    return result;
}

}  // namespace esp_admin::camera
