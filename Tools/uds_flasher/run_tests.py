"""统一软件测试入口：记录本轮结果和源文件哈希，不操作真实CAN/Flash。"""
import hashlib
import json
import sys
import unittest
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def main():
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S_%fZ")
    folder = ROOT / "records" / f"software_{stamp}"
    folder.mkdir(parents=True)
    suite = unittest.defaultTestLoader.discover(str(ROOT / "tests"), top_level_dir=str(ROOT))
    with (folder / "tests.log").open("w", encoding="utf-8") as log:
        result = unittest.TextTestRunner(stream=log, verbosity=2).run(suite)
    sources = sorted(ROOT.glob("flasher/*.py")) + sorted(ROOT.glob("tests/*.py")) + [
        ROOT / "uds_flasher.py", ROOT / "uds_flasher_gui.py", ROOT / "start_gui.cmd",
        ROOT / "config/usbcan2.json", ROOT / "analyze_log.py", ROOT / "verify.ps1",
        ROOT / "build_release.ps1", ROOT / "verify_release.ps1", ROOT / "PORTABLE_README.md",
        Path(__file__),
    ]
    report = {"kind": "pc-software-and-python-ecu-model", "python": sys.version,
              "tests_run": result.testsRun, "failures": len(result.failures),
              "errors": len(result.errors), "skipped": len(result.skipped),
              "passed": result.wasSuccessful(), "real_c_boot_executed_in_this_suite": False,
              "hardware_validated": False, "actual_app_execution_verified": False,
              "sources": {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest() for path in sources}}
    (folder / "result.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Tests={result.testsRun} Failures={len(result.failures)} Errors={len(result.errors)} Skipped={len(result.skipped)}")
    print(folder)
    if not result.wasSuccessful():
        print((folder / "tests.log").read_text(encoding="utf-8"))
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main())
