@echo off
rem SPDX-License-Identifier: MIT
rem C:\g6w\extra.cmd (J804): started by mon.cmd. A steady present load for the flip/vblank counters.
ping -n 30 127.0.0.1 > nul
if exist C:\g6w\g6kmt.exe if exist C:\g6w\kmt.on C:\g6w\g6kmt.exe
start "" C:\g6w\g6anim.exe
