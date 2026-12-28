"""Audita los buses de Ciudad 30 y las esperas en Bogota_Repartos20, 600 s a 5 FPS.

python -B -X utf8 RappiJuego1/Tests/Trafico/validar_hibrido.py work/Sim30a.log work/Noche30a.log
"""
import argparse
import re
from pathlib import Path

from validar_esperas import auditar as auditar_esperas


FLOTA_TM = 22
MUESTRA = re.compile(r"Ciudad30 sleeping=(\d+) entered=(\d+) woke=(\d+) steps=(\d+)(?=\s|$)")


def auditar(texto):
    datos, fallos = auditar_esperas(texto)
    inicio, *bloques = re.split(r"Ciudad\d+ seconds=[\d.]+ green=", texto)
    if "Ciudad30 sleeping=" in inicio:
        raise ValueError("Muestra de buses fuera de los reportes de simulación")
    poblacion = re.search(r"Ciudad28 hour=[\d.]+ drivers=(\d+) ", texto)
    if not poblacion or int(poblacion[1]) != datos["Vehículos iniciales"]:
        raise ValueError("El número de vehículos difiere del primer reporte")

    maximo = entradas = salidas = pasos = 0
    for i, bloque in enumerate(bloques):
        muestras = MUESTRA.findall(bloque)
        if len(muestras) != 1 or bloque.count("Ciudad30 sleeping=") != 1:
            raise ValueError(f"Muestra de buses ausente, repetida o ilegible en t={5*i} s")
        activos, entraron, volvieron, total = map(int, muestras[0])
        if activos > FLOTA_TM or entraron - volvieron != activos:
            raise ValueError(f"Balance imposible de buses simplificados en t={5*i} s")
        if entraron < entradas or volvieron < salidas or total < pasos:
            raise ValueError(f"Un acumulado de buses disminuyó en t={5*i} s")
        if total > pasos and not (entraron - salidas):
            raise ValueError(f"Pasos sin buses simplificados en t={5*i} s")
        maximo = max(maximo, activos)
        entradas, salidas, pasos = entraron, volvieron, total

    datos.update({
        "Máximo de buses simplificados": maximo,
        "Entradas al modo simplificado": entradas,
        "Regresos al modo completo": salidas,
        "Pasos de bus simplificados": pasos,
    })
    if not pasos or not entradas or not salidas:
        fallos.append("No se probaron la entrada, el avance y el regreso al modo completo")
    return datos, fallos


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("registros", nargs="+", type=Path)
    resultado = 0
    for ruta in parser.parse_args().registros:
        print(f"\n{ruta} · Ciudad 30 · Bogota_Repartos20")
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
