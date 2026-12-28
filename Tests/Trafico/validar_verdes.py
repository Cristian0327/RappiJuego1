"""Resumen por controlador y eje. Solo cuenta ciclos verdes terminados."""
from collections import defaultdict
from pathlib import Path
from statistics import mean
import re
import sys

from validar_conexiones import conexiones


def revisar(texto):
    _, fallos = conexiones(texto)
    patron = r"Ciudad32 green control=(\d+) axis=(\d+) duration=([\d.]+) peak=(\d+) passed=(\d+)"
    filas = re.findall(patron, texto)
    if not filas or len(filas) != texto.count("Ciudad32 green "):
        raise ValueError("Faltan informes por verde o están incompletos")
    grupos = defaultdict(list)
    for control, eje, segundos, pico, pasos in filas:
        grupos[int(control), int(eje)].append((float(segundos), int(pico), int(pasos)))
    print("control eje ciclos verde_medio_s pasos_media sin_pasos concurridos con_0_a_2")
    for clave, ciclos in sorted(grupos.items()):
        concurridos = [n for _, pico, n in ciclos if pico >= 5]
        print(*clave, len(ciclos), round(mean(t for t, _, _ in ciclos), 2),
              round(mean(n for _, _, n in ciclos), 2), sum(n == 0 for _, _, n in ciclos),
              len(concurridos), sum(n <= 2 for n in concurridos))
    return fallos


if __name__ == "__main__":
    if not sys.argv[1:]:
        raise SystemExit("Indica registros de 600 s")
    errores = []
    for archivo in sys.argv[1:]:
        print(archivo)
        errores.extend(revisar(Path(archivo).read_text(encoding="utf8", errors="replace")))
    for error in errores:
        print("FALLO", error)
    sys.exit(int(bool(errores)))
