import unittest
from validar_recorrido import comprobar


class Recorrido(unittest.TestCase):
    def test_inclinacion_transitoria_y_salida(self):
        log = "board t=22.4 station=3 index=40\nexit t=136.1 origin=3 stop=2\n"
        for n, sitio in enumerate([-1, 3, 3, 3, 3, -1, 2, -1]):
            giro = 160 if n == 2 else 20
            vista = -30 if n == 7 else 0
            log += (f"Cam27 n={n} site={sitio} player={int(n!=5)} yaw={giro} "
                    f"pitch=0 view={vista} frames={n+1} elapsed={n}.0\n")
        log += "inclinaciones=0\nLogExit: Exiting."
        comprobar(log)
        actual = "Ciudad28 hour=9.00\nCiudad28 threshold x=380.0 y=-190.0 open=1.00\n" + log
        comprobar(actual)
        for caso in (actual.replace("-190.0", "-315.0"), actual.replace("open=1", "open=0"),
                     actual + "Ciudad28 unintended boarding"):
            with self.assertRaises(ValueError):
                comprobar(caso)
        for fallo in ("inclinaciones=0", "view=-30", "yaw=160", "exit t=136.1"):
            con_error = {"inclinaciones=0": "inclinaciones=1", "view=-30": "view=0",
                         "yaw=160": "yaw=40", "exit t=136.1": "sin bajada"}[fallo]
            with self.subTest(fallo=fallo), self.assertRaises(ValueError):
                comprobar(log.replace(fallo, con_error))

    def test_bajada_voluntaria(self):
        for paradas in ([2], [2, 1, 0, 7, 6, 9]):
            n = len(paradas)
            log = "-ViajeLargo32\n" if n == 6 else ""
            log += f"Ciudad32 test target={n}\nboard t=24.5 station=3 index=40\n"
            for visita, sitio in enumerate(paradas, 1):
                log += f"Ciudad32 offer visit={visita} station={sitio}\n"
            log += (f"Ciudad32 request visit={n}\nCiudad32 leaving t=500.00\n"
                    f"Ciudad32 landed duration=2.20\nexit t=502.2 origin=3 stop={paradas[-1]}\n")
            for i, sitio in enumerate([-1, 3, 3, 3, 3, -1, paradas[-1], -1]):
                log += (f"Cam27 n={i} site={sitio} player={int(i!=5)} yaw={160 if i==2 else 20} "
                        f"pitch=0 view={-30 if i==7 else 0} frames={i+1} elapsed={i}.0\n")
            log += "LogExit: Exiting."
            comprobar(log)
            for fallo in ("request visit=", "offer visit=1", "landed duration=2.20", "exit t=502.2"):
                with self.subTest(n=n, fallo=fallo), self.assertRaises(ValueError):
                    comprobar(log.replace(fallo, "ausente"))

    def test_entrega_sin_abono(self):
        log = "-PruebaEntrega27\nEntrega27 PASS t=9 productos=4 saldoInicial=5 saldoFinal=5 pago=30\nLogExit: Exiting."
        with self.assertRaises(ValueError):
            comprobar(log)

    def test_paso_en_sentido_contrario(self):
        log = "-PruebaPaso27 -ConTrafico\nseconds=20.0 green=45\nLogExit: Exiting."
        comprobar(log)
        with self.assertRaises(ValueError):
            comprobar("Paso27 inicio id=77 obstaculo=78 d=27000\n" + log)
