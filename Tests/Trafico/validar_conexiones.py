"""Audita transbordos de NPC y esperas en recorridos completos de Ciudad 31."""
import re
import sys
from pathlib import Path

from validar_hibrido import auditar


def conexiones(texto):
    datos, fallos = auditar(texto)
    previo = (0, 0, 0)
    patron = r"Ciudad31 connections=(\d+) streetBoarded=(\d+) continued=(\d+)"
    for bloque in re.split(r"Ciudad19 seconds=[\d.]+ green=", texto)[1:]:
        filas = re.findall(patron, bloque)
        if len(filas) != 1:
            raise ValueError("Falta o se duplica un informe de conexiones")
        actual = tuple(map(int, filas[0]))
        pares, subidas, salidas = actual
        if max(subidas, salidas) > pares or any(x < y for x, y in zip(actual, previo)):
            raise ValueError("Los transbordos no cuadran con las conexiones")
        previo = actual
    if not all(previo):
        fallos.append("No se completaron conexiones en los dos sentidos")
    if previo[1] > datos["Pasajeros que subieron"] or previo[0] > datos["Pasajeros que bajaron"]:
        fallos.append("Los transbordos superan el intercambio de pasajeros")
    return previo, fallos


if __name__ == "__main__":
    if not sys.argv[1:]:
        raise SystemExit("Indica al menos un registro de 600 s")
    estado = 0
    for ruta in sys.argv[1:]:
        total, errores = conexiones(Path(ruta).read_text(encoding="utf8", errors="replace"))
        print(ruta, "conexiones, embarques desde calle, continuaciones a pie", total, errores)
        estado |= bool(errores)
    sys.exit(estado)
