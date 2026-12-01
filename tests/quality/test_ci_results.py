# SPDX-License-Identifier: MPL-2.0
import json
import os
from pathlib import Path
# Exercise the actual fixed repository script without a shell command string.
import subprocess  # nosec B404
import unittest

ROOT = Path(__file__).resolve().parents[2]
JOBS = ("commit-hygiene", "coverage", "fault-corruption-qualification", "fuse-conformance",
        "host-tests", "integration-test", "kickstart-lane", "linux-build", "morphos-build",
        "quality", "sanitizers", "static-analysis")
# The optional lane may be skipped (a fork, or its condition); every other job must succeed.
OPTIONAL = "kickstart-lane"


class AggregateGateTests(unittest.TestCase):
    def check(self, results):
        return subprocess.run(["/bin/bash", str(ROOT / "tools/check-ci-results.sh")],  # nosec B603
                              env={**os.environ, "NEEDS": json.dumps(results)},
                              capture_output=True, check=False).returncode

    def test_all_required_jobs_pass(self):
        self.assertEqual(self.check({job: {"result": "success"} for job in JOBS}), 0)

    def test_missing_and_extra_jobs_fail(self):
        for omitted in JOBS:
            self.assertEqual(self.check({job: {"result": "success"}
                                         for job in JOBS if job != omitted}), 1)
        self.assertEqual(self.check({}), 1)
        jobs = {job: {"result": "success"} for job in JOBS}
        jobs["unexpected"] = {"result": "success"}
        self.assertEqual(self.check(jobs), 1)

    def test_each_nonpassing_state_fails(self):
        for job in JOBS:
            for state in ("failure", "cancelled", "skipped", None):
                if job == OPTIONAL and state == "skipped":
                    continue
                with self.subTest(job=job, state=state):
                    jobs = {name: {"result": "success"} for name in JOBS}
                    jobs[job] = {"result": state}
                    self.assertEqual(self.check(jobs), 1)

    def test_the_optional_lane_may_be_skipped_but_never_fail(self):
        jobs = {name: {"result": "success"} for name in JOBS}
        jobs[OPTIONAL] = {"result": "skipped"}
        self.assertEqual(self.check(jobs), 0)
        for state in ("failure", "cancelled", None):
            jobs[OPTIONAL] = {"result": state}
            self.assertEqual(self.check(jobs), 1, state)

    def test_skipping_a_required_job_is_not_the_same_exception(self):
        jobs = {name: {"result": "success"} for name in JOBS}
        jobs["integration-test"] = {"result": "skipped"}
        jobs[OPTIONAL] = {"result": "skipped"}
        self.assertEqual(self.check(jobs), 1)


if __name__ == "__main__":
    unittest.main()
