"""Builds the install folder in ..\\..\\build\\package from a finished build. Run with Python 3.

    make_package.py <version> [zip]

Without "zip" it only makes the folder. The zip is made once a build will be shared.
"""
import hashlib
import os
import re
import shutil
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.dirname(HERE)
BUILD = os.path.join(os.path.dirname(MOD), "build")
NAME = "BioShockRemasteredVR"
CACHE = open(os.path.join(BUILD, "cmake", "CMakeCache.txt"), encoding="utf-8").read()
LOADER_LICENCE = os.path.join(re.search(r"^OPENXR_DIR:\w+=(.+)$", CACHE, re.M)[1], "share", "doc", "openxr", "LICENSE")
version = sys.argv[1]
PKG = os.path.join(BUILD, "package", NAME)

if version not in open(os.path.join(MOD, "src", "common.h"), encoding="utf-8").read():
    sys.exit("common.h does not say version " + version)
dll = open(os.path.join(BUILD, "xinput1_3.dll"), "rb").read()
if b"BioShock Remastered VR " + version.encode() + b"\0" not in dll:
    sys.exit("the built xinput1_3.dll does not carry version " + version + ": build first")
if os.path.isdir(PKG):
    shutil.rmtree(PKG)
files = os.path.join(PKG, "files", "Build", "Final")
lic = os.path.join(PKG, "licences")
os.makedirs(files)
os.makedirs(lic)
for n in ("xinput1_3.dll", "openxr_loader.dll"):
    shutil.copy2(os.path.join(BUILD, n), files)
for n in ("Install BioShock Remastered VR.bat", "README.txt", "THIRD-PARTY-NOTICES.txt"):
    text = open(os.path.join(HERE, n), encoding="utf-8").read().replace("@VERSION@", version)
    with open(os.path.join(PKG, n), "w", encoding="utf-8", newline="\r\n") as f:  # Windows line endings, whatever git did
        f.write(text)
for src, dst in ((os.path.join(os.path.dirname(MOD), "LICENSE"), "BioShockRemasteredVR-LICENSE.txt"), (LOADER_LICENCE, "OpenXR-loader-LICENSE.txt"),
                 (os.path.join(MOD, "third_party", "minhook", "LICENSE.txt"), "MinHook-LICENSE.txt"),
                 (os.path.join(MOD, "third_party", "imgui", "LICENSE.txt"), "DearImGui-LICENSE.txt"),
                 (os.path.join(MOD, "third_party", "jost", "OFL.txt"), "Jost-OFL.txt"),
                 (os.path.join(MOD, "third_party", "bioshock-stream-limit", "LICENSE.txt"), "BioshockStreamLimit-LICENSE.txt")):
    shutil.copy2(src, os.path.join(lic, dst))
names = sorted(os.path.relpath(os.path.join(r, n), PKG) for r, _, ns in os.walk(PKG) for n in ns)
print(PKG, *names, sep="\n  ")
if "zip" in sys.argv[2:]:
    out = os.path.join(BUILD, "package", "%s-%s.zip" % (NAME, version))
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for n in names:
            z.write(os.path.join(PKG, n), os.path.join(NAME, n))
    print(out, "sha256", hashlib.sha256(open(out, "rb").read()).hexdigest())
