"""Audita un registro de Recorrido.ps1 y devuelve un error si falta una fase."""
from pathlib import Path
import re
import sys


def comprobar(texto):
    def exigir(condicion, mensaje):
        if not condicion:
            raise ValueError(mensaje)

    exigir("LogExit: Exiting." in texto, "Unreal no terminó el recorrido")
    if "-PruebaEntrega27" in texto:
        pago = re.search(r"Entrega27 PASS .*productos=(\d+) saldoInicial=(\d+) saldoFinal=(\d+) pago=(\d+)", texto)
        exigir(pago and "Entrega27 FAIL" not in texto, "Pedido incompleto")
        items, antes, despues, total = map(int, pago.groups())
        exigir(items > 0 and despues-antes == total > 0, "El abono difiere del pago del pedido")
        return f"Pedido entregado con {items} productos. Abono {total}."
    if "-PruebaPaso27" in texto:
        inicio = re.search(r"Paso27 inicio id=(\d+) obstaculo=(\d+) d=(\d+)", texto)
        if "-ConTrafico" in texto:
            exigir("seconds=20.0 green=" in texto and not inicio, "Adelantamiento con tráfico de frente")
            return "El vehículo esperó al detectar tráfico de frente."
        exigir(inicio, "Falta el comienzo del adelantamiento")
        fin = re.search(rf"Paso27 fin id={inicio[1]} d=(\d+)", texto[inicio.end():])
        exigir(fin and int(fin[1])-int(inicio[3]) >= 3000, "Maniobra incompleta")
        exigir(not re.search(r"pares=[1-9]", texto), "Pares de vehículos demasiado próximos")
        return f"El vehículo {inicio[1]} rebasó al {inicio[2]} y volvió al carril."

    if "Ciudad28 hour=" in texto:
        umbral = re.findall(r"Ciudad28 threshold x=([\d.-]+) y=([\d.-]+) open=([\d.]+)", texto)
        exigir(len(umbral) == 1 and "unintended boarding" not in texto, "Embarque ausente o involuntario")
        x, y, apertura = map(float, umbral[0])
        exigir(abs(x-380) <= 105 and -208 <= y <= -135 and apertura >= .99,
               "El personaje no cruzó la puerta abierta")

    destino = 2
    if "Ciudad32 test target=" in texto or "Ciudad32 offer " in texto or "-ViajeLargo32" in texto:
        # Route 6 in Network.csv, starting at the stop at 471154 cm.
        estaciones = [2, 1, 0, 7, 6, 9] if "-ViajeLargo32" in texto else [2]
        destino = estaciones[-1]
        eventos = re.findall(r"Ciudad32 (test target=\d+|offer visit=\d+ station=\d+|"
                             r"request visit=\d+|leaving t=[\d.]+|landed duration=[\d.]+)", texto)
        esperados = [f"test target={len(estaciones)}"]
        esperados += [f"offer visit={i} station={s}" for i, s in enumerate(estaciones, 1)]
        esperados.append(f"request visit={len(estaciones)}")
        exigir(eventos[:-2] == esperados and eventos[-2].startswith("leaving t=")
               and eventos[-1].startswith("landed duration="), "Secuencia de bajada voluntaria incorrecta")
        duracion = float(eventos[-1].split("=")[1])
        inicio = float(eventos[-2].split("=")[1])
        salidas = re.findall(r"exit t=([.\d]+) origin=3 stop=(-?\d+)", texto)
        exigir(len(salidas) == 1 and int(salidas[0][1]) == destino and
               1 <= duracion <= 5 and abs(float(salidas[0][0])-inicio-duracion) < .2,
               "Salida prematura o duración de bajada incoherente")

    datos = {}
    for fila in re.findall(r"Cam27 n=(\d+) site=(-?\d+) player=(\d) yaw=([-.\d]+) pitch=([-.\d]+) view=([-.\d]+) frames=(\d+) elapsed=([.\d]+)", texto):
        datos[int(fila[0])] = list(map(float, fila[1:]))
    exigir(set(datos) == set(range(8)), "Faltan vistas del recorrido")
    exigir(not re.search(r"inclinaciones=[1-9]", texto), "Entrada vertical durante un fotograma en el andén")
    for n, estacion in enumerate([-1, 3, 3, 3, 3, -1, destino, -1]):
        lugar, jugador, yaw, pitch, vista, _, _ = datos[n]
        exigir(lugar == estacion and jugador == int(n != 5), f"Cámara incorrecta en muestra {n}")
        if estacion >= 0:
            exigir(abs(vista) < .05 and abs((pitch+180)%360-180) < .05, f"Inclinación en muestra {n}")
    exigir(abs(datos[2][2]-datos[3][2]) > 90, "Giro horizontal limitado")
    exigir(abs(datos[7][4]) > 5, "No se recuperó la inclinación en la calle")
    exigir(re.search(r"board t=[.\d]+ station=3 index=40", texto) and
           re.search(rf"exit t=[.\d]+ origin=3 stop={destino}\b", texto), f"Falta viaje de 3 a {destino}")
    return "Cámara del jugador, giro, inclinación, embarque y bajada correctos."


if __name__ == "__main__":
    for ruta in sys.argv[1:]:
        print(comprobar(Path(ruta).read_text(encoding="utf-8", errors="replace")))
