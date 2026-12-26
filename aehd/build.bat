chcp 866 > nul
msbuild D:\2\AEHD\asmgen\asmgen.vcxproj /p:Configuration="Release" /p:Platform="x64" /p:WindowsTargetPlatformVersion="10.0.19041.0" /p:RuntimeLibrary="MultiThreaded"
copy /Y D:\2\AEHD\build\asmgen\x64\Release\asmgen.exe D:\2\AEHD\build\asmgen\x64\Debug\asmgen.exe
rem msbuild D:\2\AEHD\aehd\aehd.vcxproj /p:Configuration="Debug" /p:Platform="x64" /p:WindowsTargetPlatformVersion="10.0.19041.0"
msbuild D:\2\AEHD\aehd\aehd.vcxproj /p:Configuration="Release" /p:Platform="x64" /p:WindowsTargetPlatformVersion="10.0.19041.0"

@copy /Y D:\2\AEHD\Release\aehd.cer d:\Share\aehd.cer
@copy /Y D:\2\AEHD\Release\aehd.pdb d:\Share\aehd.pdb
@copy /Y D:\2\AEHD\Release\aehd.sys d:\Share\aehd.sys

