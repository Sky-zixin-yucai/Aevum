#!/bin/sh
# 沙箱执行器：由 root 调用，把不可信脚本放进「挂载命名空间 + 断网 + 降权用户 + 资源上限」里跑。
# 参数走环境变量（JOB/KIND/TMO/MEM_MB/NET），代码文件由 Windows 侧写好后从 /mnt/d 复制进沙箱目录，
# 复制完成才进命名空间，所以沙箱里看不到 Windows 盘。
set -u
cd / || true

JOB=${JOB:?job id missing}
KIND=${KIND:-python}
TMO=${TMO:-30}
MEM_MB=${MEM_MB:-256}
NET=${NET:-none}
BOX=aevmbox
ROOT=/srv/aevm-sandbox
SRC=/mnt/d/LibertasData/AevumData/Sandbox/jobs/$JOB
WORK=$ROOT/work/$JOB

# 沙箱用户：无家目录、无 sudo、shell 只给 sh
if ! id "$BOX" >/dev/null 2>&1; then
    useradd -M -s /bin/sh -c "Aevum sandbox" "$BOX" 2>/dev/null
fi
UID_BOX=$(id -u "$BOX" 2>/dev/null)
GID_BOX=$(id -g "$BOX" 2>/dev/null)
if [ -z "$UID_BOX" ]; then
    echo "无法准备沙箱用户 $BOX"
    exit 96
fi

mkdir -p "$ROOT/work"
chmod 711 "$ROOT" "$ROOT/work" 2>/dev/null

# 清理两小时前的残留工作目录
find "$ROOT/work" -maxdepth 1 -mindepth 1 -mmin +120 -exec rm -rf {} + 2>/dev/null

rm -rf "$WORK"
mkdir -p "$WORK"
if [ "$KIND" = "python" ]; then
    cp "$SRC/main.py" "$WORK/run.py" || { echo "无法读取待执行文件"; rm -rf "$WORK"; exit 97; }
    ENTRY="python3 $WORK/run.py"
else
    cp "$SRC/main.sh" "$WORK/run.sh" || { echo "无法读取待执行文件"; rm -rf "$WORK"; exit 97; }
    ENTRY="/bin/sh $WORK/run.sh"
fi
chown -R "$UID_BOX:$GID_BOX" "$WORK" 2>/dev/null
chmod 700 "$WORK"

# 降权后执行：先限内存与 core，再跑入口
cat > "$ROOT/inside-$JOB.sh" <<INNER
#!/bin/sh
ulimit -v $((MEM_MB * 1024)) 2>/dev/null
ulimit -c 0 2>/dev/null
cd $WORK || exit 98
exec $ENTRY
INNER
chmod 755 "$ROOT/inside-$JOB.sh"

if [ "$NET" = "none" ]; then
    NS="unshare -m -n"
else
    NS="unshare -m"
fi

# 这版 WSL 的 /mnt/c、/mnt/d 是 9p 挂载，findmnt 在这里输出不全，所以直接读 /proc/mounts：
# 把 /mnt 下所有挂载点（含 /mnt/wslg 这类能通到主机的出入口）在私有命名空间里卸载掉。
timeout -s KILL "$TMO" $NS /bin/sh -c "
mount --make-rprivate / 2>/dev/null
for t in \$(cut -d' ' -f2 /proc/mounts | grep '^/mnt/' | sort -r); do umount -l \"\$t\" 2>/dev/null; done
exec setpriv --reuid=$UID_BOX --regid=$GID_BOX --clear-groups $ROOT/inside-$JOB.sh
"
rc=$?
rm -f "$ROOT/inside-$JOB.sh"
exit $rc
