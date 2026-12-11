Option Explicit
Dim shell, files, launcher
Set shell = CreateObject("WScript.Shell")
Set files = CreateObject("Scripting.FileSystemObject")
launcher = files.BuildPath(files.GetParentFolderName(WScript.ScriptFullName), "start_portable.bat")
shell.Environment("Process")("SUNSHINE_PORTABLE_AUTOSTART") = "1"
shell.Run Chr(34) & launcher & Chr(34), 0, False
