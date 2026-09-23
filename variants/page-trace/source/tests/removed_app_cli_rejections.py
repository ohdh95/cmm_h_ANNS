"""Removed APP instrumentation flags must fail before loading any input."""
import subprocess
import sys

binary = sys.argv[1]
for option, value in [('cmmh_policy_sweep', 'lru'), ('cmmh_device_base_gpa', '148444807168'),
                      ('cmmh_device_bytes', '103079215104')]:
    run = subprocess.run([binary, '--' + option, value], capture_output=True, text=True, timeout=10)
    output = run.stdout + run.stderr
    assert run.returncode != 0, output
    assert 'unrecognised option' in output and option in output, output
    assert 'CMMH_STAGE_BEGIN' not in output and 'EXP35_TRACKING_METADATA' not in output, output
help_run = subprocess.run([binary, '--help'], capture_output=True, text=True, timeout=10)
assert help_run.returncode == 0
assert '--cmmh_numa_node' in help_run.stdout
assert '--cmmh_policy_sweep' not in help_run.stdout
print('removed APP CLI: three rejected options; ordinary CMM-H options preserved')
