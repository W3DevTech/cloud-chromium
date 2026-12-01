"""Hold the macOS writer lock while the process guardian owns the browser."""
import fcntl
import os
import stat
import subprocess
import sys

lock_path, *command = sys.argv[1:]
fd = os.open(lock_path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
try:
    info = os.fstat(fd)
    if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_uid != os.getuid() or info.st_mode & 0o077:
        sys.exit(1)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        sys.exit(75)
    # The guardian inherits the control pipes. This process keeps the lock fd.
    sys.exit(subprocess.call(command, close_fds=True))
finally:
    os.close(fd)
