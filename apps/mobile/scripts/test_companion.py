import base64
import unittest
from unittest.mock import patch
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
from companion import Phone, ec, hashes


class CompanionTests(unittest.TestCase):
    def setUp(self):
        self.commands = []
        self.phone = Phone(self.desktop, self.commands.append)
        self.key = ec.generate_private_key(ec.SECP256R1())
        public = self.key.public_key().public_bytes(Encoding.X962, PublicFormat.UncompressedPoint)
        self.invite = self.phone.invite
        self.token = self.phone.handle(self.invite, {"op": "pair", "key": base64.b64encode(public)})["token"]

    def desktop(self, command):
        self.commands.append(command)
        if command["op"] == "status":
            return {"agents": [], "asks": [{"id": "ask-1"}]}
        return {}

    def request(self, op, **args):
        return self.phone.handle(self.token, dict(op=op, **args))

    def proof(self):
        challenge = self.request("status")["asks"][0]["challenge"]
        return base64.b64encode(self.key.sign(challenge.encode(), ec.ECDSA(hashes.SHA256())))

    def test_once(self):
        proof = self.proof()
        self.request("allow", id="ask-1", proof=proof)
        self.assertEqual(self.commands[-1], {"op": "allow", "id": "ask-1"})
        self.assertNotIn("challenge", self.request("status")["asks"][0])
        with self.assertRaises(KeyError):
            self.request("allow", id="ask-1", proof=proof)

    def test_stale(self):
        proof = self.proof()
        self.request("status")
        with self.assertRaises(InvalidSignature):
            self.request("allow", id="ask-1", proof=proof)
        with patch("companion.time.monotonic", return_value=0):
            proof = self.proof()
        with patch("companion.time.monotonic", return_value=91), self.assertRaises(ValueError):
            self.request("allow", id="ask-1", proof=proof)

    def test_scope(self):
        with self.assertRaises(ValueError):
            self.phone.handle(self.invite, {"op": "pair"})
        for url in ["--debug", "file:///etc", "https://a@b", "javascript:alert(1)"]:
            with self.assertRaises(ValueError):
                self.request("send", url=url)
        self.request("send", url="https://example.org")
        self.assertEqual(self.commands[-1], "https://example.org")
        self.request("forget")
        with self.assertRaises(ValueError):
            self.request("status")
