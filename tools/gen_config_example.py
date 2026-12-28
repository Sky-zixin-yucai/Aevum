# 从本机 config.yaml 生成脱敏样例 config.example.yaml。
import re
import sys

src_path = sys.argv[1] if len(sys.argv) > 1 else "config.yaml"
dst_path = sys.argv[2] if len(sys.argv) > 2 else "config.example.yaml"

with open(src_path, encoding="utf-8") as f:
    src = f.read()

out = src

# 1. 注释里的本机路径说明
out = out.replace("D:\\LibertasData", "<数据目录>")

# 2. 跳板机
out = re.sub(r"(ssh_host:\s*)\S+", r"\1<跳板机地址>", out)
out = re.sub(r"(ssh_user:\s*)\S+", r"\1<用户名>", out)
out = re.sub(r"(ssh_port:\s*)\d+", r"\g<1>22", out)

# 3. 真密钥一律清空（惯例是走环境变量注入）
out = re.sub(r"(api_key:\s*)'sk-[^']*'", r"\1''", out)

# 4. 网关实例标识
out = re.sub(r"ws-flyt[a-z0-9]+", "<你的网关实例>", out)

# 5. 残留盘符路径（含列表项，整行尾巴一起吃掉）
out = re.sub(r"[A-Za-z]:\\[^\n]*", "<本机路径>", out)

head = """# Aevum 本地网关样例配置。
#
# 用法：复制成 config.yaml 再按本机情况填。config.yaml 已被 .gitignore 排除，
# 不会进版本库；这份样例是给克隆仓库的人看的，里面不含任何真实地址与密钥。
#
# 密钥一律走环境变量，不要写回文件。

"""

with open(dst_path, "w", encoding="utf-8", newline="\n") as f:
    f.write(head + out)

print("写出", dst_path, "行数", out.count("\n") + 1)
