"""从固定发布提交取得CTP 6.7.11供应商SDK；不下载框架或演示代码。"""
import argparse
import hashlib
from pathlib import Path
import urllib.request

REVISION = "1be9bfb5292208e5c258cc769c90be4abe83f9a9"
BASE = f"https://raw.githubusercontent.com/vnpy/vnpy_ctp/{REVISION}/vnpy_ctp/api/"
FILES = {
    "ThostFtdcMdApi.h": "d86f42f19f79bf6566e03c005a0467907932eecb9d790e7b6dc56ce5c85be6f6",
    "ThostFtdcTraderApi.h": "82d59955ff6ae9e9d590e3a2b30ca44c5b66beeb93ee8cc3783835a5df6535a4",
    "ThostFtdcUserApiStruct.h": "9efebd2f0d52f38582fbcfdb17be811c4e1c79c49cf55668d6d5208bb7a4cc52",
    "ThostFtdcUserApiDataType.h": "0e83c85a4e1a6660f707f82666d565cb026c1c0971c31f0c78676b8b28bcb4e4",
    "thostmduserapi_se.so": "9c6d321f3d880e1c91ec225cc46950f8aa1502f43fc9f41d1d92f10ee04d190a",
    "thosttraderapi_se.so": "ad4da95953ea5d0f4ed28ac746462ddba1f3434d0df1727919ae0d97591b4085",
}


def fetch(destination):
    destination = destination.resolve()
    payloads = {}
    for name, digest in FILES.items():
        target = destination / name
        if target.is_symlink():
            raise ValueError("拒绝SDK目标符号链接")
        if target.exists():
            data = target.read_bytes()
        else:
            relative = "lib" + name if name.endswith(".so") else "include/ctp/" + name
            with urllib.request.urlopen(BASE + relative, timeout=40) as response:
                data = response.read(20_000_001)
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError("SDK文件SHA256不匹配；不覆盖、不静默升级：" + name)
        payloads[name] = data
    destination.mkdir(parents=True, exist_ok=True)
    for name, data in payloads.items():
        target = destination / name
        if not target.exists():
            target.write_bytes(data)
    print("CTP 6.7.11: six pinned SDK files verified; framework/demo code not downloaded")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--destination", type=Path, default=Path("build/vendor/ctp-6.7.11"))
    args = parser.parse_args()
    fetch(args.destination)
