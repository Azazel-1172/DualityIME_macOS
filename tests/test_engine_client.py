"""The input method's pipe client while the engine may still be loading (#92, cpp/tip/engine_client.cpp):
cpp/tools/engine_client_test.cpp times calls against a fake engine on a pipe of its own - a first reply late on a fresh
connection is waited for, a later one is not, a stuck engine costs one long wait in 10 s, a busy pipe is waited for.
Runs the built sz_pipetest (make trace); without it the test is skipped and says so. (The end-to-end tests cannot
make a connection's first request a key: code-reviewer findings #297.)"""
import os
import subprocess
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "macos", "build", "sz_pipetest")


class EngineClientTest(unittest.TestCase):
    def test_the_waits(self):
        if not os.path.exists(EXE):
            self.skipTest("cpp\\build.cmd first: no " + EXE)
        out = subprocess.run([EXE], capture_output=True, timeout=120)
        text = out.stdout.decode("utf-8", "replace")
        self.assertEqual(out.returncode, 0, text)
        self.assertIn("all passed", text)
        self.assertNotIn("FAIL", text)


if __name__ == "__main__":
    unittest.main()
