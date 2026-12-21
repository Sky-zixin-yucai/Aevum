"""Payload 变形引擎——**载荷原文不在包里**。

这里以前把 SQLi/XSS/RCE/LFI/SSTI/XXE/SSRF/敏感路径/Webshell 九类载荷原文
写死在代码里，跟着安装包一起发出去：那既是"武器库"，又正好撞在杀毒软件的
内容特征上。现在：

- 类别、标题、变形逻辑（大小写混合／URL 编码／注释插入…）留在这里；
- 载荷原文从 `<pack-data>/content/payload-templates.json` 读，键名即类别名；
- 没导入就是空列表，调用方能分清"没导入库"和"这块没有载荷"。

内容格式::

    {"sqli": ["' OR '1'='1", "..."], "webshell": ["..."], ...}
"""

import re
import base64
import urllib.parse
import random
import json
from typing import Dict, List, Any

try:  # 本文件被单独执行/拷贝出去时，降级为"没有库"，不抛错
    from libertas.security import payload_templates as _payload_templates
except Exception:  # pragma: no cover
    _payload_templates = None


def _payloads_of(category: str) -> List[str]:
    """某类别的载荷原文；没导入内容包就是空列表。"""
    if _payload_templates is None:
        return []
    return list(_payload_templates.get_list(category))


# 只有名字和标题：类别不是武器，载荷原文才是。
CATEGORIES = {
    "sqli": "SQL注入",
    "xss": "XSS跨站脚本",
    "rce": "命令执行",
    "lfi": "文件包含/读取",
    "ssti": "模板注入",
    "xxe": "XXE注入",
    "ssrf": "SSRF",
    "dir_traversal": "敏感路径/目录",
    "webshell": "Webshell连接",
}

# 兼容旧调用方：键与标题不变，payloads 只作为"没导入内容包时"的占位。
PAYLOAD_LIBRARY = {k: {"label": v, "payloads": []} for k, v in CATEGORIES.items()}



BYPASS_TECHNIQUES = {
    "cloudflare": {
        "label": "Cloudflare",
        "techniques": [
            {"name": "TLS指纹模拟", "desc": "使用curl_cffi/tls-client模拟Chrome TLS指纹，cf_clearance绑定TLS指纹", "transform": None},
            {"name": "大小写混合", "desc": "UnIoN SeLeCt 绕过关键字过滤", "transform": "case_random"},
            {"name": "内联注释", "desc": "UN/**/ION/**/SE/**/LECT 绕过空格和关键字过滤", "transform": "inline_comment"},
            {"name": "URL编码", "desc": "对特殊字符进行URL编码", "transform": "url_encode"},
            {"name": "双重URL编码", "desc": "双重编码绕过单次解码过滤", "transform": "double_url_encode"},
            {"name": "分块传输", "desc": "Transfer-Encoding: chunked 绕过WAF检测", "transform": None},
            {"name": "HPP参数污染", "desc": "id=1&id=UNION SELECT 绕过", "transform": None},
            {"name": "换行符分割", "desc": "使用%0a%0d分割关键字", "transform": "newline_split"},
        ],
    },
    "modsecurity": {
        "label": "ModSecurity/CRS",
        "techniques": [
            {"name": "大小写混合", "desc": "UnIoN SeLeCt", "transform": "case_random"},
            {"name": "内联注释", "desc": "UN/**/ION/**/SEL/**/ECT", "transform": "inline_comment"},
            {"name": "URL编码", "desc": "%27%20OR%201=1", "transform": "url_encode"},
            {"name": "双重编码", "desc": "%2527%2520OR%25201=1", "transform": "double_url_encode"},
            {"name": "Unicode编码", "desc": "使用Unicode全角字符替代", "transform": "unicode_encode"},
            {"name": "注释填充", "desc": "SELECT/*!12345UNION*/", "transform": "mysql_comment"},
            {"name": "Content-Type变换", "desc": "改用multipart/form-data", "transform": None},
            {"name": "HTTP方法变换", "desc": "GET改POST或PUT", "transform": None},
        ],
    },
    "generic": {
        "label": "通用绕过",
        "techniques": [
            {"name": "大小写混合", "desc": "随机大小写", "transform": "case_random"},
            {"name": "URL编码", "desc": "全量URL编码", "transform": "url_encode"},
            {"name": "双重URL编码", "desc": "双重编码", "transform": "double_url_encode"},
            {"name": "HTML实体编码", "desc": "HTML实体编码", "transform": "html_encode"},
            {"name": "Base64编码", "desc": "Base64编码", "transform": "base64_encode"},
            {"name": "内联注释", "desc": "/**/替代空格", "transform": "inline_comment"},
            {"name": "Tab替代空格", "desc": "使用%09替代空格", "transform": "tab_replace"},
            {"name": "换行分割", "desc": "%0a分割关键字", "transform": "newline_split"},
            {"name": "括号替代空格", "desc": "用括号替代空格", "transform": "paren_replace"},
            {"name": "反引号绕过", "desc": "MySQL反引号包裹关键字", "transform": None},
        ],
    },
}


def transform_case_random(payload: str) -> str:
    """随机大小写。"""
    return ''.join(c.upper() if random.random() > 0.5 else c.lower() for c in payload)


def transform_url_encode(payload: str) -> str:
    """URL编码（保留字母数字和部分安全字符）。"""
    return urllib.parse.quote(payload, safe='')


def transform_double_url_encode(payload: str) -> str:
    """双重URL编码。"""
    return urllib.parse.quote(urllib.parse.quote(payload, safe=''), safe='')


def transform_html_encode(payload: str) -> str:
    """HTML实体编码。"""
    result = []
    for c in payload:
        if c.isalnum() or c in ' .-_,':
            result.append(c)
        else:
            result.append(f'&#x{ord(c):x};')
    return ''.join(result)


def transform_base64_encode(payload: str) -> str:
    """Base64编码。"""
    return base64.b64encode(payload.encode()).decode()


def transform_inline_comment(payload: str) -> str:
    """用/**/替代空格。"""
    return re.sub(r'\s+', '/**/', payload)


def transform_tab_replace(payload: str) -> str:
    """用Tab(%09)替代所有空白字符。"""
    return re.sub(r'\s+', '%09', payload)


def transform_newline_split(payload: str) -> str:
    """在SQL关键字中插入换行符（%0a），绕过关键字过滤。"""
    keywords = ['UNION', 'SELECT', 'FROM', 'WHERE', 'AND', 'OR', 'ORDER', 'BY',
                'INSERT', 'UPDATE', 'DELETE', 'DROP', 'TABLE', 'INTO', 'SET',
                'HAVING', 'GROUP', 'LIMIT', 'OFFSET', 'JOIN', 'LEFT', 'RIGHT',
                'INNER', 'OUTER', 'CROSS', 'NATURAL', 'ON', 'AS', 'IN', 'NOT',
                'NULL', 'IS', 'LIKE', 'BETWEEN', 'EXISTS', 'CASE', 'WHEN', 'THEN',
                'ELSE', 'END', 'DISTINCT', 'ALL', 'ANY', 'SOME', 'UNIQUE']
    result = payload
    for kw in keywords:
        pattern = re.compile(re.escape(kw), re.IGNORECASE)
        def split_kw(m):
            w = m.group(0)
            if len(w) >= 2:
                mid = max(1, len(w) // 2)
                return w[:mid] + '%0a' + w[mid:]
            return '%0a' + w
        result = pattern.sub(split_kw, result)
    return result


def transform_paren_replace(payload: str) -> str:
    """用括号替代空格（SQLi场景）。"""
    result = re.sub(r'\s+', ')(', payload)
    return result


def transform_unicode_encode(payload: str) -> str:
    """Unicode编码（针对关键字）。"""
    result = []
    for c in payload:
        if c.isalpha():
            result.append(f'\\u{ord(c):04x}')
        else:
            result.append(c)
    return ''.join(result)


TRANSFORMS = {
    "case_random": transform_case_random,
    "url_encode": transform_url_encode,
    "double_url_encode": transform_double_url_encode,
    "html_encode": transform_html_encode,
    "base64_encode": transform_base64_encode,
    "inline_comment": transform_inline_comment,
    "tab_replace": transform_tab_replace,
    "newline_split": transform_newline_split,
    "paren_replace": transform_paren_replace,
    "unicode_encode": transform_unicode_encode,
}


def apply_transform(payload: str, transform_name: str) -> str:
    """应用单个变形。"""
    fn = TRANSFORMS.get(transform_name)
    if fn:
        return fn(payload)
    return payload


def apply_all_transforms(payload: str) -> List[Dict[str, str]]:
    """对payload应用所有变形，返回 [{name, transformed}]。"""
    results = []
    for name, fn in TRANSFORMS.items():
        try:
            transformed = fn(payload)
            if transformed != payload:
                results.append({"name": name, "transformed": transformed})
        except Exception:
            continue
    return results


def get_payloads_by_category(category: str) -> List[str]:
    """获取指定类别的payload列表（来自用户导入的内容包）。"""
    if category not in CATEGORIES:
        return []
    return _payloads_of(category)


def get_all_categories() -> Dict[str, str]:
    """获取所有payload类别。"""
    return {k: v["label"] for k, v in PAYLOAD_LIBRARY.items()}


def get_bypass_techniques(waf_type: str = "generic") -> List[Dict]:
    """获取针对特定WAF的绕过技术。"""
    if waf_type in BYPASS_TECHNIQUES:
        return BYPASS_TECHNIQUES[waf_type]["techniques"]
    return BYPASS_TECHNIQUES["generic"]["techniques"]


def search_payloads(keyword: str) -> List[Dict]:
    """搜索payload库（只搜用户导入的内容）。"""
    results = []
    kw = keyword.lower()
    for cat_id, cat in PAYLOAD_LIBRARY.items():
        for p in _payloads_of(cat_id):
            if kw in p.lower():
                results.append({"category": cat_id, "label": cat["label"], "payload": p})
    return results
