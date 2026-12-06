"""Look up a publisher across process boundaries and reclaim it after abrupt exit."""
import subprocess
import sys
import uuid


def main():
    host = "test-" + uuid.uuid4().hex
    common = dict(stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    with subprocess.Popen([sys.argv[1], "send", host], **common) as send:
        try:
            if send.stdout.readline().strip() != "ready":
                raise RuntimeError("Send registration failed")
            with subprocess.Popen([sys.argv[1], "watch", host], **common) as watch:
                try:
                    if watch.stdout.readline().strip() != "ready":
                        raise RuntimeError("Reader did not find the live Send")
                    send.kill()
                    send.wait(timeout=5)
                    watch.communicate("\n", timeout=5)
                    if watch.returncode:
                        raise RuntimeError("Reader failed to retire the crashed Send")
                finally:
                    if watch.poll() is None:
                        watch.kill()
        finally:
            if send.poll() is None:
                send.kill()


if __name__ == "__main__":
    main()
