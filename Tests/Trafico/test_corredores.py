"""Detecta cambios de red que invalidarían los grupos de CorridorAxis."""
import csv
import unittest
from collections import defaultdict
from pathlib import Path


class Corredores(unittest.TestCase):
    def test_mismas_rutas_en_ambos_extremos(self):
        red = Path(__file__).resolve().parents[2] / "CitySimulation" / "Network.csv"
        ejes = defaultdict(dict)
        rutas = defaultdict(set)
        with red.open(encoding="utf-8-sig", newline="") as datos:
            for fila in csv.reader(datos):
                if not fila:
                    continue
                if fila[0] == "J":
                    sitio, control, eje = map(int, fila[1:4])
                    ejes[control][sitio] = eje
                if fila[0] == "G":
                    rutas[int(fila[2])].add(int(fila[1]))
        for control, entrada, salida in [(11, 22, 23), (0, 26, 27), (22, 37, 38), (24, 32, 33)]:
            with self.subTest(control=control):
                self.assertEqual(ejes[control][entrada], 0)
                self.assertEqual(ejes[control][salida], 1)
                self.assertIn(6, rutas[entrada])
                self.assertEqual(rutas[entrada], rutas[salida])
                for sitio, eje in ejes[control].items():
                    if sitio not in (entrada, salida):
                        self.assertEqual(eje, 2)
                        self.assertTrue(rutas[entrada].isdisjoint(rutas[sitio]))

    def test_giros_entre_25_y_64(self):
        red = Path(__file__).resolve().parents[2] / "CitySimulation" / "Network.csv"
        giros = defaultdict(list)
        control = {}
        with red.open(encoding="utf-8-sig", newline="") as datos:
            for fila in csv.reader(datos):
                if fila[0] == "J":
                    control[int(fila[1])] = int(fila[2])
                if fila[0] == "G" and int(fila[2]) in (24, 25, 64):
                    giros[int(fila[1])].append((float(fila[3]), int(fila[2])))
        for ruta, orden in [(13, [25, 64]), (14, [64, 25]), (4, [25, 24])]:
            pasos = sorted(giros[ruta])
            self.assertEqual([p[1] for p in pasos], orden)
            self.assertLess(pasos[1][0]-pasos[0][0], 5600)
            self.assertEqual(control[orden[0]], control[orden[1]])
