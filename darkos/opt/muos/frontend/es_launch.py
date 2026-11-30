#!/usr/bin/env python3
"""Resolve a ROM to its dArkOS EmulationStation system command and run it.

The MustardOS frontend only knows its own core assignments.  dArkOS keeps the
authoritative launch logic in es_systems.cfg (including shell wrappers for
standalone emulators), so reuse that instead of maintaining a second mapping.
"""

import os
import re
import shlex
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

ES_CFG = "/etc/emulationstation/es_systems.cfg"
KILLIT = "/home/ark/.config/KILLIT"
KILLER = "/usr/local/bin/killer_daemon.py"
RUN_USER = "ark"
RUN_HOME = "/home/ark"
LOG = "/run/muos/log/launch.log"


def log(message):
    try:
        with open(LOG, "a", encoding="utf-8") as fh:
            fh.write(message + "\n")
    except OSError:
        pass


def normalize(path):
    path = os.path.normpath(path)
    return path + "/" if not path.endswith("/") else path


def find_system(rom):
    tree = ET.parse(ES_CFG)
    best = None
    best_len = -1
    for system in tree.getroot():
        raw = system.findtext("path") or ""
        if not raw:
            continue
        base = normalize(raw)
        if rom == base or rom.startswith(base):
            if len(base) > best_len:
                best = system
                best_len = len(base)
    return best


def emulators(system):
    found = []
    for emu in system.findall("emulators/emulator"):
        cores = [c.text for c in emu.findall("cores/core") if c.text]
        found.append((emu.get("name", ""), cores))
    return found


def game_override(system, rom):
    # ES 把单游戏的模拟器/核心选择存进系统目录的 gamelist.xml；这里读出来
    # 让 muOS 用同一套选择。失效条目（模拟器已不存在）由 pick() 忽略。
    base_text = (system.findtext("path") or "").strip()
    if not base_text:
        return "", ""
    base = os.path.normpath(base_text)
    gamelist = os.path.join(base, "gamelist.xml")
    if not os.path.isfile(gamelist):
        return "", ""
    try:
        tree = ET.parse(gamelist)
    except (ET.ParseError, OSError):
        return "", ""
    target = os.path.normpath(rom)
    for game in tree.getroot().findall("game"):
        raw = (game.findtext("path") or "").strip()
        if not raw:
            continue
        if os.path.normpath(os.path.join(base, raw)) == target:
            emu = (game.findtext("emulator") or "").strip()
            core = (game.findtext("core") or "").strip()
            return emu, core
    return "", ""


def pick(emulator_list, hint, emu_hint="", core_hint=""):
    if not emulator_list:
        return "", hint or ""
    if emu_hint:
        for name, cores in emulator_list:
            if name == emu_hint:
                if core_hint and (not cores or core_hint in cores):
                    return name, core_hint
                return name, cores[0] if cores else ""
    if hint:
        for name, cores in emulator_list:
            if hint in cores:
                return name, hint
    name, cores = emulator_list[0]
    return name, cores[0] if cores else ""


def strip_governor_wrappers(command):
    command = re.sub(r"^\s*sudo\s+perfmax\b[^;]*;\s*", "", command)
    command = re.sub(r";?\s*sudo\s+perfnorm\s*$", "", command)
    return command.strip()


def guess_process_name(command):
    skip = {"nice", "sudo", "env", "ionice", "stdbuf"}
    try:
        tokens = shlex.split(command)
    except ValueError:
        return "retroarch"
    for token in tokens:
        if token.startswith("-") or os.path.basename(token) in skip:
            continue
        return os.path.basename(token)
    return "retroarch"


def killit_process_name(started):
    # dArkOS 的启动脚本会用 KILLIT 指定退出热键要杀掉的进程；仅当它在
    # 本次启动之后被改写时才采信，否则是上一个游戏遗留的旧值
    try:
        if os.path.getmtime(KILLIT) < started - 0.5:
            return ""
        with open(KILLIT, encoding="utf-8") as fh:
            for line in fh:
                line = line.strip()
                if line.startswith("VAR=") and len(line) > 4:
                    return line[4:]
    except OSError:
        pass
    return ""


def start_exit_hotkey(command, started):
    # muOS 前端运行时 killer_daemon.service 被屏蔽，游戏中按 SELECT+START
    # 没人处理，这里在游戏进程存活期间代为监听，退出行为与 dArkOS 相同
    if not os.access(KILLER, os.R_OK):
        return None
    name = killit_process_name(started) or guess_process_name(command)
    log(f"launch: exit hotkey watches {name}")
    try:
        return subprocess.Popen(
            ["python3", KILLER, name],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    except OSError as exc:
        log(f"launch: exit hotkey unavailable: {exc}")
        return None


def stop_exit_hotkey(hotkey):
    if hotkey is not None and hotkey.poll() is None:
        hotkey.terminate()
        try:
            hotkey.wait(timeout=2)
        except subprocess.TimeoutExpired:
            hotkey.kill()


def active_session_units():
    # 异步启动器（azahar-qt / vita3k）把游戏交给 <name>-session.service
    # 瞬态单元后立即返回；用单元列表判断游戏是否真的结束。
    try:
        out = subprocess.run(
            ["systemctl", "list-units", "--type=service", "--state=active", "--no-legend", "--plain"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            timeout=10,
        ).stdout
    except (OSError, subprocess.SubprocessError):
        return set()
    units = set()
    for line in out.splitlines():
        parts = line.split()
        if parts and parts[0].endswith("-session.service"):
            units.add(parts[0])
    return units


def main():
    if len(sys.argv) < 2:
        print("usage: es_launch.py ROM [CORE]", file=sys.stderr)
        return 2

    rom = sys.argv[1]
    hint = sys.argv[2] if len(sys.argv) > 2 else ""

    if not os.path.exists(rom):
        log(f"launch: missing ROM {rom}")
        return 1

    try:
        system = find_system(rom)
    except (ET.ParseError, OSError) as exc:
        log(f"launch: cannot read {ES_CFG}: {exc}")
        return 1

    if system is None:
        log(f"launch: no ES system matches {rom}")
        return 1

    command = (system.findtext("command") or "").strip()
    if not command:
        log(f"launch: empty command for {rom}")
        return 1

    emu_hint, core_hint = game_override(system, rom)
    emu, core = pick(emulators(system), hint, emu_hint, core_hint)
    command = strip_governor_wrappers(command)
    command = command.replace("%ROM%", shlex.quote(rom))
    command = command.replace("%EMULATOR%", emu)
    command = command.replace("%CORE%", core)
    command = command.replace("%GOVERNOR%", "")

    log(f"launch: {rom} via {system.findtext('name')}: {command}")

    env = {
        "HOME": RUN_HOME,
        "USER": RUN_USER,
        "PATH": "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
        "SDL_GAMECONTROLLERCONFIG": os.environ.get("SDL_GAMECONTROLLERCONFIG", ""),
        "SDL_AUDIODRIVER": "alsa",
    }
    sessions_before = active_session_units()
    started = time.time()
    game = subprocess.Popen(
        ["runuser", "-u", RUN_USER, "--", "/bin/bash", "-c", command],
        env=env,
        cwd=RUN_HOME,
    )
    # 给启动脚本写入 KILLIT 的时间；异步启动器此时已把游戏转交给瞬态单元
    time.sleep(2)
    async_sessions = active_session_units() - sessions_before
    if async_sessions:
        # 必须等单元结束再返回，否则 muOS 前端会立刻重启并与游戏抢 DRM（画面闪烁）。
        # 这类单元自己的 cleanup 会重启 killer_daemon/ogage，退出热键由它接管。
        log(f"launch: game handed over to {', '.join(sorted(async_sessions))}")
        while async_sessions & active_session_units():
            time.sleep(1)
        returncode = game.wait()
        log(f"launch: exit {returncode}")
        return 0

    hotkey = start_exit_hotkey(command, started)
    returncode = game.wait()
    stop_exit_hotkey(hotkey)
    log(f"launch: exit {returncode}")
    return 0


if __name__ == "__main__":
    sys.exit(main())