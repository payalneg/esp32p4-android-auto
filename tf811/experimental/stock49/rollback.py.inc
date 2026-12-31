assert read(0,M)==tm+om[512:]
assert read(M,19*M)==op[:M]+ti+op[M+len(ti):]
assert read(72*M,16*M)==tr
wr(2*M,op[M:M+512])
wr(0,om[:512])
wr(2*M+0x480000,op[M+0x480000:M+len(ti)])
wr(72*M,bytes(16*M))
assert read(0,20*M)==om+op
