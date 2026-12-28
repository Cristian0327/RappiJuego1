"""Comprueba los extremos de las reservas contra el trazado de la ruta 6."""
import csv
import math
import re
import unittest
from pathlib import Path

PROYECTO = Path(__file__).resolve().parents[2]
PLUGIN = PROYECTO / "Plugins/BogotaCitySimulation/Source/BogotaCitySimulation/Private"


def rectangulo(puntos, distancia):
    def centro(d):
        i, resto = divmod(d, 100)
        return tuple(a + (b - a) * resto / 100 for a, b in zip(puntos[i], puntos[i + 1]))

    x, y = centro(distancia)
    u, v = centro(distancia + 90)
    j, k = centro(distancia - 90)
    angulo = math.atan2(v - k, u - j)
    return x, y, math.cos(angulo), math.sin(angulo)


def contacto(a, b, semilargo=900, semiancho=125):
    # Ejes de separación entre un bus y el segundo vehículo. Margen de 2 cm.
    x, y, c, s = a
    u, v, i, j = b
    for m, n in [(c, s), (-s, c), (i, j), (-j, i)]:
        largo = 900 * abs(c*m + s*n) + semilargo * abs(i*m + j*n)
        ancho = 125 * abs(s*m - c*n) + semiancho * abs(j*m - i*n)
        if abs((x-u)*m + (y-v)*n) > largo + ancho + 2:
            return False
    return True


class Giros(unittest.TestCase):
    def test_salida_del_giro_con_autos(self):
        rutas = {"6": [], "10": []}
        with (PROYECTO / "CitySimulation/Network.csv").open(encoding="utf-8-sig") as red:
            for fila in csv.reader(red):
                if fila and fila[0] == "P" and fila[1] in rutas:
                    rutas[fila[1]].append(tuple(map(float, fila[2:4])))
        autos = [(d, rectangulo(rutas["10"], d)) for d in range(48000, 58000, 20)]
        casos = 0
        for d in range(846000, 858000, 20):
            bus = rectangulo(rutas["6"], d)
            for s, auto in autos:
                if contacto(bus, auto, 215, 90):
                    self.assertTrue(850440 < d < 854550 and 52000 < s < 53650, (d, s))
                    casos += 1
        self.assertGreater(casos, 0)

    def test_reserva_cubre_contactos(self):
        with (PROYECTO / "CitySimulation/Network.csv").open(encoding="utf-8-sig") as red:
            puntos = [tuple(map(float, f[2:4])) for f in csv.reader(red) if f[:2] == ["P", "6"]]
        cpp = (PLUGIN / "BogotaCitySimulation.cpp").read_text(encoding="utf-8")
        tabla = cpp.split("Bend Bends[]=")[1].split(";")[0]
        limites = [int(n) for n in re.findall(r"(\d+)\.", tabla)]
        self.assertEqual(len(limites), 12)
        for indice, (a, b) in enumerate([(468160, 851174), (214523, 851605), (791525, 37346)]):
            inicio, otro, fin, salida = limites[4*indice:4*indice+4]
            def muestras(d):
                return [(s, rectangulo(puntos, s)) for s in range(d-6000, d+6001, 20)]
            opuestos = muestras(b)
            casos = 0
            for i, x in muestras(a):
                for j, y in opuestos:
                    if contacto(x, y):
                        casos += 1
                        self.assertTrue(inicio < i < fin and otro < j < salida, (i, j))
            self.assertGreater(casos, 0)
