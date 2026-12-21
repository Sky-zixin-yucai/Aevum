"""攻击载荷模板读取——**模板在用户那儿，不在包里**。

和 `waf_table.py` 同一个思路：写法（类别、变形、生成脚本的结构）留在包里，
载荷原文属于「内容」，放 `<pack-data>/content/payload-templates.json`，
谁要用谁自己导入，包里一行载荷原文都不带。

这样做的理由很直接：包里带一句页面代码形式的命令执行载荷，杀毒软件
就会按内容特征把整个分发包判成后门（实测 `Backdoor:PHP/Perhetshell.B!dha`，
而且压缩包扫描会连累同一容器里的其它文件）。我们给的是「能生成测试请求」的
能力，不是「带着木马的安装包」。

内容格式（缺项就当没有）::

    {"webshell": ["<一行一条>", "..."],
     "php_upload_body": "...",
     "php_upload_gif_body": "GIF89a..."}
"""
from __future__ import annotations

from typing import List, Optional

from libertas.foundation import optional_content

CONTENT_NAME = "payload-templates"


def _data() -> dict:
    data = optional_content.load(CONTENT_NAME)
    return data if isinstance(data, dict) else {}


def available() -> bool:
    """有没有导入过模板。"""
    return bool(_data())


def get_list(key: str) -> List[str]:
    """取一组载荷原文；没导入就是空列表（不是"没有这类载荷"）。"""
    value = _data().get(key)
    if isinstance(value, (list, tuple)):
        return [str(v) for v in value if str(v).strip()]
    return []


def get_text(key: str) -> Optional[str]:
    """取一段文本模板；没导入就是 None。"""
    value = _data().get(key)
    return str(value) if isinstance(value, str) and value.strip() else None


def listing() -> List[dict]:
    return optional_content.listing()
