# SPDX-License-Identifier: MPL-2.0
"""tools/fetch-amiga-assets.sh against a local stand-in for the bucket.

The values used here are made up and go to localhost only. The secret is drawn
at random for every run, so that the test of "no value appears in the output"
cannot pass by accident and the file holds no secret-like literal. The tests check
what the script does with them: the request it signs, the hash it insists on, and
that no value appears in anything it prints.
"""
import hashlib
import http.server
import os
from pathlib import Path
import secrets
import subprocess  # nosec B404 - the repository's own script, no shell
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools/fetch-amiga-assets.sh"
KEY_ID = "TESTKEYIDVALUE"
SECRET = secrets.token_urlsafe(24)
CONTENT = b"not a ROM, only bytes for the test\n" * 40
SHA = hashlib.sha256(CONTENT).hexdigest()
OBJECT_KEY = f"kickstart/test-{SHA}.rom"


class Bucket(http.server.BaseHTTPRequestHandler):
    requests = []
    body = CONTENT

    def do_GET(self):  # noqa: N802 - the name http.server calls
        type(self).requests.append((self.path, dict(self.headers)))
        if self.path != f"/bucket/{OBJECT_KEY}":
            self.send_response(404)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(type(self).body)))
        self.end_headers()
        self.wfile.write(type(self).body)

    def log_message(self, *args):
        pass


class FetchTests(unittest.TestCase):
    def setUp(self):
        Bucket.requests = []
        Bucket.body = CONTENT
        self.server = http.server.HTTPServer(("127.0.0.1", 0), Bucket)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.pins = self.root / "pins"
        self.pins.write_text(f"# test\n{SHA}  {OBJECT_KEY}  test.rom\n", encoding="ascii")
        self.dest = self.root / "dest"
        self.env = {**{k: v for k, v in os.environ.items() if not k.startswith("BFS_ASSETS")},
                    "BFS_ASSETS_PINS": str(self.pins), "BFS_ASSETS_ALLOW_HTTP": "1",
                    "BFS_ASSETS_S3_ENDPOINT": f"http://127.0.0.1:{self.server.server_port}",
                    "BFS_ASSETS_S3_BUCKET": "bucket", "BFS_ASSETS_S3_ACCESS_KEY_ID": KEY_ID,
                    "BFS_ASSETS_S3_SECRET_ACCESS_KEY": SECRET, "BFS_ASSETS_S3_REGION": "fsn1"}

    def run_script(self, *args, env=None):
        return subprocess.run(["/bin/bash", str(SCRIPT), *args], env=env or self.env,  # nosec B603
                              capture_output=True, text=True, check=False)

    def test_check_reports_a_missing_variable_by_name_and_exits_3(self):
        env = dict(self.env)
        del env["BFS_ASSETS_S3_SECRET_ACCESS_KEY"]
        env["BFS_ASSETS_S3_BUCKET"] = ""
        done = self.run_script("--check", env=env)
        self.assertEqual(done.returncode, 3)
        self.assertIn("BFS_ASSETS_S3_SECRET_ACCESS_KEY", done.stdout)
        self.assertIn("BFS_ASSETS_S3_BUCKET", done.stdout)
        self.assertNotIn(KEY_ID, done.stdout + done.stderr)

    def test_check_with_everything_set_exits_0(self):
        self.assertEqual(self.run_script("--check").returncode, 0)

    def test_fetch_without_configuration_exits_3_and_writes_nothing(self):
        done = self.run_script(str(self.dest), env={"PATH": os.environ["PATH"]})
        self.assertEqual(done.returncode, 3)
        self.assertFalse(self.dest.exists())

    def test_fetch_signs_the_request_and_verifies_the_hash(self):
        done = self.run_script(str(self.dest))
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual((self.dest / "test.rom").read_bytes(), CONTENT)
        self.assertEqual(len(Bucket.requests), 1)
        path, headers = Bucket.requests[0]
        self.assertEqual(path, f"/bucket/{OBJECT_KEY}")
        authorization = headers.get("Authorization", "")
        self.assertTrue(authorization.startswith("AWS4-HMAC-SHA256 Credential=" + KEY_ID + "/"),
                        authorization)
        self.assertIn("/fsn1/s3/aws4_request", authorization)
        self.assertEqual(headers.get("x-amz-content-sha256"), "UNSIGNED-PAYLOAD")
        self.assertNotIn(SECRET, authorization)
        self.assertEqual(list(self.dest.glob("*.partial")), [])

    def test_no_value_appears_in_the_output(self):
        done = self.run_script(str(self.dest))
        for value in (KEY_ID, SECRET):
            self.assertNotIn(value, done.stdout + done.stderr)

    def test_the_region_defaults_to_the_first_label_of_the_endpoint_host(self):
        env = dict(self.env)
        del env["BFS_ASSETS_S3_REGION"]
        self.run_script(str(self.dest), env=env)
        authorization = Bucket.requests[0][1].get("Authorization", "")
        self.assertIn("/127/s3/aws4_request", authorization)  # the first label of 127.0.0.1

    def test_a_file_with_another_hash_is_deleted_and_refused(self):
        Bucket.body = CONTENT + b"x"
        done = self.run_script(str(self.dest))
        self.assertEqual(done.returncode, 1)
        self.assertFalse((self.dest / "test.rom").exists())
        self.assertEqual(list(self.dest.glob("*")), [])
        self.assertNotIn(SECRET, done.stdout + done.stderr)

    def test_a_missing_object_fails_without_leaving_a_file(self):
        self.pins.write_text(f"{SHA}  kickstart/absent-{SHA}.rom  test.rom\n", encoding="ascii")
        done = self.run_script(str(self.dest))
        self.assertEqual(done.returncode, 1)
        self.assertEqual(list(self.dest.glob("*")), [])

    def test_a_verified_file_is_not_fetched_again(self):
        self.run_script(str(self.dest))
        self.run_script(str(self.dest))
        self.assertEqual(len(Bucket.requests), 1)

    def test_a_wrong_file_in_the_destination_is_replaced(self):
        self.dest.mkdir()
        (self.dest / "test.rom").write_bytes(b"stale")
        self.assertEqual(self.run_script(str(self.dest)).returncode, 0)
        self.assertEqual((self.dest / "test.rom").read_bytes(), CONTENT)

    def test_an_unpinned_name_is_refused(self):
        self.assertEqual(self.run_script(str(self.dest), "other.rom").returncode, 2)
        self.assertEqual(Bucket.requests, [])

    def test_unsafe_names_are_refused(self):
        self.assertEqual(self.run_script(str(self.dest), "../escape").returncode, 2)

    def test_http_needs_the_explicit_test_switch(self):
        env = dict(self.env)
        del env["BFS_ASSETS_ALLOW_HTTP"]
        self.assertEqual(self.run_script(str(self.dest), env=env).returncode, 2)
        self.assertEqual(Bucket.requests, [])

    def test_the_real_pins_file_is_well_formed(self):
        lines = [line.split() for line in (ROOT / "tools/amiga-assets.pins").read_text().splitlines()
                 if line.strip() and not line.startswith("#")]
        self.assertTrue(lines)
        for sha, key, name in lines:
            self.assertRegex(sha, r"^[0-9a-f]{64}$")
            self.assertIn(sha, key, "the SHA-256 belongs in the object key")
            self.assertRegex(name, r"^[A-Za-z0-9._-]+$")


if __name__ == "__main__":
    unittest.main()
