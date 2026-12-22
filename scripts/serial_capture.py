#!/usr/bin/env python3
"""Captura la salida serie de la placa a un fichero.

Uso:
    python3 scripts/serial_capture.py --port /dev/ttyUSB0 --seconds 30 --output /tmp/serie.log

Abre el puerto con DTR y RTS desactivados: en el NodeMCU-32S esos pines
controlan el auto-reset y, activos, dejan el ESP32 en reset (la salida sería
ilegible). No reinicia la placa; úsalo junto a una acción que dispare el log
que se quiera capturar. Necesita pyserial (el python de PlatformIO lo trae).
"""

from __future__ import annotations

import argparse
import time

import serial


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="/dev/ttyUSB0")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--seconds", type=float, default=30)
    parser.add_argument("--output", required=True)
    arguments = parser.parse_args()

    port = serial.Serial(arguments.port, arguments.baud, timeout=0.5)
    port.dtr = False
    port.rts = False
    deadline = time.time() + arguments.seconds
    with open(arguments.output, "wb") as output:
        while time.time() < deadline:
            data = port.read(4096)
            if data:
                output.write(data)
                output.flush()
    port.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
