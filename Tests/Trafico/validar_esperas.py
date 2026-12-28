"""Audita esperas continuas de Ciudad 29 en Bogota_Repartos20 durante 600 s.

python -B -X utf8 RappiJuego1/Tests/Trafico/validar_esperas.py work/Sim29a.log work/Noche29a.log

Los máximos se calculan en cada paso de la simulación. Las líneas Cola, redondeadas
y espaciadas cinco segundos, solo sirven de control independiente.
"""
import argparse
import re
from pathlib import Path

from validar_ciudad28 import auditar as auditar_ciudad


MUESTRA = re.compile(r"Ciudad29 maxStill=(\d+\.\d{3}) busMax=(\d+\.\d{3}) over60=(\d+)\b")
COLA = re.compile(r"Cola t=(\d+) id=(\d+) route=(\d+) d=[\d.]+ still=(\d+)\b")
RETIRO = re.compile(r"Ciudad29 recycle t=[\d.]+ id=(\d+) route=(\d+) still=(\d+\.\d+)\b")


def auditar(texto):
    datos, fallos = auditar_ciudad(texto)
    bloques = re.split(r"Ciudad\d+ seconds=[\d.]+ green=", texto)
    if len(bloques) != datos["Duración (s)"] // 5 + 2 or "Ciudad29 maxStill=" in bloques[0]:
        raise ValueError("La serie de esperas no corresponde a los reportes de simulación")
    anterior = (0., 0., 0)
    for i, bloque in enumerate(bloques[1:]):
        muestras = MUESTRA.findall(bloque)
        if len(muestras) != 1 or bloque.count("Ciudad29 maxStill=") != 1:
            raise ValueError(f"Falta o se repite la muestra de esperas en t={5*i} s")
        total, bus, excesos = muestras[0]
        actual = float(total), float(bus), int(excesos)
        if actual[1] > actual[0] or any(x < y for x, y in zip(actual, anterior)):
            raise ValueError(f"Máximos o recuento acumulado incoherentes en t={5*i} s")
        anterior = actual

    maximo, buses, excesos = anterior
    retiros = RETIRO.findall(texto)
    if len(retiros) != texto.count("Ciudad29 recycle "):
        raise ValueError("Formato de reubicación desconocido")
    datos["Reubicaciones remotas"] += len(retiros)
    datos["Vehículos reubicados en Ciudad 29"] = len({veh for veh, _, _ in retiros})
    if any(int(ruta) == 6 or float(espera) < 40 for _, ruta, espera in retiros):
        fallos.append("Reubicación de un bus o con menos de 40 segundos de espera")
    if any(float(espera) > maximo + .1 for _, _, espera in retiros):
        fallos.append("La espera previa a una reubicación supera el máximo declarado")
    tiempos = texto.count("Ciudad29 timeout ")
    if tiempos != excesos:
        fallos.append("Los eventos timeout no coinciden con el total de excesos")
    hibrido = re.findall(r"Ciudad29 hybrid=(\d+) scans=(\d+)\b", texto)
    if hibrido:
        if len(hibrido) != len(bloques)-1:
            raise ValueError("Faltan muestras de la simulación híbrida")
        datos["Máximo de vehículos distantes"] = max(int(n) for n, _ in hibrido)
        datos["Escaneos al terminar"] = int(hibrido[-1][1])
    colas = [tuple(map(int, fila)) for fila in COLA.findall(texto)]
    observados = {veh for _, veh, _, espera in colas if espera > 60}
    datos.update({
        "Máxima espera continua (s)": maximo,
        "Máxima espera de bus (s)": buses,
        "Excesos de 60 s del motor": excesos,
        "Vehículos >60 s en muestras Cola": len(observados),
    })
    if maximo > 60 or excesos or tiempos or observados:
        fallos.append("Se superó un minuto de espera en la simulación")
    # Cola redondea a segundos y puede sumar un paso residual al terminar una reversa.
    if any(espera > (buses if ruta == 6 else maximo) + .55 for _, _, ruta, espera in colas):
        fallos.append("La espera registrada en Cola supera el máximo declarado por el motor")
    if re.search(r"audit conflictSamples=[1-9]|walkingVehicleSamples=[1-9]", texto) and not (
            datos["Conflictos de señal"] or datos["Ocupaciones en fase peatonal"]):
        fallos.append("Se detectó un conflicto en un reporte intermedio")
    return datos, fallos


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("registros", nargs="+", type=Path)
    resultado = 0
    for ruta in parser.parse_args().registros:
        print(f"\n{ruta} · Ciudad 29 · Bogota_Repartos20")
        try:
            datos, fallos = auditar(ruta.read_text(encoding="utf-8", errors="replace"))
        except (OSError, ValueError) as error:
            print(f"REGISTRO INVÁLIDO · {error}")
            resultado = 2
            continue
        for clave, valor in datos.items():
            print(f"{clave:36} {valor}")
        for fallo in fallos:
            print(f"FALLO · {fallo}")
        resultado = max(resultado, int(bool(fallos)))
    return resultado


if __name__ == "__main__":
    raise SystemExit(main())
