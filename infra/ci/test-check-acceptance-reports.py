"""Regression cases for scanning private fixture values before artifact upload."""
from hashlib import sha256
import json
import os
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch

checker = runpy.run_path(str(Path(__file__).with_name("check-acceptance-reports.py")))


class AcceptanceReportsTest(unittest.TestCase):
    def test_scans_offline_and_stages_only_approved_files(self):
        value = b"9c01f7ea-efc2-42de-8221-9965080ff511"
        with tempfile.TemporaryDirectory() as directory, patch.dict(os.environ, RUNNER_TEMP=""):
            temp = Path(directory)
            os.environ["RUNNER_TEMP"] = directory
            (temp / "worker-credential-fingerprints.json").write_text(json.dumps([
                [len(value), sha256(value).hexdigest()]
            ]))
            report = temp / "native-viewer-latency.json"
            report.write_bytes(b'{"accidentalField":"prefix' + value + b'suffix"}')
            with self.assertRaisesRegex(SystemExit, "Worker credential"):
                checker["stage_reports"]()
            staged = temp / "checked-acceptance-reports"
            self.assertFalse(staged.exists())
            report.write_bytes(b'{"phases":[]}')
            checker["stage_reports"]()
            self.assertEqual(list(staged.iterdir()), [staged / report.name])
            self.assertEqual((staged / report.name).read_bytes(), report.read_bytes())

    def test_structured_credentials_and_private_key_headers(self):
        for value in (b"eyJabcdef.eyJefghi.abcdef", b"PrivateKey = example",
                      b"-----BEGIN OPENSSH PRIVATE KEY-----", b"ghp_" + b"x" * 36):
            with self.subTest(value=value), self.assertRaises(SystemExit):
                checker["check"](value, [])

    def test_route_proof_is_staged_and_rejected_when_it_contains_a_fixture_secret(self):
        value = b"9c01f7ea-efc2-42de-8221-9965080ff511"
        with tempfile.TemporaryDirectory() as directory, patch.dict(os.environ):
            temp = Path(directory)
            os.environ["RUNNER_TEMP"] = directory
            report = temp / "network-route-proof.tsv"
            report.write_text(
                "checkpoint\tpeer\troute_interface\tubuntu_ssh_source\ttls_health\n"
                "preflight\t10.219.198.2\tutun4\t10.219.198.3\tpending\n"
                "route-after-switch\t10.219.198.2\tutun5\tunavailable\tpending\n"
                "remote-source-after\t10.219.198.2\tutun5\t10.219.198.4\tpending\n"
                "alternate-tls\t10.219.198.2\tutun5\t10.219.198.4\tpass\n"
            )
            checker["stage_reports"]()
            staged = temp / "checked-acceptance-reports" / report.name
            self.assertEqual(staged.read_bytes(), report.read_bytes())
            staged.unlink()
            report.write_bytes(report.read_bytes() + value + b"\n")
            (temp / "worker-credential-fingerprints.json").write_text(json.dumps([
                [len(value), sha256(value).hexdigest()]
            ]))
            with self.assertRaisesRegex(SystemExit, "Worker credential"):
                checker["stage_reports"]()


if __name__ == "__main__":
    unittest.main()
