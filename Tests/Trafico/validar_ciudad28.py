"""Audita cada simulación de Bogota_Repartos20 por separado, incluso con demanda variable.

python -B -X utf8 RappiJuego1/Tests/Trafico/validar_ciudad28.py work/Sim28a.log work/Noche28a.log
"""
import argparse
import re
from pathlib import Path

from comparar import leer


def auditar(texto):
    (fps, segundos, poblacion), datos = leer(texto)
    if (fps, segundos) != (5, 600):
        raise ValueError("Se esperan 600 s a 5 FPS fijos")
    if "LogExit: Exiting." not in texto:
        raise ValueError("Unreal no terminó la ejecución")
    filas = re.findall(
        r"Ciudad28 hour=(\d+\.\d+) drivers=(\d+) bikes=(\d+) yawMax=(\d+\.\d+) linked=(\d+) arrivals=(\d+)\b",
        texto,
    )
    if len(filas) != segundos // 5 + 1 or len(filas) != texto.count("Ciudad28 hour="):
        raise ValueError("Faltan muestras de Ciudad 28 o tienen otro formato")
    horas, totales, motos, giros, enlaces, destinos = zip(*filas)
    if any(not 0 <= int(m) < int(n) for m, n in zip(motos, totales)):
        raise ValueError("Población de vehículos inconsistente")
    pico = max(map(float, giros))
    retiros = re.findall(r"Ciudad28 recycle t=[.\d]+ id=\d+ route=(\d+) still=([.\d]+)", texto)
    if any(int(ruta) == 6 or float(espera) < 100 for ruta, espera in retiros):
        raise ValueError("Reubicación de servicio o sin atasco prolongado")
    datos.update({
        "Reubicaciones remotas": len(retiros),
        "Duración (s)": segundos,
        "FPS fijos": fps,
        "Peatones iniciales": int(poblacion[3]),
        "Vehículos iniciales": int(poblacion[2]),
        "Hora inicial y final": f"{horas[0]} a {horas[-1]}",
        "Vehículos mín., máx., final": f"{min(map(int, totales))}, {max(map(int, totales))}, {totales[-1]}",
        "Motos mín., máx., final": f"{min(map(int, motos))}, {max(map(int, motos))}, {motos[-1]}",
        "Giro máximo por paso (°)": pico,
        "Enlaces a pie completados": int(enlaces[-1]),
        "Llegadas a destino": int(destinos[-1]),
        "Pasajeros que subieron": int(re.findall(r"Ciudad\d+ boarded=(\d+)", texto)[-1]),
    })
    fallos = [k for k in ("Conflictos de señal", "Ocupaciones en fase peatonal", "Fallas de puertas o alineación")
              if datos[k]]
    if pico > 5:
        fallos.append("Giro superior a 5° por paso")
    if not int(enlaces[-1]):
        fallos.append("Ningún enlace a pie completado")
    return datos, fallos


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("registros", nargs="+", type=Path)
    resultado = 0
    for ruta in parser.parse_args().registros:
        print(f"\n{ruta} · Ciudad 28 · Bogota_Repartos20")
        try:
            datos, fallos = auditar(ruta.read_text(encoding="utf-8", errors="replace"))
        except (OSError, ValueError) as error:
            print(f"REGISTRO INVÁLIDO: {error}")
            resultado = 2
            continue
        for clave, valor in datos.items():
            print(f"{clave:36} {valor}")
        for error in fallos:
            print(f"FALLO: {error}")
        resultado = max(resultado, int(bool(fallos)))
    return resultado


if __name__ == "__main__":
    raise SystemExit(main())
