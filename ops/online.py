import socket,struct,json
def vi(n):
    b=b""
    while True:
        t=n&0x7f; n>>=7; b+=bytes([t|(0x80 if n else 0)])
        if not n: return b
def rvi(s):
    n=0;i=0
    while True:
        c=s.recv(1)[0]; n|=(c&0x7f)<<(7*i); i+=1
        if not c&0x80: return n
try: s=socket.create_connection(("mc.jaydenlin.net",25565),timeout=8)
except socket.gaierror: s=socket.create_connection(("129.159.94.215",25565),timeout=8)  # local DNS hiccup
h=b"mc.jaydenlin.net"
p=vi(0)+vi(772)+vi(len(h))+h+struct.pack(">H",25565)+vi(1); s.send(vi(len(p))+p); s.send(b"\x01\x00")
rvi(s); rvi(s); n=rvi(s); d=b""
while len(d)<n: d+=s.recv(n-len(d))
print(json.loads(d)["players"]["online"])
