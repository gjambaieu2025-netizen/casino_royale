import socket, subprocess, time, re
p=subprocess.Popen(['./casino_server','18987','300'],stdout=subprocess.DEVNULL)
try:
 time.sleep(.15)
 a,b=[socket.create_connection(('127.0.0.1',18987)) for _ in range(2)]
 def send(s,c): s.sendall((c+'\n').encode());time.sleep(.08)
 def read(s):
  s.setblocking(False);out=b''
  while True:
   try: out+=s.recv(65536)
   except BlockingIOError: break
  s.setblocking(True);return out.decode()
 send(a,'JOIN Alice');send(b,'JOIN Bob');send(a,'START');send(a,'GAME 1');send(b,'GAME 4');send(a,'POKER 20');out=read(a);assert 'PRIVATE' in out and 'CPU' in out,out
 for _ in range(20):
  if 'PAYOUT' in out:break
  if 'ACTION' in out:send(a,'CALL')
  out=read(a)
 assert 'PAYOUT' in out,out
 send(b,'SPIN 1');assert 'RESULT slots' in read(b)
 print('TCP poker with CPUs and slots smoke test passed')
finally:p.terminate();p.wait()
