#!/bin/bash
# QEMU smoke fixture for Bash's script-file mode.
echo bash_script_mode_ok
touch /persist/bash-c-script-ok
exec /bin/hello.elf
