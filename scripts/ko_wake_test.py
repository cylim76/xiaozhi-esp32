"""Run the browser demo or keep independently flashable test bundles."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[1]
BOARD = "bread-compact-wifi-lcd"
PAGE = ROOT / "main" / "boards" / BOARD / "korean_test" / "ko_wake_test.html"
KOREAN_MODEL = ROOT / "main" / "audio" / "wake_words" / "models" / "openclaw_wake_word.tflite"
BUNDLES = ROOT.parent / "firmware" / "ko-wake-test"
VARIANTS = {
    "original": ("config.json", BOARD, "zh-CN", "CONFIG_LANGUAGE_ZH_CN=y"),
    "korean": (
        "config.ko-wake-test.json",
        BOARD + "-ko-wake-test",
        "ko-KR",
        "CONFIG_LANGUAGE_KO_KR=y",
    ),
    "bilingual": (
        "config.zh-ko-wake-test.json",
        BOARD + "-zh-ko-wake-test",
        "zh-CN",
        "CONFIG_LANGUAGE_ZH_CN=y",
    ),
    "bilingual-buttons": (
        "config.zh-ko-wake-test.json",
        BOARD + "-zh-ko-wake-buttons-test",
        "zh-CN",
        "CONFIG_LANGUAGE_ZH_CN=y",
    ),
}


class DemoHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path not in {"/", "/ko-wake-test"}:
            self.send_error(404)
            return
        data = PAGE.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)


def serve(port):
    with ThreadingHTTPServer(("127.0.0.1", port), DemoHandler) as server:
        print(f"Korean voice test: http://localhost:{server.server_port}/", flush=True)
        server.serve_forever()


def bundle_path(variant):
    return BUNDLES / f"robot-{variant}.zip"


def pack(variant):
    _, _, _, language = VARIANTS[variant]
    sdkconfig = set((ROOT / "sdkconfig").read_text(encoding="utf-8").splitlines())
    build_dir = ROOT / "build"
    enabled = "CONFIG_KOREAN_WEB_WAKE_TEST=y" in sdkconfig
    bilingual = "CONFIG_BILINGUAL_WAKE_WORD=y" in sdkconfig
    buttons = "CONFIG_ROBOT_CONTROL_BUTTONS=y" in sdkconfig
    required = {
        language,
        "CONFIG_IDF_TARGET_ESP32S3=y",
        "CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI_LCD=y",
        "CONFIG_LCD_ST7789_240X320=y",
        "CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y",
    }
    if (not required <= sdkconfig or enabled != (variant == "korean")
            or bilingual != (variant in {"bilingual", "bilingual-buttons"})
            or buttons != (variant == "bilingual-buttons")):
        raise ValueError(f"The current build configuration does not match {variant}.")

    args_filename = build_dir / "flasher_args.json"
    flash_config = json.loads(args_filename.read_text(encoding="utf-8"))
    flash_files = flash_config["flash_files"].values()
    application = build_dir / flash_config["app"]["file"]
    image = application.read_bytes()
    contains_demo = "<title>한국어 호출어 테스트</title>".encode() in image
    contains_model = KOREAN_MODEL.read_bytes() in image
    if contains_demo != enabled or contains_model != bilingual:
        raise ValueError("The application binary does not match the current build configuration.")

    BUNDLES.mkdir(parents=True, exist_ok=True)
    destination = bundle_path(variant)
    descriptor, filename = tempfile.mkstemp(dir=BUNDLES, suffix=".zip")
    os.close(descriptor)
    temporary = Path(filename)
    try:
        with ZipFile(temporary, "w") as archive:
            archive.writestr("variant.txt", variant + "\n")
            for name in ["flash_args", "flasher_args.json", *flash_files]:
                archive.write(build_dir / name, name)
        temporary.replace(destination)
    finally:
        temporary.unlink(missing_ok=True)
    print(destination)


def build(variant):
    config, name, language, _ = VARIANTS[variant]
    subprocess.run(
        [sys.executable, "scripts/build.py", BOARD, "--config", config,
         "--name", name, "--language", language],
        cwd=ROOT,
        check=True,
    )
    pack(variant)


def flash(variant, port):
    if not re.fullmatch(r"COM[1-9][0-9]*", port, re.IGNORECASE):
        raise ValueError("Use a Windows COM port such as COM14.")
    with ZipFile(bundle_path(variant)) as archive, tempfile.TemporaryDirectory() as directory:
        if archive.read("variant.txt").decode().strip() != variant:
            raise ValueError("The flash bundle does not match the selected variant.")
        if archive.testzip() is not None:
            raise ValueError("The flash bundle is corrupt.")
        archive.extractall(directory)
        subprocess.run(
            [sys.executable, "-m", "esptool", "--chip", "esp32s3",
             "--port", port.upper(), "write-flash", "@flash_args"],
            cwd=directory,
            check=True,
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    web = commands.add_parser("web", help="serve the demo on localhost")
    web.add_argument("--port", type=int, default=8765)
    for action in ("build", "pack", "flash"):
        command = commands.add_parser(action)
        command.add_argument("variant", choices=VARIANTS)
        if action == "flash":
            command.add_argument("port")
    args = parser.parse_args()
    if args.command == "web":
        serve(args.port)
    elif args.command == "build":
        build(args.variant)
    elif args.command == "pack":
        pack(args.variant)
    else:
        flash(args.variant, args.port)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
