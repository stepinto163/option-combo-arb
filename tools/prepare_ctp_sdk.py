"""只提取已核验期货公司原始包中的六个CTP文件，不提取或运行演示代码。"""
import argparse
import hashlib
import io
from pathlib import Path
import zipfile

ARCHIVE_SHA256 = "52af5bb99f35ae74a1a0d1d4eb9e9644182c9244b640feb3943f837ff9410b80"
FILES = {
    "ThostFtdcMdApi.h": "5bb871ef994236c746e680722a828c508d5c5b3b6463817e6ce374c0502aa646",
    "ThostFtdcTraderApi.h": "e5798cc855a82ca5c17a6c4e0f80cff32e597698ccb961bf95fe37b43d031da5",
    "ThostFtdcUserApiDataType.h": "06b37588faa5f5ac0f77f485c6e604009bb5d90dd21739345d23fc383f1bd40f",
    "ThostFtdcUserApiStruct.h": "bcf3cf77ad5b8ded9780f043160d39cde4d92d35e890e13f8dadfa9488c5b920",
    "thostmduserapi_se.so": "6da3e23a041418b57506811a9a36b43c2dd53d5e9becf4b88ae083807d6084de",
    "thosttraderapi_se.so": "54a231681ba68b0462a693a078251e9d12f98bf55a1569ed8f9c63de39c8bd22",
}


def prepare(archive, destination):
    data = archive.read_bytes()
    if hashlib.sha256(data).hexdigest() != ARCHIVE_SHA256:
        raise ValueError("SDK原始包SHA256不匹配，禁止静默升级")
    with zipfile.ZipFile(io.BytesIO(data)) as package:
        candidates = [name for name in package.namelist() if "v6.7.7_traderapi_" in name and name.endswith(".zip")]
        if len(candidates) != 1:
            raise ValueError("未找到唯一的6.7.7接口包")
        with zipfile.ZipFile(io.BytesIO(package.read(candidates[0]))) as sdk:
            selected = {}
            for name in sdk.namelist():
                filename = Path(name).name
                if "_se_linux64/" in name and filename in FILES:
                    payload = sdk.read(name)
                    if filename in selected or hashlib.sha256(payload).hexdigest() != FILES[filename]:
                        raise ValueError("SDK文件重复或哈希不匹配")
                    selected[filename] = payload
    if set(selected) != set(FILES):
        raise ValueError("SDK文件缺失")
    destination = destination.resolve()
    for filename, payload in selected.items():
        target = destination / filename
        if target.is_symlink() or (target.exists() and target.read_bytes() != payload):
            raise ValueError("目标包含不同文件或符号链接，拒绝覆盖")
    destination.mkdir(parents=True, exist_ok=True)
    for filename, payload in selected.items():
        target = destination / filename
        if not target.exists():
            target.write_bytes(payload)
    print("CTP 6.7.7 Linux SDK: six files verified; demo code not extracted")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--destination", type=Path, default=Path("build/vendor/ctp-6.7.7"))
    args = parser.parse_args()
    prepare(args.archive, args.destination)
