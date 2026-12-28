"""Ejecutar con python -B -m unittest discover -s RappiJuego1/Tests/Trafico"""
import unittest

from comparar import incumplimientos, leer


def resumen(t, paradas):
    return f"""
Ciudad19 seconds={t}.0 green=10 walking=4 completed={2*t} stops={paradas} metres={5*t}.5
Ciudad19 audit conflictSamples=0 walkingVehicleSamples=0
Ciudad20 boarded={paradas} alighted=0
"""


INICIO = """
LogInit: Command Line: /Game/Maps/Bogota_Repartos20 -RecorridoLocal -fps=5 -seconds=100 -benchmark
Ciudad19 started: heads=230 sites=115 drivers=136 walkers=115
""" + "".join(resumen(t, 0) for t in range(0, 100, 5))

COLA = """
Cola t=95 id=52 route=6 d=123 still=91 blocker=3
Cola t=100 id=47 route=6 d=123 still=92 blocker=50
Cola t=100 id=50 route=6 d=123 still=90 blocker=47
Cola t=100 id=51 route=7 d=123 still=99 blocker=-1
"""
PARADA = "Ciudad23 stop t=98.0 site=6 d=3791 index=47\n"


class Comparar(unittest.TestCase):
    def setUp(self):
        self.base = leer(INICIO + COLA + resumen(100, 0))[1]
        self.mejora = leer(INICIO + PARADA + resumen(100, 1))[1]

    def test_mide_solo_ultima_cola_y_umbral_estricto(self):
        self.assertEqual(self.base["Buses >90 s al final"], 1)
        self.assertEqual(self.base["Otros vehículos >90 s al final"], 1)
        self.assertEqual(self.base["Muestras del par 47/50"], 2)
        self.assertEqual(self.base["Espera máxima observada 47/50 (s)"], 92)
        self.assertEqual(self.base["Cruces peatonales completos"], 200)

    def test_exige_progreso(self):
        self.assertEqual(self.mejora["Paradas del 47"], 1)
        self.assertFalse(list(incumplimientos(self.base, self.mejora)))
        self.assertTrue(list(incumplimientos(self.base, self.base)))

    def test_seguridad_y_peatones(self):
        for dato, valor in [("Conflictos de señal", 1), ("Ocupaciones en fase peatonal", 1),
                            ("Cruces peatonales completos", 199), ("Espera máxima observada 47/50 (s)", 30)]:
            with self.subTest(dato=dato):
                self.assertTrue(list(incumplimientos(self.base, {**self.mejora, dato: valor})))

    def test_rechaza_registros_incompletos(self):
        for texto in [INICIO, INICIO + resumen(100, 1),
                      INICIO.replace("-RecorridoLocal", "") + resumen(100, 0),
                      INICIO + COLA.replace("blocker=", "obstaculo=") + resumen(100, 0)]:
            with self.assertRaises(ValueError):
                leer(texto)

    def test_viaje_entre_estaciones(self):
        salida = "Ciudad23 stop t=20.0 site=3 d=471154 index=40\n"
        llegada = "Ciudad23 stop t=90.1 site=2 d=514181 index=40\n"
        base = leer(INICIO + salida + llegada + resumen(100, 2))[1]
        clave = "Bus 40 de estación 3 a 2 (s)"
        self.assertEqual(base[clave], 70.1)
        for valores in ({}, {clave: 90}):
            fallos = list(incumplimientos(base, {**self.mejora, **valores}))
            self.assertTrue(any("viaje" in fallo for fallo in fallos))
