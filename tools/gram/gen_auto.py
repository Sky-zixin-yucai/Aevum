#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
生成 grammar/zh.auto：字级词典（一个字归到哪几个词类）。

为什么要有这个脚本：
grammar/ 整个目录不进版本库——里面的 zh.auto 是十几万行的统计产物，换台机器就没有。
但 driver 跑 --gram 时又要读它。所以把"怎么做出来的"写成脚本放进仓库：
任何人拿到仓库，跑一次 tools/build.ps1 -What gram，就能在本机重新生成一份。

输入全是可复现的东西：
  --dict  jieba 的词性词典（每行：词 词频 词性），它本身就是一份语料统计；
  --lex   手写词表（词 <Tab> 词类），里面的词按同词类加权；
  --force 人工特批（字 <Tab> 词类），优先级最高，直接定死一个字的类；
  --bnf   句法骨架，脚本从里面读出"哪些词类是合法的"，不合法的不写出去。

用法：
  python tools/gram/gen_auto.py --dict <jieba/dict.txt> --out grammar/zh.auto
  不给 --dict 时依次试：环境变量 JIEBA_DICT、jieba 包自带的 dict.txt。

只输出字级表。多字的词归 zh.lex 管，字级表按字落。
"""

import argparse
import os
import re
import sys
from collections import defaultdict

# 词性首字母 -> 词类。jieba 的标注是 "n" "vn" "uj" 这种，取首字母就够。
POS_CLASS = {
    'n': '%N', 's': '%N', 't': '%N', 'f': '%N', 'l': '%N',
    'j': '%N', 'i': '%N', 'b': '%ADJ',
    'v': '%V', 'a': '%ADJ', 'd': '%ADV',
    'r': '%PRON', 'm': '%NUM', 'q': '%M',
    'c': '%CONJ', 'p': '%PREP', 'u': '%PART',
    'e': '%PART', 'y': '%PART', 'o': '%PART',
    'w': '%EOS',
}

# 统计分不出来的少数词，直接点名：否定、情态、指示、标点。
EXACT = {
    '不': '%NEG', '没': '%NEG', '没有': '%NEG', '别': '%NEG', '未': '%NEG', '无': '%NEG',
    '会': '%MOD', '能': '%MOD', '要': '%MOD', '可以': '%MOD', '应该': '%MOD', '必须': '%MOD',
    '这': '%DET', '那': '%DET', '每': '%DET', '各': '%DET', '某': '%DET', '该': '%DET',
    '此': '%DET', '本': '%DET',
    '。': '%EOS', '！': '%EOS', '？': '%EOS', '；': '%EOS', '…': '%EOS',
    '，': '%COMMA', '、': '%COMMA', '：': '%COMMA',
}

HAN = re.compile(r'[\u4e00-\u9fff]')


def read_classes(bnf_path, warn):
    """从 bnf 里读出合法词类：右部以 % 开头的记号。"""
    names = set()
    with open(bnf_path, encoding='utf-8') as f:
        for line in f:
            line = line.split('#', 1)[0].strip()
            if not line or '->' not in line:
                continue
            rhs = line.split('->', 1)[1]
            for tok in rhs.split():
                if tok.startswith('%'):
                    names.add(tok)
    if not names:
        warn('bnf 里没有读出任何词类：%s' % bnf_path)
    return names


def read_table(path):
    """读 字/词 <Tab> 类[,类] 的表，跳过注释与空行。"""
    rows = {}
    if not path or not os.path.exists(path):
        return rows
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            if not line or line.lstrip().startswith('#'):
                continue
            parts = line.split('\t')
            if len(parts) < 2:
                continue
            word = parts[0].strip()
            cls = [c.strip() for c in parts[1].split(',') if c.strip()]
            if word and cls:
                rows[word] = cls
    return rows


def find_dict():
    env = os.environ.get('JIEBA_DICT')
    if env and os.path.exists(env):
        return env
    try:
        import jieba
    except ImportError:
        return None
    p = os.path.join(os.path.dirname(jieba.__file__), 'dict.txt')
    return p if os.path.exists(p) else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dict', default=None, help='jieba 词性词典：词 词频 词性')
    ap.add_argument('--lex', default=os.path.join(os.path.dirname(__file__), 'src', 'zh.lex'))
    ap.add_argument('--force', default=os.path.join(os.path.dirname(__file__), 'src', 'zh.force'))
    ap.add_argument('--bnf', default=os.path.join(os.path.dirname(__file__), 'src', 'zh.bnf'))
    ap.add_argument('--out', default='grammar/zh.auto')
    ap.add_argument('--top', type=int, default=3, help='一个字最多归几个类')
    ap.add_argument('--min', type=int, default=200, help='字频低于这个值不进表')
    args = ap.parse_args()

    def warn(msg):
        print('warn: ' + msg, file=sys.stderr)

    allowed = read_classes(args.bnf, warn)
    if not allowed:
        print('没有合法的词类，停止', file=sys.stderr)
        return 2

    dict_path = args.dict or find_dict()
    if not dict_path or not os.path.exists(dict_path):
        print('找不到 jieba 词典（--dict 或环境变量 JIEBA_DICT），停止', file=sys.stderr)
        return 2
    print('词典: %s' % dict_path)

    lex = read_table(args.lex)
    force = read_table(args.force)

    # 词频累加到"这个字出现在哪些词性里"。多字词按字摊，单字词按自己算。
    score = defaultdict(lambda: defaultdict(int))
    words = 0
    with open(dict_path, encoding='utf-8', errors='ignore') as f:
        for line in f:
            parts = line.split()
            if len(parts) < 3:
                continue
            word, freq, pos = parts[0], parts[1], parts[2]
            if not HAN.search(word) and not any(ch in EXACT for ch in word):
                continue
            try:
                w = int(freq)
            except ValueError:
                continue
            words += 1
            exact = EXACT.get(word)
            cls = [exact] if exact else [POS_CLASS.get(pos[0], '')]
            cls = [c for c in cls if c in allowed]
            if not cls:
                continue
            for ch in word:
                if not HAN.match(ch) and ch not in EXACT:
                    continue
                for c in cls:
                    score[ch][c] += w
    print('词典词条: %d' % words)

    # 手写词表是"人已经认过的词"，给它的字加一份权重，免得被总量淹掉。
    for word, cls in lex.items():
        cls = [c for c in cls if c in allowed]
        for ch in word:
            if not HAN.match(ch) and ch not in EXACT:
                continue
            for c in cls:
                score[ch][c] += 4000
    for ch, cls in force.items():
        score[ch] = defaultdict(int, {c: 10 ** 9 for c in cls if c in allowed})

    out = []
    for ch in sorted(score):
        table = score[ch]
        if not table:
            continue
        best = max(table.values())
        if best < args.min:
            continue
        ranked = sorted(table.items(), key=lambda kv: (-kv[1], kv[0]))
        picked = [c for c, v in ranked[:args.top] if v >= best * 0.15]
        if not picked:
            picked = [ranked[0][0]]
        out.append('%s\t%s' % (ch, ','.join(picked)))

    header = [
        '# 字级词典，由 tools/gram/gen_auto.py 生成；一个字可归多类。',
        '# 格式：字<TAB>类[,类]',
        '# 生成依据：%s' % os.path.basename(dict_path),
        '# 参数：--top %d --min %d' % (args.top, args.min),
    ]
    text = '\n'.join(header + out) + '\n'
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    print('写出 %s：%d 个字' % (args.out, len(out)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
