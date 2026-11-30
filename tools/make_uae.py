"""Zrób plik .uae dla WinUAE na podstawie OpenDUNE jako szablon."""
import sys
from pathlib import Path

src = Path(r"C:/amiga-dev/winuae/OpenDUNE_A1200_OS32_net.uae")
dst = Path(r"C:/amiga-dev/winuae/UrbanStrike_A1200_OS32_net.uae")

t = src.read_text(encoding="utf-8", errors="replace")
t = t.replace(
    "OpenDUNE port - A1200 68060 OS3.2 RTG + bsdsocket emulation (LAN game, AmiAgent test)",
    "Urban Strike MVP - A1200 68060 OS3.2 RTG + AmiAgent",
)
t = t.replace(
    r"filesystem2=rw,ODUNE:OpenDUNE:C:\Workprojects\AmigaGAMES\OpenDUNE\build\amiga,-128",
    r"filesystem2=rw,URBAN:UrbanStrike:C:\Workprojects\AmigaGAMES\UrbanStrike\port\amiga\build,-128"
    "\n"
    r"filesystem2=ro,UROM:UrbanROM:C:\Workprojects\AmigaGAMES\UrbanStrike\private\rom,-128",
)
# usuń mount DDATA (nie potrzebujemy)
lines = []
for line in t.splitlines(keepends=True):
    if line.startswith("filesystem2=ro,DDATA"):
        continue
    lines.append(line)
dst.write_text("".join(lines), encoding="utf-8")

print(f"Napisano {dst}")
for line in dst.read_text(encoding="utf-8").splitlines():
    if "filesystem2" in line or "config_description" in line:
        print(" ", line)
