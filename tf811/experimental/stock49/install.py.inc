assert read(0,M)==om and read(M,19*M)==op
assert read(72*M,16*M)==bytes(16*M)
wr(72*M,tr)
wr(2*M+0x480000,ti[0x480000:])
assert read(2*M+512,len(ti)-512)==ti[512:]
assert read(0,M)==om
wr(0,tm)
assert read(0,M)==tm+om[512:]
wr(2*M,ti[:512])
assert read(M,19*M)==op[:M]+ti+op[M+len(ti):]
print("all verified")
