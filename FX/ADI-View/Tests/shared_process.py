"""Exercise a Send and receiver in different processes using the product transport."""
import subprocess
import sys
import uuid


def main():
    executable = sys.argv[1]
    token = "test-" + uuid.uuid4().hex[:16]
    with subprocess.Popen([executable, "owner", token], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True) as owner:
        try:
            if owner.stdout.readline().strip() != "ready":
                raise RuntimeError("The separate mapping owner could not start")
            for command in ("init", "send", "read"):
                subprocess.run([executable, command, token], check=True, timeout=15)
        finally:
            owner.communicate("\n", timeout=15)
        if owner.returncode:
            raise RuntimeError("The mapping owner failed on exit")
    print("Separate sender and reader preserved audio and the transport stamp.")


if __name__ == "__main__":
    main()
