"""El auditor debe recordar incluso un exceso breve entre dos informes."""
import unittest
from unittest.mock import patch

from validar_esperas import auditar


def informe(t, total, bus, n):
    return (f"Ciudad19 seconds={t}.0 green=2\n"
            f"Ciudad29 maxStill={total:.3f} busMax={bus:.3f} over60={n}\n")


class Esperas(unittest.TestCase):
    def revisar(self, texto):
        with patch("validar_esperas.auditar_ciudad", return_value=(
                {"Duración (s)": 5, "Reubicaciones remotas": 0}, [])):
            return auditar(informe(0, 0, 0, 0) + texto)[1]

    def test_limite_inclusivo(self):
        self.assertFalse(self.revisar(informe(5, 60, 60, 0)))
        self.assertTrue(self.revisar("Ciudad29 timeout t=4\n" + informe(5, 60.033, 51, 1)))

    def test_serie_incompleta_o_incoherente(self):
        for muestra in ["", informe(5, 20, 21, 0), informe(5, 5, 2, 0)*2]:
            with self.assertRaises(ValueError):
                self.revisar(muestra)
        self.assertTrue(self.revisar(informe(5, 51, 21, 0) + "Ciudad29 timeout t=4\n"))

    def test_reubicacion(self):
        for ruta, tiempo, fallo in [(6, 42, True), (9, 35, True), (9, 43, False)]:
            linea = f"Ciudad29 recycle t=50.2 id=1 route={ruta} still={tiempo}.0\n"
            self.assertEqual(bool(self.revisar(informe(5, 50, 47, 0)+linea)), fallo)
