"""Helpers to drive the app-test VM from the host: ssh, screenshots, keys, mouse (used from a Python session)."""
import os, subprocess, sys
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
from qmp import QMP  # noqa: E402

def qmp(osn="sl"):
    return QMP(os.path.join(ROOT, "guest", "work", "apps", osn + ".qmp"))
