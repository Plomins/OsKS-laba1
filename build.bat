@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
rc.exe /nologo /fo "OsKS laba6.res" "OsKS laba6.rc"
cl.exe /utf-8 /std:c++20 /O2 /EHsc /MT /nologo /D_UNICODE /DUNICODE "OsKS laba6.cpp" "OsKS laba6.res" /link /OUT:"OsKS laba6.exe" /SUBSYSTEM:WINDOWS user32.lib comctl32.lib gdi32.lib advapi32.lib
