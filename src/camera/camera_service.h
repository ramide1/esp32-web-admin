#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "esp_err.h"

namespace esp_admin {

class FileSystemService;

namespace camera {

// Tope del fotograma capturado: un IDR de 720p ocupa unos 115 KiB. El limite
// protege la flash: las capturas se guardan en el area privada del firmware.
constexpr std::size_t maximum_capture_bytes = 160 * 1024;

// Dispositivo ONVIF encontrado por WS-Discovery.
struct OnvifDevice {
    // Host o direccion IP del dispositivo.
    std::string address;
    // URL del servicio de dispositivo ONVIF (XAddrs).
    std::string xaddrs;
    // Scopes ONVIF anunciados, separados por espacios.
    std::string scopes;
};

// Datos de un stream RTSP leidos del SDP.
struct RtspInfo {
    // URL consultada.
    std::string url;
    // Transporte del medio: "RTP/AVP/TCP" o "RTP/AVP/UDP".
    std::string transport;
    // Codec anunciado: "H264", "H265", ...
    std::string codec;
    // Formato completo del rtpmap: "H264/90000".
    std::string profile;
    std::uint16_t width{0};
    std::uint16_t height{0};
    float framerate{0.0F};
    // Cabeceras de la respuesta del servidor.
    std::string server;
    std::string public_methods;
    // URL de control del track de video (relativa o completa).
    std::string control_url;
    // "profile-level-id" del SDP ("42e01f"), vacio si no lo anuncia.
    std::string profile_level_id;
    // Conjuntos de parametros en base64 ("SPS,PPS"), tal y como los anuncia
    // el "a=fmtp" del SDP.
    std::string parameter_sets;
};

// Fotograma H.264 capturado de un stream RTSP.
struct KeyframeCapture {
    // Ruta privada del fichero con el fotograma.
    std::string path;
    // Bytes escritos en el fichero.
    std::size_t bytes{};
    // Codec del stream ("H264").
    std::string codec;
    // Codec completo del rtpmap ("H264/90000").
    std::string profile;
    // "profile-level-id" del SDP ("42e01f"), vacio si no lo anuncia.
    std::string profile_level_id;
    std::uint16_t width{0};
    std::uint16_t height{0};
    float framerate{0.0F};
};

// Servicio de camaras.
//
// El ESP32 no decodifica video: sondea las camaras para conocer sus
// parametros (codec, resolucion, perfiles ONVIF) y deja la reproduccion en
// el navegador. El descubrimiento WS-Discovery y la sonda RTSP se hacen en
// el firmware porque necesitan sockets UDP multicast y TCP crudos; el resto
// del ONVIF (SOAP) se hace desde el modulo, con la accion "http.request".
class CameraService {
public:
    explicit CameraService(FileSystemService& storage) : storage_(storage) {}

    CameraService(const CameraService&) = delete;
    CameraService& operator=(const CameraService&) = delete;

    // Descubre dispositivos ONVIF con WS-Discovery (multicast UDP). Devuelve
    // ESP_ERR_NOT_FOUND si no responde ningun dispositivo.
    esp_err_t discover(std::vector<OnvifDevice>& devices, std::uint32_t timeout_ms);

    // Sondea un stream RTSP: OPTIONS y DESCRIBE, con autenticacion basica o
    // digest. Devuelve ESP_ERR_INVALID_ARG si la URL no es valida,
    // ESP_ERR_TIMEOUT si el servidor no responde y ESP_FAIL si responde con
    // un error o pide credenciales que no se han dado.
    esp_err_t probe_rtsp(const std::string& url, const std::string& user,
                         const std::string& password, RtspInfo& info);

    // Captura un fotograma clave (IDR) de un stream RTSP y lo guarda en el
    // area privada del firmware. El fichero queda en formato Annex-B (SPS,
    // PPS y el fotograma), que es lo que decodifica el navegador con
    // WebCodecs.
    //
    // Devuelve ESP_ERR_INVALID_ARG si la URL no es valida o el stream no es
    // H.264, ESP_ERR_TIMEOUT si la camara no entrega ningun fotograma clave
    // a tiempo, ESP_ERR_INVALID_SIZE si el fotograma no cabe en el limite y
    // ESP_FAIL si el servidor RTSP responde con un error.
    esp_err_t capture_keyframe(const std::string& url, const std::string& user,
                               const std::string& password, const std::string& path,
                               KeyframeCapture& capture);

    // Consumidor de un directo RTSP: recibe los SPS/PPS que anuncia el SDP
    // (en base64, "SPS,PPS") como primer registro y despues cada paquete RTP
    // del track de video, tal cual llega (cabecera RTP incluida). Devolver
    // false corta el stream (por ejemplo, si el navegador cerro la conexion).
    using RtspStreamSink =
        std::function<bool(bool parameter_sets, const char* data, std::size_t size)>;

    // Abre un stream RTSP y entrega los paquetes RTP al consumidor hasta que
    // devuelva false o la camara cierre la sesion. El ESP32 no decodifica ni
    // guarda el video: la memoria usada es fija (el buffer del lector RTSP).
    //
    // Devuelve ESP_ERR_INVALID_ARG si la URL no es valida o el stream no es
    // H.264, ESP_ERR_TIMEOUT si la camara no responde, ESP_ERR_NO_MEM si no
    // hay memoria para el buffer y ESP_FAIL si la sesion RTSP falla.
    esp_err_t stream_rtsp(const std::string& url, const std::string& user,
                          const std::string& password, const RtspStreamSink& sink);

private:
    FileSystemService& storage_;
};

}  // namespace camera
}  // namespace esp_admin
