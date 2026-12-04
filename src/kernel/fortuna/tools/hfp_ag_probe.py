import socket, sys, time

ADDR = "C8:24:78:9A:C0:27"
CH = 3

CIND_RANGE = ('\r\n+CIND: ("service",(0,1)),("call",(0,1)),'
              '("callsetup",(0-3)),("callhold",(0-2)),'
              '("battchg",(0-5)),("signal",(0-5)),("roam",(0,1))\r\n')

s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
s.settimeout(15)
s.connect((ADDR, CH))
print("CONNECTED", flush=True)

buf = b""
deadline = time.time() + 25
while time.time() < deadline:
    try:
        d = s.recv(256)
    except socket.timeout:
        continue
    if not d:
        print("EOF", flush=True)
        break
    buf += d
    print("RECV", d, flush=True)
    while b"\r" in buf:
        line, buf = buf.split(b"\r", 1)
        buf = buf.lstrip(b"\n")
        t = line.decode("ascii", "replace")
        print("LINE", t, flush=True)
        if t.startswith("AT+BRSF"):
            s.send(b"\r\n+BRSF: 1\r\n\r\nOK\r\n")
            print("SENT brsf", flush=True)
        elif t.startswith("AT+CIND=?"):
            s.send((CIND_RANGE + "\r\nOK\r\n").encode())
            print("SENT cind range", flush=True)
        elif t.startswith("AT+CIND?"):
            s.send(b"\r\n+CIND: 1,0,0,0,5,5,0\r\n\r\nOK\r\n")
            print("SENT cind value", flush=True)
        elif t.startswith("AT+CMER"):
            s.send(b"\r\nOK\r\n")
            print("SENT cmer ok", flush=True)
            s.send(b"\r\nRING\r\n")
            print("SENT ring", flush=True)
        elif t.startswith("AT+"):
            s.send(b"\r\nOK\r\n")
            print("SENT ok", flush=True)
s.close()
print("DONE", flush=True)
