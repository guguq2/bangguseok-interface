"""Pack the release of 방구석오인페 (SingMode): an installer and a portable zip.

    python release/make_release.py --exe app\build\SingMode_artefacts\Release\SingMode.exe

Writes an Inno Setup 6 installer and a portable zip into <repo>/출력/.
Both hold 방구석오인페.exe, 사용법.txt, 오픈소스_고지.txt and LICENSE.
The files are staged in <build dir>/release_stage (overwritten, never cleared).
Nothing is deleted: older outputs of the same name are replaced, other files in 출력/ stay.
"""
import argparse
import os
import pathlib
import shutil
import subprocess
import zipfile

REPO = pathlib.Path(__file__).resolve().parent.parent
HERE = REPO / "release"
RELEASE_FILES = ("방구석오인페.exe", "사용법.txt", "오픈소스_고지.txt", "LICENSE")

NOTICE_HEAD = """방구석오인페 (SingMode) 오픈소스 고지

방구석오인페는 GNU Affero General Public License 버전 3 (AGPLv3)으로 배포합니다.
라이선스 원문은 LICENSE에 있으며, 소스 코드는 https://github.com/guguq2/bangguseok-interface 에 있습니다.

JUCE 8 모듈(https://github.com/juce-framework/JUCE)은 AGPLv3 라이선스 선택지로 사용합니다.
아래는 방구석오인페.exe에 포함된 다른 제3자 코드의 라이선스 고지입니다.

VB-CABLE은 VB-Audio Software (https://vb-cable.com)의 별도 기부형(donationware) 프로그램입니다.
"""

# (title, licence file under JUCE/modules)
THIRD_PARTY = [
    ("FLAC (BSD)", "juce_audio_formats/codecs/flac/Flac Licence.txt"),
    ("Ogg Vorbis (BSD)", "juce_audio_formats/codecs/oggvorbis/Ogg Vorbis Licence.txt"),
    ("libpng (libpng licence)", "juce_graphics/image_formats/pnglib/LICENSE"),
    ("zlib (zlib licence)", "juce_core/zip/zlib/README"),
    ("HarfBuzz (Old MIT)", "juce_graphics/fonts/harfbuzz/COPYING"),
    ("SheenBidi (Apache License 2.0)", "juce_graphics/unicode/sheenbidi/LICENSE"),
]
IJG = ("jpeglib", "This software is based in part on the work of the Independent JPEG Group.")


def notices(juce_modules: pathlib.Path) -> str:
    parts = [NOTICE_HEAD]
    for title, rel in THIRD_PARTY:
        text = (juce_modules / rel).read_text(encoding="utf-8", errors="replace").strip()
        parts.append(f"\n{'=' * 72}\n{title}\n{'=' * 72}\n{text}\n")
    parts.append(f"\n{'=' * 72}\n{IJG[0]}\n{'=' * 72}\n{IJG[1]}\n")
    return "".join(parts).replace("\r\n", "\n").replace("\n", "\r\n")


def find_iscc(given: str) -> pathlib.Path:
    cands = [given] if given else []
    for env in ("LOCALAPPDATA", "ProgramFiles(x86)", "ProgramFiles"):
        base = os.environ.get(env, "")
        if base:
            cands += [os.path.join(base, "Programs", "Inno Setup 6", "ISCC.exe"),
                      os.path.join(base, "Inno Setup 6", "ISCC.exe")]
    for c in cands:
        if c and os.path.isfile(c):
            return pathlib.Path(c)
    raise SystemExit("ISCC.exe (Inno Setup 6) not found: pass --iscc")


def stage(exe: pathlib.Path, juce: pathlib.Path, dest: pathlib.Path) -> None:
    """The release files as they are installed / zipped (overwrites, never clears)."""
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(exe, dest / "방구석오인페.exe")
    shutil.copyfile(HERE / "사용법.txt", dest / "사용법.txt")
    shutil.copyfile(REPO / "LICENSE", dest / "LICENSE")
    (dest / "오픈소스_고지.txt").write_bytes(("\ufeff" + notices(juce / "modules")).encode("utf-8"))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--version", default="0.5.1")
    ap.add_argument("--juce", type=pathlib.Path, default=REPO / "JUCE", help="JUCE source directory used for the build")
    ap.add_argument("--stage", default="", help="staging folder (default: <build dir>/release_stage)")
    ap.add_argument("--iscc", default="", help="Inno Setup 6 ISCC.exe")
    ap.add_argument("--no-installer", action="store_true")
    ap.add_argument("--installer-only", action="store_true", help="rebuild only the installer (zip untouched)")
    a = ap.parse_args()

    exe = pathlib.Path(a.exe)
    out_dir = REPO / "출력"
    out_dir.mkdir(exist_ok=True)
    st = pathlib.Path(a.stage) if a.stage else exe.resolve().parents[2] / "release_stage"
    stage(exe, a.juce, st)

    # portable zip
    if not a.installer_only:
        out = out_dir / f"방구석오인페-{a.version}-windows.zip"
        tmp = out.with_suffix(".zip.part")
        with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for name in RELEASE_FILES:
                z.write(st / name, name)
        tmp.replace(out)
        print(f"{out}  {out.stat().st_size} bytes")

    # installer
    if not a.no_installer:
        name = f"방구석오인페-{a.version}-설치"
        cmd = [str(find_iscc(a.iscc)), "/Qp", f"/DStage={st}", f"/DAppVersion={a.version}",
               f"/O{out_dir}", f"/F{name}", str(HERE / "installer.iss")]
        subprocess.run(cmd, check=True)
        setup = out_dir / f"{name}.exe"
        print(f"{setup}  {setup.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
