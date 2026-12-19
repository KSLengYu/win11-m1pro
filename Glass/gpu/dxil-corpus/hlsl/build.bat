@echo off
set DXC="C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\dxc.exe"
cd /d C:\build\dxil-corpus
if not exist out mkdir out
for %%F in (01_cs_buffer_add 02_cs_groupshared 03_cs_wave 04_cs_atomics 08_cs_alu_mix) do (
  echo === %%F cs_6_0
  %DXC% -T cs_6_0 -E main -Fo out\%%F.dxil -Fc out\%%F.ll %%F.hlsl
)
echo === 05_vs_passthrough vs_6_0
%DXC% -T vs_6_0 -E main -Fo out\05_vs_passthrough.dxil -Fc out\05_vs_passthrough.ll 05_vs_passthrough.hlsl
for %%F in (06_ps_solid 07_ps_texture) do (
  echo === %%F ps_6_0
  %DXC% -T ps_6_0 -E main -Fo out\%%F.dxil -Fc out\%%F.ll %%F.hlsl
)
echo === DONE
