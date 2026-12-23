@echo off
rem SPDX-License-Identifier: MIT
rem C:\g6d\svc.cmd: service g6dsys ImagePath. The SCM ends a process that never reports RUNNING, so the
rem monitor runs detached.
start "" /b C:\Windows\System32\cmd.exe /c C:\g6d\sys.cmd
exit /b 0
