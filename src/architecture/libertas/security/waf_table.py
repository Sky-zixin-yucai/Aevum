"""WAF 指纹判定：**表在用户那儿，不在包里**。

以前这件事是 `security/legacy_security/waf_fingerprint.py` 里一张写死的
120 多行指纹表，跟着包一起发出去——Cloudflare/Akamai/安全狗这类 WAF 的
识别特征属于「内容」，不是「逻辑」，放在分发包里既没必要，也正好落在
杀毒软件的内容特征上。现在：

- 逻辑留在这里（几十行正则匹配）；
- 表从 `<pack-data>/content/waf-fingerprints.json` 读，用户自己导入；
- 读不到就返回空列表，并且调用方能知道「是没有表，不是没有 WAF」。

表格式（每项一个 dict）::

    {"name": "Cloudflare", "vendor": "Cloudflare", "confidence_hint": "high",
     "headers": {"server": "cloudflare", "cf-ray": ".+"},
     "cookies": ["^cf_clearance$"],
     "body_markers": ["cloudflare"],
     "status_blocked": [403, 503]}
"""
from __future__ import annotations

import re
from typing import Dict, List, Optional

from libertas.foundation import optional_content

CONTENT_NAME = "waf-fingerprints"


def table() -> Optional[List[Dict]]:
    """手上的指纹表；没导入就 None。"""
    data = optional_content.load(CONTENT_NAME)
    if not data:
        return None
    if isinstance(data, dict):
        data = data.get("signatures") or data.get("waf") or []
    return list(data) if isinstance(data, (list, tuple)) else None


def available() -> bool:
    return table() is not None


def detect(status_code: int = 0,
           headers: Optional[Dict] = None,
           cookies: Optional[Dict] = None,
           body: str = "") -> List[Dict]:
    """按导入的表判定 WAF；没有表就返回空列表（别当成「没有 WAF」）。

    打分口径沿用旧实现：命中响应头 +3、Cookie +2、正文特征 +1、
    被拦截状态码 +1，≥3 分算识别到，≥6 分算 high。
    """
    signatures = table() or []
    if not signatures:
        return []

    lowered_headers = {str(k).lower(): v for k, v in (headers or {}).items()}
    cookie_names = list((cookies or {}).keys())
    if not cookie_names and lowered_headers.get("set-cookie"):
        for part in str(lowered_headers["set-cookie"]).split(";"):
            if "=" in part:
                cookie_names.append(part.split("=")[0].strip())
    body_lower = body[:5000].lower() if body else ""

    results: List[Dict] = []
    for sig in signatures:
        if not isinstance(sig, dict):
            continue
        score = 0
        evidence: List[str] = []

        for hname, pattern in (sig.get("headers") or {}).items():
            value = lowered_headers.get(str(hname).lower(), "")
            if value and _search(pattern, str(value)):
                score += 3
                evidence.append("header:%s=%s" % (hname, str(value)[:60]))

        for cookie_pattern in sig.get("cookies") or []:
            for name in cookie_names:
                if _search(cookie_pattern, name):
                    score += 2
                    evidence.append("cookie:%s" % name)
                    break

        for marker in sig.get("body_markers") or []:
            if body_lower and _search(marker, body_lower):
                score += 1
                evidence.append("body:%s" % str(marker)[:40])

        if status_code and status_code in (sig.get("status_blocked") or []):
            score += 1
            evidence.append("status:%s" % status_code)

        if score >= 3:
            level = "high" if score >= 6 else "medium" if score >= 4 else "low"
            results.append({
                "name": sig.get("name", "unknown"),
                "vendor": sig.get("vendor", sig.get("name", "unknown")),
                "confidence": level,
                "score": score,
                "evidence": evidence,
            })

    results.sort(key=lambda item: -item["score"])
    return results


def _search(pattern: str, text: str) -> bool:
    try:
        return re.search(pattern, text, re.IGNORECASE) is not None
    except re.error:
        return False
