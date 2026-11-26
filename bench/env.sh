#!/usr/bin/env bash
# Prints the environment a benchmark ran in. Usage: bench/env.sh <build-dir>
b=${1:-build}
echo "## Environment ($(date -Iseconds))"
src=$(cd "$(dirname "$0")/.." && pwd)
echo "source: base commit $(git -C "$src" rev-parse --short HEAD 2>/dev/null) + uncommitted tree ${TREE:-unknown} (git write-tree of the checkpoint)"
echo "kernel: $(uname -r)"
echo "compiler: $(${CXX:-c++} --version | head -1)"
python3 -I -c "import json,sys
for e in json.load(open(sys.argv[1])):
    if e['file'].endswith('src/core/EventBus.cpp'):
        cmd = e.get('command') or ' '.join(e['arguments'])
        print('compile flags (EventBus.cpp):', ' '.join(t for t in cmd.split() if t.startswith(('-O', '-m', '-std', '-D', '-f', '-g'))))" "$b/compile_commands.json" 2>/dev/null || true
grep -E '^(CMAKE_BUILD_TYPE|HFT_INSTRUMENTATION):' "$b/CMakeCache.txt" 2>/dev/null
lscpu | grep -E '^(Model name|CPU\(s\)|Thread\(s\) per core|Core\(s\) per socket|Socket\(s\)|L1d|L2|L3|CPU max MHz|CPU min MHz|Frequency boost)'
echo "governor: $(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor 2>/dev/null | sort | uniq -c | tr '\n' ' ')"
echo "energy_performance_preference: $(cat /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference 2>/dev/null | sort | uniq -c | tr '\n' ' ')"
echo "SMT: $(cat /sys/devices/system/cpu/smt/control 2>/dev/null)   boost: $(cat /sys/devices/system/cpu/cpufreq/boost 2>/dev/null)"
echo "isolated CPUs: '$(cat /sys/devices/system/cpu/isolated 2>/dev/null)'   nohz_full: '$(cat /sys/devices/system/cpu/nohz_full 2>/dev/null)'"
echo "cmdline: $(cat /proc/cmdline)"
echo "load average: $(cut -d' ' -f1-3 /proc/loadavg)"
lscpu -e=CPU,CORE | tr '\n' ';' | sed 's/;/; /g'; echo
