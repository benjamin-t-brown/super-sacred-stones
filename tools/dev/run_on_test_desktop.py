"""Run a command on the hidden 'fe8-tests' Windows desktop inside a kill-on-close job.

Everything the command starts inherits the hidden desktop, so game/emulator
windows never appear on the user's screen. Killing this launcher kills the
whole tree. Usage: python run_on_test_desktop.py <exe> [args...]
"""
import ctypes
import os
import subprocess
import sys
from ctypes import wintypes

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel = ctypes.WinDLL("kernel32", use_last_error=True)
user32.CreateDesktopW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_void_p,
                                  wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
user32.CreateDesktopW.restype = wintypes.HANDLE
kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
kernel.CreateJobObjectW.restype = wintypes.HANDLE
kernel.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
kernel.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
kernel.GetStdHandle.restype = wintypes.HANDLE
kernel.CreateProcessW.argtypes = [wintypes.LPCWSTR, wintypes.LPWSTR, ctypes.c_void_p, ctypes.c_void_p,
                                  wintypes.BOOL, wintypes.DWORD, ctypes.c_void_p, wintypes.LPCWSTR,
                                  ctypes.c_void_p, ctypes.c_void_p]
kernel.ResumeThread.argtypes = [wintypes.HANDLE]
kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]


class StartupInfo(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("reserved", wintypes.LPWSTR), ("desktop", wintypes.LPWSTR),
                ("title", wintypes.LPWSTR), ("x", wintypes.DWORD), ("y", wintypes.DWORD),
                ("x_size", wintypes.DWORD), ("y_size", wintypes.DWORD), ("x_chars", wintypes.DWORD),
                ("y_chars", wintypes.DWORD), ("fill", wintypes.DWORD), ("flags", wintypes.DWORD),
                ("show", wintypes.WORD), ("reserved2_size", wintypes.WORD), ("reserved2", ctypes.c_void_p),
                ("stdin", wintypes.HANDLE), ("stdout", wintypes.HANDLE), ("stderr", wintypes.HANDLE)]


class ProcessInfo(ctypes.Structure):
    _fields_ = [("process", wintypes.HANDLE), ("thread", wintypes.HANDLE),
                ("pid", wintypes.DWORD), ("tid", wintypes.DWORD)]


class BasicLimits(ctypes.Structure):
    _fields_ = [("process_time", ctypes.c_longlong), ("job_time", ctypes.c_longlong),
                ("flags", wintypes.DWORD), ("min_working", ctypes.c_size_t),
                ("max_working", ctypes.c_size_t), ("processes", wintypes.DWORD),
                ("affinity", ctypes.c_size_t), ("priority", wintypes.DWORD), ("scheduling", wintypes.DWORD)]


class ExtendedLimits(ctypes.Structure):
    _fields_ = [("basic", BasicLimits), ("io_counters", ctypes.c_ulonglong * 6), ("memory", ctypes.c_size_t * 4)]


NAME = "fe8-tests"
desktop = user32.CreateDesktopW(NAME, None, None, 0, 0x10000000, None)
if not desktop:
    sys.exit(f"CreateDesktop failed: {ctypes.get_last_error()}")
job = kernel.CreateJobObjectW(None, None)
limits = ExtendedLimits()
limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
kernel.SetInformationJobObject(job, 9, ctypes.byref(limits), ctypes.sizeof(limits))
info = StartupInfo(cb=ctypes.sizeof(StartupInfo), desktop=NAME, flags=0x100,
                   stdin=kernel.GetStdHandle(-10), stdout=kernel.GetStdHandle(-11), stderr=kernel.GetStdHandle(-12))
proc = ProcessInfo()
env = dict(os.environ, FE8_TEST_DESKTOP=NAME)  # the harness runner is already on the hidden desktop
block = ctypes.create_unicode_buffer("".join(f"{k}={v}\0" for k, v in env.items()) + "\0")
if not kernel.CreateProcessW(None, ctypes.create_unicode_buffer(subprocess.list2cmdline(sys.argv[1:])), None, None,
                             True, 0x4 | 0x400, block, os.getcwd(), ctypes.byref(info), ctypes.byref(proc)):
    sys.exit(f"CreateProcess failed: {ctypes.get_last_error()}")
kernel.AssignProcessToJobObject(job, proc.process)
kernel.ResumeThread(proc.thread)
while kernel.WaitForSingleObject(proc.process, 500) == 0x102:
    pass
code = wintypes.DWORD()
kernel.GetExitCodeProcess(proc.process, ctypes.byref(code))
sys.exit(code.value)
