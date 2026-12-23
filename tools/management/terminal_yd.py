"""供应商公共测试档案；凭据保留服务端，桌面只能选择受限执行参数。"""

import configparser
from pathlib import Path


class YdTestProfile:
    def __init__(self, template):
        self.template = Path(template).resolve()
        self.base = configparser.ConfigParser(interpolation=None)
        if not self.base.read(self.template, encoding="utf-8-sig"):
            raise ValueError("易达测试模板不存在")
        runtime = self.base["runtime"]
        connection = self.base["channel.yd"]
        if (
            runtime["mode"],
            runtime["market_channel"],
            runtime["execution_channel"],
            connection["endpoint"],
            connection["user"],
            connection["investor"],
        ) != (
            "yd_test_execution",
            "yd",
            "yd",
            "118.190.175.212",
            "001",
            "001",
        ):
            raise ValueError("终端只接受指定供应商公共测试环境，拒绝生产或私人账户")
        if connection["port"] not in {"41600", "40600"}:
            raise ValueError("仅支持上期所41600或中金所40600公共测试端口")
        self.exchange = "CFFEX" if connection["port"] == "40600" else "SHFE"
        self.symbol = self.base["instrument.1"]["symbol"]
        for section, key in [("runtime", "state_directory"), ("channel.yd", "library")]:
            path = Path(self.base[section][key])
            self.base[section][key] = str((self.template.parent / path).resolve())
        self.state = Path(self.base["runtime"]["state_directory"])

    def defaults(self):
        return dict(
            mode="yd_test_execution",
            market_channel="yd",
            execution_channel="yd",
            account="YD-PUBLIC-001",
            trading_seconds=120,
        )

    def prepare(self, directory, profile):
        expected = self.defaults()
        if set(profile) != set(expected) or any(
            profile[k] != v for k, v in expected.items() if k != "trading_seconds"
        ):
            raise ValueError("易达公共测试档案不匹配")
        duration = profile["trading_seconds"]
        if type(duration) is not int or not 5 <= duration <= 120:
            raise ValueError("公共测试运行时长须为5—120秒")
        # 不随每次运行更换状态根；异常留下的未决标记不能靠新任务目录绕过。
        if (self.state / "unresolved-public-run").exists():
            raise ValueError("易达存在未决运行，须先独立核对柜台，不能启动新任务")
        directory.mkdir(parents=True)
        settings = configparser.ConfigParser(interpolation=None)
        settings.read_dict({s: dict(self.base[s]) for s in self.base.sections()})
        settings["management"] = dict(
            enabled="true", terminal_directory=str(directory / "output/terminal")
        )
        settings["trading"].update(max_seconds=str(duration), terminal_control="true")
        config = directory / "runtime.local.ini"
        with config.open("w", encoding="utf8") as stream:
            settings.write(stream)
        config.chmod(0o600)
        return config
