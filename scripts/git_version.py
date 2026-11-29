# Embed `git describe` into the firmware as FW_VERSION.
import subprocess
Import("env")  # noqa: F821  (provided by PlatformIO/SCons)


def git_version():
    try:
        return subprocess.check_output(
            ["git", "describe", "--tags", "--always", "--dirty"],
            cwd=env["PROJECT_DIR"], stderr=subprocess.DEVNULL,  # noqa: F821
        ).decode().strip()
    except Exception:
        return "nogit"


v = git_version()
print("FW_VERSION =", v)
env.Append(CPPDEFINES=[("FW_VERSION", '\\"%s\\"' % v)])  # noqa: F821
