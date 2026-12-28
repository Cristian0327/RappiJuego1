"""Verifica los caminos de superficie y las curvas de la circulación civil."""
import csv
import json
import math
import re
import unittest
from collections import defaultdict
from pathlib import Path

CITY = Path(__file__).resolve().parents[2] / "CitySimulation"


def delta(a, b):
    return (b-a+180) % 360 - 180


class Ciudad28(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.roads = defaultdict(list)
        cls.curbs = {}
        with (CITY / "Network.csv").open(encoding="utf-8-sig") as stream:
            for kind, site, *data in csv.reader(stream):
                if kind == "C":
                    x, y, angle, half = map(float, data)
                    z = math.radians(angle+90)
                    for sign in (-1, 1):
                        cls.curbs[int(site), sign] = x+sign*half*math.cos(z), y+sign*half*math.sin(z)
                if kind == "P" and int(site) not in (0, 1, 6):
                    cls.roads[int(site)].append(complex(*map(float, data[:2])))

    def test_andenes_bidireccionales(self):
        seen = set()
        for line in (CITY / "FootLinks.inl").read_text().splitlines():
            if not line.startswith("{"):
                continue
            a, sa, b, sb, count, xy = json.loads(line.rstrip(",").replace("{", "[").replace("}", "]"))
            self.assertNotEqual(a, b)
            self.assertEqual(count, len(xy))
            self.assertTrue(4 <= count <= 16)
            for curb, point in [((a, sa), xy[0]), ((b, sb), xy[-1])]:
                self.assertNotIn(curb, seen)
                self.assertLess(math.dist(self.curbs[curb], point), .01)
                seen.add(curb)
        self.assertGreaterEqual(len(seen), 202)
        self.assertGreaterEqual(len({s for s, _ in seen}), 113)

    def test_frenado_antes_de_curvas(self):
        self.assertEqual(len(self.roads), 27)
        for route, points in self.roads.items():
            n = len(points)
            vectors = [points[(i+2)%n]-points[i-2] for i in range(n)]
            raw = [math.degrees(math.atan2(v.imag, v.real)) for v in vectors]
            yaw = [a + .25*(delta(a, raw[i-1])+delta(a, raw[(i+1)%n])) for i, a in enumerate(raw)]
            angles = [abs(delta(a, yaw[(i+1)%n])) for i, a in enumerate(yaw)]
            limits = [min(1200., max(150., 9000/max(.01, k))) for k in angles]
            speed = [min(v, limits[(i+1)%n]) for i, v in enumerate(limits)]
            for i in reversed(range(2*n)):
                speed[i%n] = min(speed[i%n], math.sqrt(speed[(i+1)%n]**2+50000))
            for i, v in enumerate(speed):
                self.assertLessEqual(v*angles[i]/100, 90.01, (route, i))
                self.assertLessEqual(v**2-speed[(i+1)%n]**2, 50000.01, (route, i))

    def test_reserva_del_cruce_16(self):
        source = CITY.parent / "Plugins/BogotaCitySimulation/Source/BogotaCitySimulation/Private/BogotaCitySimulation.cpp"
        table = source.read_text(encoding="utf8").split("Approach Corner16[]=")[1].split(";")[0]
        arms = [tuple(map(int, row)) for row in re.findall(r"\{(\d+),(\d+)\.,(\d+)\.\}", table)]
        with (CITY / "Network.csv").open(encoding="utf-8-sig") as stream:
            length = 100*sum(r[:2] == ["P", "6"] for r in csv.reader(stream))
        self.assertEqual(length, 924800)
        # Los tres contactos de la envolvente exterior del bus y el regreso
        # por la misma intersección están dentro de la reserva, incluso al
        # atravesar el origen de las coordenadas de la ruta 6.
        for route, lo, hi in [(6, length-860, length+970), (6, 393390, 398600),
                              (2, 125590, 127070), (2, 129140, 131170)]:
            self.assertTrue(any(r == route and start < lo and hi < end
                                for r, start, end in arms))
        self.assertEqual(len(arms), 3)
