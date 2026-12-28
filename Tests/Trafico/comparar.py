"""Compara simulaciones de Bogota_Repartos20 con -benchmark y -RecorridoLocal.

Desde la raíz del espacio de trabajo:
python RappiJuego1/Tests/Trafico/comparar.py work/referencia.log work/candidata.log --validar

Sin --validar muestra las métricas. Con --validar, 1 indica regresión o meta
incumplida. El código 2 siempre indica registros incompletos o incompatibles.
"""
import argparse
import re
from pathlib import Path


def leer(texto):
    def unico(patron):
        datos = re.findall(patron, texto)
        if len(datos) != 1:
            raise ValueError(f"Se esperaba una sola coincidencia de {patron}")
        return datos[0]

    orden = unico(r"LogInit: Command Line:(.*)").lower().split()
    if not {"/game/maps/bogota_repartos20", "-recorridolocal", "-benchmark"} <= set(orden):
        raise ValueError("Faltan el mapa de Repartos20, -benchmark o -RecorridoLocal")
    parametros = dict(p.split("=", 1) for p in orden if "=" in p)
    fps = int(parametros.get("-fps", 0))
    duracion = int(parametros.get("-seconds", 0))
    poblacion = unico(r"Ciudad\d+ started: heads=(\d+) sites=(\d+) drivers=(\d+) walkers=(\d+)")
    resumenes = re.findall(
        r"Ciudad\d+ seconds=([\d.]+) green=\d+ walking=\d+ completed=(\d+) stops=(\d+) metres=([\d.]+)",
        texto,
    )
    auditorias = re.findall(r"audit conflictSamples=(\d+) walkingVehicleSamples=(\d+)", texto)
    pasajeros = re.findall(r"Ciudad\d+ boarded=(\d+) alighted=(\d+)", texto)
    if (fps <= 0 or duracion <= 0 or duracion % 5
            or [round(float(r[0])) for r in resumenes] != list(range(0, duracion + 1, 5))
            or len(resumenes) != len(auditorias) or len(resumenes) != len(pasajeros)):
        raise ValueError("Revisar FPS, duración y reportes cada 5 s con auditorías y pasajeros")

    _, cruces, paradas, metros = resumenes[-1]
    visitas = re.findall(r"Ciudad\d+ stop t=[\d.]+ site=\d+ d=[\d.]+ index=(\d+)", texto)
    if len(visitas) != int(paradas):
        raise ValueError("Las paradas individuales no coinciden con el total")

    # El motor solo emite Cola si lleva >15 s parado. 'still' está redondeado
    # y mide la espera del vehículo, no cuánto tiempo le bloqueó el mismo rival.
    colas = re.findall(r"Cola t=(\d+) id=(\d+) route=(\d+) d=[\d.]+ still=(\d+) blocker=(-?\d+)", texto)
    if len(colas) != texto.count("Cola t="):
        raise ValueError("Formato de Cola desconocido")
    buses, otros, muestras, maximo = set(), set(), 0, 0
    for fila in colas:
        tiempo, vehiculo, ruta, espera, rival = map(int, fila)
        if tiempo == duracion and espera > 90:
            (buses if ruta == 6 else otros).add(vehiculo)
        if ruta == 6 and {vehiculo, rival} == {47, 50}:
            muestras += 1
            maximo = max(maximo, espera)

    indicadores = {
        "Paradas": int(paradas),
        "Paradas del 47": visitas.count("47"),
        "Paradas del 50": visitas.count("50"),
        "Pasajeros que bajaron": int(pasajeros[-1][1]),
        "Cruces peatonales completos": int(cruces),
        "Metros de vehículos": float(metros),
        "Buses >90 s al final": len(buses),
        "Otros vehículos >90 s al final": len(otros),
        "Muestras del par 47/50": muestras,
        "Espera máxima observada 47/50 (s)": maximo,
        "Conflictos de señal": int(auditorias[-1][0]),
        "Ocupaciones en fase peatonal": int(auditorias[-1][1]),
        "Fallas de puertas o alineación": texto.count("moving with open doors") + texto.count("misaligned stop="),
    }
    # Trayecto comprobado a pie y en bus en las versiones anteriores.
    viaje = re.findall(r"Ciudad\d+ stop t=([\d.]+) site=(\d+) d=[\d.]+ index=40\b", texto)
    for (inicio, origen), (fin, destino) in zip(viaje, viaje[1:]):
        if (origen, destino) == ("3", "2"):
            indicadores["Bus 40 de estación 3 a 2 (s)"] = round(float(fin) - float(inicio), 1)
            break
    return (fps, duracion, poblacion), indicadores


def incumplimientos(base, nueva):
    """Metas para el bloqueo de la ruta 6 y el conjunto de la red."""
    for clave in ("Conflictos de señal", "Ocupaciones en fase peatonal", "Fallas de puertas o alineación"):
        if nueva[clave]:
            yield clave
    for clave in ("Cruces peatonales completos", "Metros de vehículos", "Pasajeros que bajaron"):
        if nueva[clave] < base[clave]:
            yield f"Retroceso en {clave}"
    if nueva["Paradas"] <= base["Paradas"]:
        yield "No aumentaron las paradas"
    if nueva["Buses >90 s al final"] > max(0, base["Buses >90 s al final"] - 1):
        yield "No disminuyeron los buses detenidos"
    if nueva["Espera máxima observada 47/50 (s)"] >= 30:
        yield "El par 47/50 llegó a 30 s de espera"
    viaje = "Bus 40 de estación 3 a 2 (s)"
    if viaje in base and nueva.get(viaje, float("inf")) > base[viaje] + 1:
        yield "El viaje 3 a 2 no terminó o tardó más de un segundo adicional"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("referencia", type=Path)
    parser.add_argument("candidata", type=Path)
    parser.add_argument("--validar", action="store_true", help="Exigir progreso respecto de la referencia")
    args = parser.parse_args()

    def cargar(archivo):
        try:
            return leer(archivo.read_text(encoding="utf-8", errors="replace"))
        except (OSError, ValueError) as error:
            parser.error(f"{archivo}: {error}")

    anterior, base = cargar(args.referencia)
    config, datos = cargar(args.candidata)
    if anterior != config:
        parser.error("Difieren FPS, duración o población inicial")
    print(f"{config[1]} s a {config[0]} FPS. Referencia {args.referencia.name}, candidata {args.candidata.name}")
    print(f"{'Indicador':36} {'Base':>10} {'Nueva':>10} {'Cambio':>10}")
    for nombre in dict.fromkeys([*base, *datos]):
        if nombre not in base or nombre not in datos:
            print(f"{nombre:36} {base.get(nombre, 'N/D'):>10} {datos.get(nombre, 'N/D'):>10}")
            continue
        valor = datos[nombre]
        print(f"{nombre:36} {base[nombre]:10} {valor:10} {round(valor-base[nombre], 1):+10}")
    if args.validar:
        fallos = list(incumplimientos(base, datos))
        for error in fallos:
            print(f"FALLO: {error}")
        return int(bool(fallos))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
