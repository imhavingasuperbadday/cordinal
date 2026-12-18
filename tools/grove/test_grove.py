import json
import os
from pathlib import Path
from threading import Thread
import unittest
from unittest.mock import patch
from urllib.request import Request, urlopen
from urllib.error import HTTPError
import zlib
import grove


def var(n):
    return bytes([n]) if n < 128 else bytes([128 | (n & 127)]) + var(n >> 7)


def block(s):
    return var(len(s)) + s


def library(total=712086, duplicate=False):
    data = b"CDLB" + bytes([2, 0, 0, 0]) + var(1) + block(b"ignore.mp3")
    data += var(1) + var(0) + var(1) + var(5199) + bytes(31)
    data += var(1) + var(0) + block(b"mix") + block(b"") + var(1) + var(0)
    data += var(77) + block(b"unknown")
    if total is not None:
        section = var(1) + var(total) + bytes(4) + var(1) + var(2) + var(4)
        section += var(1) + var(2) + var(1) + var(1) + var(700)
        data += (var(2) + block(section)) * (2 if duplicate else 1)
    return data + var(12) + block(zlib.crc32(data).to_bytes(4, "little")) + var(0)


class Checks(unittest.TestCase):
    def test_sections(self):
        self.assertEqual(grove.read_points(library()), 712086)
        self.assertEqual(grove.read_points(library(None)), 0)
        self.assertEqual(grove.read_points(library(0)), 0)

    def test_bad_input(self):
        data = library()
        for corrupt in [data[:i] for i in range(len(data))] + [
            data + b"0", data.replace(b"mix", b"mix"[:2] + b"z"),
            library(1, True), data[:8] + b"\xff" * 11, library(1 << 54)
        ]:
            with self.assertRaises(ValueError):
                grove.read_points(corrupt)

    def test_location(self):
        with patch.dict(os.environ, {"CORDINAL_DATA": "sample"}):
            self.assertEqual(grove.library(), Path("sample/library.cdb"))
        with patch.dict(os.environ, {"CORDINAL_DATA": "", "XDG_DATA_HOME": "linux", "APPDATA": "windows"}):
            base = "windows" if os.name == "nt" else "linux"
            self.assertEqual(grove.library(), Path(base + "/cordinal/library.cdb"))

    def test_local_only(self):
        with grove.Grove(Path("not-a-library"), 0) as server:
            worker = Thread(target=server.serve_forever)
            worker.start()
            try:
                self.assertEqual(server.server_address[0], "127.0.0.1")
                with urlopen(server.url, timeout=3) as response:
                    page = response.read()
                    self.assertIn(b"Cardinal Grove", page)
                    self.assertNotIn(b"import * as T", page)
                    self.assertNotIn(b"SCRIPT_HERE", page)
                    self.assertNotIn(b"MP3_HERE", page)
                request = Request(server.url + "points", headers={"X-Grove": "1"})
                with patch.object(grove, "snapshot", side_effect=[515, 739, ValueError()]):
                    for v in (515, 739, None):
                        with urlopen(request, timeout=3) as response:
                            self.assertEqual(json.load(response), {"centi": v})
                for url in [server.url + "library.cdb", server.url + "points",
                            Request(server.url, headers={"Host": "example.org"})]:
                    with self.assertRaises(HTTPError) as caught:
                        urlopen(url, timeout=3)
                    caught.exception.close()
            finally:
                server.shutdown()
                worker.join()

    def test_forecast(self):
        import shutil
        import subprocess
        if not shutil.which("node"):
            self.skipTest("Node is needed to exercise the weather adapter")
        source = Path(grove.__file__).with_name("weather.js").read_text(encoding="utf-8")
        checks = """
const assert = require('node:assert/strict')
const t = Date.now()
const values = {time:t / 1000, temperature_2m:8, precipitation:0, snowfall:0, weather_code:0,
                cloud_cover:0, wind_speed_10m:15, snow_depth:0}
const parse = changes => parseWeather({...values, ...changes}, t)
assert.equal(parse({}).name,'Clear')
assert.equal(parse({weather_code:63, precipitation:1}).snow,false)
assert.equal(parse({weather_code:71, temperature_2m:-3}).groundSnow,true)
assert.equal(parse({weather_code:45}).fog,true)
assert.equal(parse({weather_code:95}).storm,true)
assert.throws(()=>parse({time:0}))
assert.throws(()=>parse({precipitation:null}))
"""
        subprocess.run(["node", "-"], input=("const $ = () => ({})\n" + source + checks).encode(),
                       check=True, timeout=15)
