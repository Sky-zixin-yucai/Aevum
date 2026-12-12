# 词典：词 -> 词类，用不定长的字级最长匹配切分。
# 一行一条，中间用制表符（Tab）隔开；一个词可归多类，用逗号分开。
# 词类名和 gram/zh.bnf 里的终结符一一对应。
#
# 这份只放骨架够用的词，够跑通一句；往语料里扩是纯数据活。

因为	%CONJ
所以	%CONJ
虽然	%CONJ
但是	%CONJ
如果	%CONJ
只有	%CONJ
才	%ADV
就	%ADV
也	%ADV
都	%ADV
不	%NEG
没	%NEG

我	%PRON
你	%PRON
他	%PRON
我们	%PRON
他们	%PRON

这	%DET
那	%DET
这个	%DET
那个	%DET
一个	%NUM,%M

一	%NUM
两	%NUM
三	%NUM
个	%M
件	%M
天	%M,%N

今天	%N
明天	%N
天气	%N
人	%N
车	%N
钱	%N
事	%N
问题	%N
方法	%N
时间	%N
地方	%N
苹果	%N
水	%N
饭	%N

好	%ADJ
坏	%ADJ
大	%ADJ
小	%ADJ
新	%ADJ

去	%V
来	%V
说	%V
做	%V
看	%V
想	%V
有	%V
是	%V
走	%V

能	%MOD
会	%MOD
要	%MOD
可以	%MOD

非常	%ADV
已经	%ADV
正在	%ADV

的	%PART
了	%PART

。	%EOS
！	%EOS
？	%EOS
，	%COMMA
、	%COMMA
