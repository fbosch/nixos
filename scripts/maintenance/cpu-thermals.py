"""Measure package power and temperature on rvn-pc without changing cooling policy."""

import os
import statistics
import threading
import time
import zlib
from pathlib import Path

RAPL = Path('/sys/class/powercap/intel-rapl:0')
CPU = Path('/sys/devices/system/cpu')
STAGES = [(0, 10), (2, 15), (4, 15), (6, 15), (12, 15)]


def number(path):
    return int(path.read_text())


def hwmon(name):
    matches = [p for p in Path('/sys/class/hwmon').glob('hwmon*')
               if (p / 'name').read_text().strip() == name]
    if len(matches) != 1:
        raise SystemExit(f'Expected one {name} sensor, found {len(matches)}')
    return matches[0]


def compress(stop, deadline, data):
    while not stop.is_set() and time.monotonic() < deadline:
        zlib.compress(data, 3)


def stage(count, seconds, sample, energy, modulus):
    data = os.urandom(131072)
    stop = threading.Event()
    workers = []
    samples = []
    initial_energy = energy()
    start = time.monotonic()
    deadline = start + seconds
    reason = None
    try:
        for _ in range(count):
            worker = threading.Thread(target=compress, args=(stop, deadline, data), daemon=True)
            worker.start()
            workers.append(worker)
        while True:
            temp, coolant, rpm, ghz, reason = sample()
            samples.append((temp, coolant, rpm, ghz))
            remaining = deadline - time.monotonic()
            if reason or remaining <= 0:
                break
            time.sleep(min(0.25, remaining))
    finally:
        stop.set()
        for worker in workers:
            worker.join()
    joules = ((energy() - initial_energy) % modulus) / 1e6
    elapsed = time.monotonic() - start
    temps, water, speed, clocks = zip(*samples, strict=True)
    print(f'{count:7} {elapsed:6.2f} {joules / elapsed:7.2f} {statistics.mean(temps):7.1f}'
          f' {max(temps):6.1f} {statistics.mean(clocks):6.2f} {water[-1]:7.1f}'
          f' {statistics.mean(speed):6.0f}', flush=True)
    if reason:
        raise SystemExit(f'Safety stop: {reason}. Load stopped; remaining stages skipped.')


def main():
    if os.geteuid() != 0 or int(os.environ.get('SUDO_UID', '0')) <= 0:
        raise SystemExit('Run just cpu-thermals as your regular user.')
    # Only opening the package energy counter requires root.
    with (RAPL / 'energy_uj').open() as counter:
        os.setgroups([])
        os.setgid(int(os.environ['SUDO_GID']))
        os.setuid(int(os.environ['SUDO_UID']))
        modulus = number(RAPL / 'max_energy_range_uj')
        core = hwmon('coretemp')
        pump = hwmon('x53')
        temps = list(core.glob('temp*_input'))
        clocks = list(CPU.glob('cpu[0-9]*/cpufreq/scaling_cur_freq'))
        counters = list(CPU.glob('cpu[0-9]*/thermal_throttle/*_throttle_count'))
        if not counters or not clocks or not temps or modulus <= 0:
            raise SystemExit('Required Intel thermal, frequency, or energy counters unavailable.')
        initial = [number(p) for p in counters]

        def energy():
            counter.seek(0)
            return int(counter.read())

        def sample():
            temp = max(map(number, temps)) / 1000
            water = number(pump / 'temp1_input') / 1000
            rpm = number(pump / 'fan1_input')
            reason = None
            if temp >= 85:
                reason = f'CPU {temp:.1f}°C'
            elif water >= 45 or rpm < 600:
                reason = f'coolant {water:.1f}°C, pump {rpm} RPM'
            elif any(number(p) > before for p, before in zip(counters, initial, strict=True)):
                reason = 'CPU thermal throttling detected'
            return temp, water, rpm, statistics.mean(map(number, clocks)) / 1e6, reason

        print('Threads    Sec   Avg W  Avg °C   Peak    GHz  Liquid    RPM', flush=True)
        for count, seconds in STAGES:
            reason = sample()[-1]
            if reason:
                raise SystemExit(f'Safety stop before stage: {reason}')
            stage(count, seconds, sample, energy, modulus)


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        raise SystemExit('Interrupted. CPU load stopped.') from None
    except (OSError, ValueError) as error:
        raise SystemExit(f'Measurement failed: {error}') from error
