#!/usr/bin/env python3
"""Compare equivalent NOVA/Python/Lua/Wren workloads; missing runtimes are skipped."""

import argparse
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORKLOADS = {
    "loops": {
        "expected": sum(i % 97 for i in range(250_000)),
        "nova": """total = 0\nfor i in range(250000):\n    total += i % 97\nprint(total)\n""",
        "python": """total = 0\nfor i in range(250000):\n    total += i % 97\nprint(total)\n""",
        "lua": """local total = 0\nfor i = 0, 249999 do\n    total = total + i % 97\nend\nprint(total)\n""",
        "wren": """var total = 0\nfor (i in 0...250000) {\n  total = total + i % 97\n}\nSystem.print(total)\n""",
    },
    "function calls": {
        "expected": sum(i + 1 for i in range(100_000)),
        "nova": """make add(a, b):\n    return a + b\ntotal = 0\nfor i in range(100000):\n    total += add(i, 1)\nprint(total)\n""",
        "python": """def add(a, b):\n    return a + b\ntotal = 0\nfor i in range(100000):\n    total += add(i, 1)\nprint(total)\n""",
        "lua": """local function add(a, b)\n    return a + b\nend\nlocal total = 0\nfor i = 0, 99999 do\n    total = total + add(i, 1)\nend\nprint(total)\n""",
        "wren": """var add = Fn.new { |a, b| a + b }\nvar total = 0\nfor (i in 0...100000) {\n  total = total + add.call(i, 1)\n}\nSystem.print(total)\n""",
    },
    "global lookup width": {
        "expected": 1_050_000,
        "nova": """noise0 = 0\nnoise1 = 1\nnoise2 = 2\nnoise3 = 3\nnoise4 = 4\nnoise5 = 5\nnoise6 = 6\nnoise7 = 7\nnoise8 = 8\nnoise9 = 9\nnoise10 = 10\nnoise11 = 11\nnoise12 = 12\nnoise13 = 13\nnoise14 = 14\nnoise15 = 15\ntarget = 7\nmake run():\n    total = 0\n    for i in range(150000):\n        total += target\n    return total\nprint(run())\n""",
        "python": """noise0 = 0\nnoise1 = 1\nnoise2 = 2\nnoise3 = 3\nnoise4 = 4\nnoise5 = 5\nnoise6 = 6\nnoise7 = 7\nnoise8 = 8\nnoise9 = 9\nnoise10 = 10\nnoise11 = 11\nnoise12 = 12\nnoise13 = 13\nnoise14 = 14\nnoise15 = 15\ntarget = 7\ndef run():\n    total = 0\n    for i in range(150000):\n        total += target\n    return total\nprint(run())\n""",
        "lua": """noise0 = 0\nnoise1 = 1\nnoise2 = 2\nnoise3 = 3\nnoise4 = 4\nnoise5 = 5\nnoise6 = 6\nnoise7 = 7\nnoise8 = 8\nnoise9 = 9\nnoise10 = 10\nnoise11 = 11\nnoise12 = 12\nnoise13 = 13\nnoise14 = 14\nnoise15 = 15\ntarget = 7\nlocal function run()\n    local total = 0\n    for i = 0, 149999 do total = total + target end\n    return total\nend\nprint(run())\n""",
        "wren": """var noise0 = 0\nvar noise1 = 1\nvar noise2 = 2\nvar noise3 = 3\nvar noise4 = 4\nvar noise5 = 5\nvar noise6 = 6\nvar noise7 = 7\nvar noise8 = 8\nvar noise9 = 9\nvar noise10 = 10\nvar noise11 = 11\nvar noise12 = 12\nvar noise13 = 13\nvar noise14 = 14\nvar noise15 = 15\nvar target = 7\nvar run = Fn.new {\n  var total = 0\n  for (i in 0...150000) { total = total + target }\n  total\n}\nSystem.print(run.call())\n""",
    },
    "closure lookup depth": {
        "expected": 700_000,
        "nova": """make outer():\n    target = 7\n    make level1():\n        make level2():\n            make level3():\n                make lookup():\n                    total = 0\n                    for i in range(100000):\n                        total += target\n                    return total\n                return lookup\n            return level3\n        return level2\n    return level1\na = outer()\nb = a()\nc = b()\nlookup = c()\nprint(lookup())\n""",
        "python": """def outer():\n    target = 7\n    def level1():\n        def level2():\n            def level3():\n                def lookup():\n                    total = 0\n                    for i in range(100000):\n                        total += target\n                    return total\n                return lookup\n            return level3\n        return level2\n    return level1\na = outer()\nb = a()\nc = b()\nlookup = c()\nprint(lookup())\n""",
        "lua": """local function outer()\n    local target = 7\n    local function level1()\n        local function level2()\n            local function level3()\n                local function lookup()\n                    local total = 0\n                    for i = 1, 100000 do total = total + target end\n                    return total\n                end\n                return lookup\n            end\n            return level3\n        end\n        return level2\n    end\n    return level1\nend\nlocal lookup = outer()()()()\nprint(lookup())\n""",
        "wren": """var outer = Fn.new {\n  var target = 7\n  Fn.new {\n    Fn.new {\n      Fn.new {\n        Fn.new {\n          var total = 0\n          for (i in 0...100000) { total = total + target }\n          total\n        }\n      }\n    }\n  }\n}\nvar lookup = outer.call().call().call().call()\nSystem.print(lookup.call())\n""",
    },
    "list access": {
        "expected": sum((i % 256) * 3 for i in range(160_000)),
        "nova": """items = []\nfor i in range(256):\n    push(items, i * 3)\ntotal = 0\nfor i in range(160000):\n    total += items[i % 256]\nprint(total)\n""",
        "python": """items = []\nfor i in range(256):\n    items.append(i * 3)\ntotal = 0\nfor i in range(160000):\n    total += items[i % 256]\nprint(total)\n""",
        "lua": """local items = {}\nfor i = 0, 255 do items[i + 1] = i * 3 end\nlocal total = 0\nfor i = 0, 159999 do\n    total = total + items[(i % 256) + 1]\nend\nprint(total)\n""",
        "wren": """var items = []\nfor (i in 0...256) { items.add(i * 3) }\nvar total = 0\nfor (i in 0...160000) {\n  total = total + items[i % 256]\n}\nSystem.print(total)\n""",
    },
    "dict access": {
        "expected": sum((i % 256) * 3 for i in range(80_000)),
        "nova": """items = {}\nfor i in range(256):\n    items[str(i)] = i * 3\ntotal = 0\nfor i in range(80000):\n    total += items[str(i % 256)]\nprint(total)\n""",
        "python": """items = {}\nfor i in range(256):\n    items[str(i)] = i * 3\ntotal = 0\nfor i in range(80000):\n    total += items[str(i % 256)]\nprint(total)\n""",
        "lua": """local items = {}\nfor i = 0, 255 do items[tostring(i)] = i * 3 end\nlocal total = 0\nfor i = 0, 79999 do\n    total = total + items[tostring(i % 256)]\nend\nprint(total)\n""",
        "wren": """var items = Map.new()\nfor (i in 0...256) { items[i.toString] = i * 3 }\nvar total = 0\nfor (i in 0...80000) {\n  total = total + items[(i % 256).toString]\n}\nSystem.print(total)\n""",
    },
    "string split": {
        "expected": 50_000,
        "nova": """text = \"alpha,beta,gamma,delta,epsilon\"\ntotal = 0\nfor i in range(10000):\n    total += len(split(text, \",\"))\nprint(total)\n""",
        "python": """text = \"alpha,beta,gamma,delta,epsilon\"\ntotal = 0\nfor i in range(10000):\n    total += len(text.split(\",\"))\nprint(total)\n""",
        "lua": """local function split(text)\n    local parts = {}\n    for part in string.gmatch(text, \"([^,]+)\") do\n        parts[#parts + 1] = part\n    end\n    return parts\nend\nlocal text = \"alpha,beta,gamma,delta,epsilon\"\nlocal total = 0\nfor i = 1, 10000 do total = total + #split(text) end\nprint(total)\n""",
        "wren": """var text = \"alpha,beta,gamma,delta,epsilon\"\nvar total = 0\nfor (i in 0...10000) {\n  total = total + text.split(\",\").count\n}\nSystem.print(total)\n""",
    },
}


def executable(explicit, candidates):
    if explicit:
        found = shutil.which(explicit)
        if found:
            return found
        path = Path(explicit)
        if not path.is_absolute():
            path = ROOT / path
        return str(path) if path.is_file() else None
    for candidate in candidates:
        found = shutil.which(candidate)
        if found:
            return found
    return None


def require_lua_54(binary):
    result = subprocess.run([binary, "-v"], capture_output=True, text=True, timeout=5)
    version = result.stdout + result.stderr
    if result.returncode or not re.search(r"\bLua 5\.4(?:\D|$)", version):
        raise RuntimeError(f"--lua must point to Lua 5.4; got {version.strip() or 'unknown version'}")


def run_once(binary, script, expected):
    started = time.perf_counter()
    result = subprocess.run(
        [binary, str(script)], cwd=ROOT, capture_output=True, text=True, timeout=120
    )
    elapsed = time.perf_counter() - started
    if result.returncode:
        raise RuntimeError(
            f"{binary} failed ({result.returncode})\nstdout: {result.stdout}\nstderr: {result.stderr}"
        )
    try:
        actual = int(result.stdout.strip())
    except ValueError as exc:
        raise RuntimeError(f"expected one integer result, got {result.stdout.strip()!r}") from exc
    if actual != expected:
        raise RuntimeError(f"result mismatch: expected {expected}, got {actual}")
    return elapsed


def read_peak_rss_kb(pid):
    try:
        with open(f"/proc/{pid}/status", encoding="ascii") as status:
            for line in status:
                if line.startswith("VmHWM:"):
                    return int(line.split()[1])
    except (FileNotFoundError, ProcessLookupError, PermissionError):
        return 0
    return 0


def measure_peak_rss_kb(binary, script, expected):
    process = subprocess.Popen(
        [binary, str(script)],
        cwd=ROOT,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    peak_kb = 0
    started = time.perf_counter()
    while process.poll() is None:
        peak_kb = max(peak_kb, read_peak_rss_kb(process.pid))
        if time.perf_counter() - started > 120:
            process.kill()
            process.communicate()
            raise subprocess.TimeoutExpired([binary, str(script)], 120)
        time.sleep(0.001)
    peak_kb = max(peak_kb, read_peak_rss_kb(process.pid))
    stdout, stderr = process.communicate()
    if process.returncode:
        raise RuntimeError(
            f"{binary} failed ({process.returncode})\nstdout: {stdout}\nstderr: {stderr}"
        )
    try:
        actual = int(stdout.strip())
    except ValueError as exc:
        raise RuntimeError(f"expected one integer result, got {stdout.strip()!r}") from exc
    if actual != expected:
        raise RuntimeError(f"result mismatch: expected {expected}, got {actual}")
    return peak_kb or None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nova", default="./nova_bench", help="NOVA executable")
    parser.add_argument("--python", default=sys.executable, help="Python executable")
    parser.add_argument("--lua", help="Lua 5.4 executable (auto-detected if omitted)")
    parser.add_argument("--wren", help="Wren executable (auto-detected if omitted)")
    parser.add_argument("--runs", type=int, default=15, help="timed repetitions")
    parser.add_argument("--warmups", type=int, default=3, help="untimed repetitions")
    parser.add_argument("--no-memory", action="store_true", help="skip procfs peak-RSS sampling")
    args = parser.parse_args()
    if args.runs < 1 or args.warmups < 0:
        parser.error("--runs must be positive and --warmups cannot be negative")

    found = {
        "NOVA": executable(args.nova, ()),
        "Python": executable(args.python, ()),
        "Lua 5.4": executable(args.lua, ("lua5.4",)),
        "Wren": executable(args.wren, ("wren",)),
    }
    active = {name: path for name, path in found.items() if path}
    if "NOVA" not in active:
        parser.error("NOVA executable not found; run `make benchmark` to build it")
    if "Python" not in active:
        parser.error("Python executable not found")
    if "Lua 5.4" in active:
        require_lua_54(active["Lua 5.4"])
    for name, path in found.items():
        if path is None:
            print(f"Skipping {name}: interpreter not found")

    extensions = {"NOVA": ".nova", "Python": ".py", "Lua 5.4": ".lua", "Wren": ".wren"}
    source_keys = {"NOVA": "nova", "Python": "python", "Lua 5.4": "lua", "Wren": "wren"}
    times = {name: {} for name in active}
    time_samples = {name: {} for name in active}
    rss = {name: {} for name in active}
    measure_memory = not args.no_memory and Path("/proc/self/status").is_file()
    if not args.no_memory and not measure_memory:
        print("Peak RSS unavailable: Linux procfs not found")
    with tempfile.TemporaryDirectory(prefix="nova_bench_") as temp_dir:
        directory = Path(temp_dir)
        for task, workload in WORKLOADS.items():
            scripts = {}
            for runtime, binary in active.items():
                script = directory / (task.replace(" ", "_") + extensions[runtime])
                script.write_text(workload[source_keys[runtime]], encoding="utf-8")
                scripts[runtime] = script
                for _ in range(args.warmups):
                    run_once(binary, script, workload["expected"])
            samples = {runtime: [] for runtime in active}
            runtime_order = list(active)
            for sample_index in range(args.runs):
                sample_order = runtime_order if sample_index % 2 == 0 else runtime_order[::-1]
                for runtime in sample_order:
                    binary = active[runtime]
                    samples[runtime].append(
                        run_once(binary, scripts[runtime], workload["expected"])
                    )
            for runtime, values in samples.items():
                time_samples[runtime][task] = values
                times[runtime][task] = statistics.median(values)
            if measure_memory:
                rss_samples = {runtime: [] for runtime in active}
                for sample_index in range(args.runs):
                    sample_order = runtime_order if sample_index % 2 == 0 else runtime_order[::-1]
                    for runtime in sample_order:
                        binary = active[runtime]
                        sample = measure_peak_rss_kb(
                            binary, scripts[runtime], workload["expected"]
                        )
                        if sample is not None:
                            rss_samples[runtime].append(sample)
                for runtime, values in rss_samples.items():
                    rss[runtime][task] = statistics.median(values) if values else None

    order = [name for name in ("NOVA", "Python", "Lua 5.4", "Wren") if name in active]
    ratio_column = "NOVA/Python" if "NOVA" in active and "Python" in active else None
    columns = ["Workload"] + order + ([ratio_column] if ratio_column else [])
    widths = {"Workload": max(len("Workload"), *(len(task) for task in WORKLOADS))}
    for runtime in order:
        widths[runtime] = max(
            len(runtime),
            *(len(f"{times[runtime][task]:.6f}s") for task in WORKLOADS),
        )
    if ratio_column:
        widths[ratio_column] = max(
            len(ratio_column),
            *(len(f"{times['NOVA'][task] / times['Python'][task]:.2f}x") for task in WORKLOADS),
        )
    print(" | ".join(name.ljust(widths[name]) for name in columns))
    print("-+-".join("-" * widths[name] for name in columns))
    for task in WORKLOADS:
        cells = [task.ljust(widths["Workload"])]
        cells.extend(f"{times[runtime][task]:.6f}s".rjust(widths[runtime]) for runtime in order)
        if ratio_column:
            cells.append(
                f"{times['NOVA'][task] / times['Python'][task]:.2f}x".rjust(widths[ratio_column])
            )
        print(" | ".join(cells))
    print(
        f"\n{platform.platform()} | Python {platform.python_version()} | "
        f"median of {args.runs} runs, {args.warmups} warmups; "
        "process startup and parsing included."
    )

    print("\nTiming spread (coefficient of variation; sample stdev / mean)")
    print(" | ".join(name.ljust(widths[name]) for name in ["Workload"] + order))
    print("-+-".join("-" * widths[name] for name in ["Workload"] + order))
    for task in WORKLOADS:
        cells = [task.ljust(widths["Workload"])]
        for runtime in order:
            values = time_samples[runtime][task]
            cv = statistics.stdev(values) / statistics.mean(values) * 100 if len(values) > 1 else None
            cells.append((f"{cv:.2f}%" if cv is not None else "n/a").rjust(widths[runtime]))
        print(" | ".join(cells))

    if measure_memory:
        print("\nPeak RSS (MiB; median of separate measured runs)")
        print(" | ".join(name.ljust(widths[name]) for name in ["Workload"] + order))
        print("-+-".join("-" * widths[name] for name in ["Workload"] + order))
        for task in WORKLOADS:
            cells = [task.ljust(widths["Workload"])]
            for runtime in order:
                value = rss[runtime][task]
                cells.append((f"{value / 1024:.2f}" if value is not None else "n/a").rjust(widths[runtime]))
            print(" | ".join(cells))


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f"benchmark failed: {error}", file=sys.stderr)
        sys.exit(1)
