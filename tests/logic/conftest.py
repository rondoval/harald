# SPDX-License-Identifier: MPL-2.0
"""The logic tier's fixture: LogicCore run on a script of steps, under vamos (the m68k build, the
gate) and natively (the host build with its sanitizers). Every test runs both ways."""
from __future__ import annotations

import subprocess
from pathlib import Path

import pytest
from emu68test import results, vamos

from support import Step

TESTS = Path(__file__).resolve().parents[1]
VOLUME = "work"             # the test's own drawer, as the m68k program names it
TIMEOUT_S = 60


def runner(request, tmp_path, program_name: str):
    """run(*steps) -> the state after each step, of the logic program @program_name run on a script of the steps
    under vamos or natively, as the fixture's parameter says. '{dir}' in a step stands for the test's own
    drawer, run.dir, where a test puts the files its steps name."""
    native_program = TESTS / ".host" / program_name

    def native(script: Path) -> vamos.Run:
        if not native_program.is_file():
            pytest.skip(f"missing: {native_program} is not built (run.sh host builds it)")
        done = subprocess.run([str(native_program), f"@{script.name}"], cwd=script.parent, capture_output=True,
                              text=True, timeout=TIMEOUT_S)
        result = results.parse(done.stdout, done.returncode)
        assert result.verdict is not None, f"no verdict, rc {done.returncode}: {done.stderr.strip()[-2000:]}"
        return vamos.Run(result, done.stderr)

    def run(*steps: str) -> list[Step]:
        prefix = f"{VOLUME}:" if request.param == "vamos" else ""
        script = tmp_path / "script"
        script.write_text("".join(step.replace("{dir}", prefix) + "\n" for step in steps))
        if request.param == "vamos":
            program = request.getfixturevalue("logic_program")(program_name)
            found = program.run(f"@{VOLUME}:script", volumes={VOLUME: tmp_path}).steps()
        else:
            found = native(script).steps()
        assert len(found) == len(steps)
        return [Step(facts) for facts in found]

    run.dir = tmp_path
    return run


@pytest.fixture(params=["vamos", "native"])
def core(request, tmp_path):
    """LogicCore: run(*steps) -> the state after each step."""
    return runner(request, tmp_path, "LogicCore")


@pytest.fixture(params=["vamos", "native"])
def transport(request, tmp_path):
    """run(*steps) on LogicTransport: btuart.device's framer and packet ring."""
    return runner(request, tmp_path, "LogicTransport")


@pytest.fixture(params=["vamos", "native"])
def bonds(request, tmp_path):
    """LogicBonds: run(*steps) -> the state after each step."""
    return runner(request, tmp_path, "LogicBonds")


@pytest.fixture(params=["vamos", "native"])
def words(request, tmp_path):
    """LogicWords: run(*steps) -> what each step printed."""
    return runner(request, tmp_path, "LogicWords")


@pytest.fixture(params=["vamos", "native"])
def crypto(request, tmp_path):
    """LogicCrypto: run(*steps) -> what each step printed."""
    return runner(request, tmp_path, "LogicCrypto")


@pytest.fixture(params=["vamos", "native"])
def sbc(request, tmp_path):
    """LogicSbc: run(*steps) -> what each step printed."""
    return runner(request, tmp_path, "LogicSbc")


@pytest.fixture(params=["vamos", "native"])
def player(request, tmp_path):
    """LogicPlayer: run(*steps) -> the state after each step, as PlayerStep."""
    from playersupport import PlayerStep

    run = runner(request, tmp_path, "LogicPlayer")

    def steps(*script: str) -> list[PlayerStep]:
        return [PlayerStep(step) for step in run(*script)]

    steps.dir = run.dir
    return steps


@pytest.fixture(params=["vamos", "native"])
def remote(request, tmp_path):
    """LogicRemote: run(*steps) -> the state after each step, as RemoteStep."""
    from remotesupport import RemoteStep

    run = runner(request, tmp_path, "LogicRemote")

    def steps(*script: str) -> list[RemoteStep]:
        return [RemoteStep(step) for step in run(*script)]

    steps.dir = run.dir
    return steps


@pytest.fixture(params=["vamos", "native"])
def service(request, tmp_path):
    """LogicService: run(*steps) -> the state after each step, as ServiceStep."""
    from servicesupport import ServiceStep

    run = runner(request, tmp_path, "LogicService")

    def steps(*script: str) -> list[ServiceStep]:
        return [ServiceStep(step) for step in run(*script)]

    steps.dir = run.dir
    return steps


@pytest.fixture(params=["vamos", "native"])
def avdtp(request, tmp_path):
    """LogicAvdtp: run(*steps) -> the state after each step, as AvdtpStep."""
    from avdtpsupport import AvdtpStep

    run = runner(request, tmp_path, "LogicAvdtp")

    def steps(*script: str) -> list[AvdtpStep]:
        return [AvdtpStep(step) for step in run(*script)]

    steps.dir = run.dir
    return steps


@pytest.fixture(params=["vamos", "native"])
def hid(request, tmp_path):
    """LogicHid: run(*steps) -> the state after each step, as HidStep."""
    from hidsupport import HidStep

    run = runner(request, tmp_path, "LogicHid")

    def steps(*script: str) -> list[HidStep]:
        return [HidStep(step) for step in run(*script)]

    steps.dir = run.dir
    return steps
