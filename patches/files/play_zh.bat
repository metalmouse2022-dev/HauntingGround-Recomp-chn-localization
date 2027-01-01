@echo off
rem 狂城丽影 PC 静态重编译中文版启动脚本（全相对路径，无需手动指定）
rem 前置文件均位于 exe 同目录：iso\ (硬链接镜像), zh_cn\ (字体与 dict.tsv), SDL2.dll/SDL3.dll/libwinpthread-1.dll
cd /d "%~dp0"
set "PATH=%~dp0;%PATH%"
if not defined HG_GAME_DIR set "HG_GAME_DIR=iso"
if not defined HG_ZH_DICT set "HG_ZH_DICT=zh_cn/dict.tsv"
if not defined HG_ZH_FONT set "HG_ZH_FONT=zh_cn/HarmonyOS_Sans_SC_Medium.ttf"
if not defined HG_GSVK set "HG_GSVK=1"
if not defined HG_ZH_DBG set "HG_ZH_DBG=1"
if not defined HG_PADPLAY if not defined HG_PADREC set "HG_PADREC=off"
if /i "%HG_PADREC%"=="off" set "HG_PADREC="
hgboot.exe -q %* > play_zh.log 2>&1
