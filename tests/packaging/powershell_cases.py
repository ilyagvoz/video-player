"""Many short runs of PowerShell scripts, in one PowerShell.

A PowerShell takes about half a second of the processor to start and to
compile its own commands, far more than a case of these tests needs. So the
cases of a test share one, each in a runspace of its own: its variables,
functions and preferences start new, as in a PowerShell of its own, and end
with it. The environment, which a process has only one of, is put back
after each case. Written for PowerShell 7 and Windows PowerShell 5.1.
"""

import json
import os
import subprocess
import tempfile

# What a case writes (output, Write-Host, warnings, errors) goes to its
# file, in order, then the error that stopped it, if one did.
DRIVER = r"""
param([string]$List)
$ErrorActionPreference = 'Stop'
$utf8 = New-Object System.Text.UTF8Encoding $false
$start = @{}
foreach ($e in Get-ChildItem Env:) { $start[$e.Name] = $e.Value }
foreach ($case in @(([System.IO.File]::ReadAllText($List, $utf8) | ConvertFrom-Json).cases)) {
    foreach ($v in $case.env.PSObject.Properties) { [Environment]::SetEnvironmentVariable($v.Name, $v.Value) }
    $ps = [PowerShell]::Create()
    try {
        try {
            $said = @($ps.AddScript('& { try { ' + $case.command + ' } catch { $_ } } *>&1 | Out-String -Stream -Width 4000').Invoke())
        } catch {
            $said = @($_.Exception.ToString())
        }
        [System.IO.File]::WriteAllText($case.out, (($said + '') -join "`n"), $utf8)
    } finally {
        $ps.Dispose()
    }
    foreach ($e in @(Get-ChildItem Env:)) {
        if (-not $start.ContainsKey($e.Name)) { [Environment]::SetEnvironmentVariable($e.Name, $null) }
    }
    foreach ($name in $start.Keys) { [Environment]::SetEnvironmentVariable($name, $start[$name]) }
}
"""


def quoted(arg):
    """An argument as PowerShell reads it: a switch or parameter name bare, any other in single quotes."""
    return arg if arg[:1] == "-" and arg[1:].isalnum() and not arg[1:].isdigit() else "'%s'" % arg.replace("'", "''")


def run_cases(shell, cases, timeout=100):
    """cases: a list of (script file, arguments, extra environment). What each wrote, in their order."""
    with tempfile.TemporaryDirectory(prefix="powershell-cases-") as work:
        outs = [os.path.join(work, "%d.txt" % i) for i in range(len(cases))]
        with open(os.path.join(work, "cases.json"), "w", encoding="utf-8") as f:
            json.dump({"cases": [{"command": "& " + " ".join(["'%s'" % script.replace("'", "''")] + [quoted(a) for a in args]),
                                  "env": env, "out": out}
                                 for (script, args, env), out in zip(cases, outs)]}, f)
        driver = os.path.join(work, "driver.ps1")
        with open(driver, "w", encoding="ascii", newline="\r\n") as f:
            f.write(DRIVER)
        cmd = [shell, "-NoProfile"]
        if os.path.basename(shell).lower().startswith("powershell"):
            cmd += ["-ExecutionPolicy", "Bypass"]   # this process only: Windows PowerShell runs no script file by default
        env = dict(os.environ, POWERSHELL_TELEMETRY_OPTOUT="1")   # it sends nothing home
        try:
            r = subprocess.run(cmd + ["-File", driver, "-List", os.path.join(work, "cases.json")],
                               stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout, env=env)
            why = "PowerShell ended (exit code %d) before this case\n%s" % (
                r.returncode, (r.stdout + r.stderr).decode("utf-8", "replace"))
        except subprocess.TimeoutExpired:
            why = "no answer in %d s" % timeout
        said = []
        for out in outs:
            if os.path.exists(out):
                with open(out, encoding="utf-8") as f:
                    said.append(f.read())
            else:
                said.append(why)
        return said
